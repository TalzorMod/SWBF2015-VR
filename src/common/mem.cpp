#include "common/mem.hpp"

#include <windows.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

namespace swbfvr::mem {

namespace {

int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

struct PatternByte {
    uint8_t value = 0;
    bool wildcard = false;
};

bool parse_aob(std::string_view pattern, std::vector<PatternByte>& out) {
    out.clear();
    size_t i = 0;
    while (i < pattern.size()) {
        while (i < pattern.size() && std::isspace(static_cast<unsigned char>(pattern[i]))) {
            ++i;
        }
        if (i >= pattern.size()) {
            break;
        }
        if (pattern[i] == '?') {
            out.push_back({0, true});
            ++i;
            if (i < pattern.size() && pattern[i] == '?') {
                ++i;
            }
            continue;
        }
        if (i + 1 >= pattern.size()) {
            return false;
        }
        const int hi = hex_nibble(pattern[i]);
        const int lo = hex_nibble(pattern[i + 1]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        out.push_back({static_cast<uint8_t>((hi << 4) | lo), false});
        i += 2;
    }
    return !out.empty();
}

bool is_readable_protect(DWORD protect) {
    if (protect == 0 || (protect & PAGE_NOACCESS) != 0 || (protect & PAGE_GUARD) != 0) {
        return false;
    }
    const DWORD base = protect & 0xFF;
    return base == PAGE_READONLY || base == PAGE_READWRITE || base == PAGE_WRITECOPY ||
           base == PAGE_EXECUTE_READ || base == PAGE_EXECUTE_READWRITE ||
           base == PAGE_EXECUTE_WRITECOPY;
}

double compute_entropy(const std::array<uint64_t, 256>& counts, uint64_t total) {
    if (total == 0) {
        return 0.0;
    }
    double entropy = 0.0;
    const double inv = 1.0 / static_cast<double>(total);
    for (uint64_t c : counts) {
        if (c == 0) {
            continue;
        }
        const double p = static_cast<double>(c) * inv;
        entropy -= p * std::log2(p);
    }
    return entropy;
}

}  // namespace

bool safe_read(uintptr_t addr, void* out_buf, size_t len) {
    if (addr == 0 || out_buf == nullptr || len == 0) {
        return false;
    }
    SIZE_T read_bytes = 0;
    return ReadProcessMemory(GetCurrentProcess(),
                             reinterpret_cast<LPCVOID>(addr),
                             out_buf,
                             len,
                             &read_bytes) != FALSE &&
           read_bytes == len;
}

bool safe_write(uintptr_t addr, const void* buf, size_t len) {
    if (addr == 0 || buf == nullptr || len == 0) {
        return false;
    }
    using Fn = LONG(WINAPI*)(HANDLE, PVOID, const void*, SIZE_T, SIZE_T*);
    static const Fn fn = reinterpret_cast<Fn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtWriteVirtualMemory")));
    SIZE_T n = 0;
    return fn && fn(GetCurrentProcess(), reinterpret_cast<PVOID>(addr), buf, len, &n) >= 0 && n == len;
}

ModuleInfo get_main_module_info() {
    ModuleInfo info{};
    HMODULE mod = GetModuleHandleW(nullptr);
    if (mod == nullptr) {
        return info;
    }
    info.base = reinterpret_cast<uintptr_t>(mod);

    IMAGE_DOS_HEADER dos{};
    if (!safe_read(info.base, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE) {
        return info;
    }

    IMAGE_NT_HEADERS64 nt{};
    if (!safe_read(info.base + static_cast<uintptr_t>(dos.e_lfanew), &nt, sizeof(nt)) ||
        nt.Signature != IMAGE_NT_SIGNATURE) {
        return info;
    }

    info.size_of_image = nt.OptionalHeader.SizeOfImage;
    info.timestamp = nt.FileHeader.TimeDateStamp;
    info.has_aslr = (nt.OptionalHeader.DllCharacteristics & IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE) != 0;

    const uintptr_t sec_base = info.base + static_cast<uintptr_t>(dos.e_lfanew) +
                               offsetof(IMAGE_NT_HEADERS64, OptionalHeader) +
                               nt.FileHeader.SizeOfOptionalHeader;
    for (WORD i = 0; i < nt.FileHeader.NumberOfSections; ++i) {
        IMAGE_SECTION_HEADER sh{};
        if (!safe_read(sec_base + i * sizeof(IMAGE_SECTION_HEADER), &sh, sizeof(sh))) {
            break;
        }
        SectionInfo s{};
        char name_buf[9]{};
        std::memcpy(name_buf, sh.Name, 8);
        s.name = name_buf;
        s.virtual_address = sh.VirtualAddress;
        s.virtual_size = sh.Misc.VirtualSize;
        s.raw_ptr = sh.PointerToRawData;
        s.raw_size = sh.SizeOfRawData;
        s.characteristics = sh.Characteristics;
        info.sections.push_back(std::move(s));
    }
    return info;
}

std::optional<SectionInfo> find_section(const ModuleInfo& mod, std::string_view name) {
    for (const auto& s : mod.sections) {
        if (s.name == name) {
            return s;
        }
    }
    return std::nullopt;
}

bool is_xcode_decrypted(uint64_t* non_zero_bytes_out,
                        uint64_t* total_sampled_out,
                        double* entropy_out) {
    const ModuleInfo mod = get_main_module_info();
    auto xcode = find_section(mod, ".xcode");
    if (!xcode.has_value() || xcode->virtual_size == 0) {
        if (non_zero_bytes_out) *non_zero_bytes_out = 0;
        if (total_sampled_out) *total_sampled_out = 0;
        if (entropy_out) *entropy_out = 0.0;
        return false;
    }

    // Sample up to 2 MB across the beginning & middle of .xcode in 4 KB pages.
    constexpr size_t kPage = 4096;
    const size_t max_bytes = std::min<size_t>(xcode->virtual_size, 2u * 1024u * 1024u);
    std::vector<uint8_t> buf(kPage);
    std::array<uint64_t, 256> hist{};
    uint64_t non_zero = 0;
    uint64_t total = 0;

    for (size_t off = 0; off < max_bytes; off += kPage * 4) {
        const uintptr_t addr = mod.base + xcode->virtual_address + off;
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) == 0) {
            continue;
        }
        if (mbi.State != MEM_COMMIT || !is_readable_protect(mbi.Protect)) {
            continue;
        }
        if (!safe_read(addr, buf.data(), kPage)) {
            continue;
        }
        for (uint8_t b : buf) {
            ++hist[b];
            if (b != 0) {
                ++non_zero;
            }
        }
        total += kPage;
    }

    const double ent = compute_entropy(hist, total);
    if (non_zero_bytes_out) *non_zero_bytes_out = non_zero;
    if (total_sampled_out) *total_sampled_out = total;
    if (entropy_out) *entropy_out = ent;

    // Decrypted x64 code typically has >25% non-zero bytes and entropy in [4.5, 7.6].
    return total > 0 && non_zero > (total / 4) && ent > 3.5;
}

std::optional<size_t> aob_scan(const uint8_t* data, size_t size, std::string_view pattern) {
    if (data == nullptr || size == 0) {
        return std::nullopt;
    }
    std::vector<PatternByte> pat;
    if (!parse_aob(pattern, pat) || pat.size() > size) {
        return std::nullopt;
    }

    const size_t limit = size - pat.size();
    for (size_t i = 0; i <= limit; ++i) {
        bool match = true;
        for (size_t j = 0; j < pat.size(); ++j) {
            if (!pat[j].wildcard && data[i + j] != pat[j].value) {
                match = false;
                break;
            }
        }
        if (match) {
            return i;
        }
    }
    return std::nullopt;
}

std::optional<uintptr_t> aob_scan_section(std::string_view section_name, std::string_view pattern) {
    const ModuleInfo mod = get_main_module_info();
    auto sec = find_section(mod, section_name);
    if (!sec.has_value() || sec->virtual_size == 0) {
        return std::nullopt;
    }

    std::vector<PatternByte> pat;
    if (!parse_aob(pattern, pat)) {
        return std::nullopt;
    }

    constexpr size_t kChunk = 64 * 1024;
    const size_t overlap = pat.size() > 1 ? pat.size() - 1 : 0;
    std::vector<uint8_t> buf(kChunk + overlap);
    size_t valid_tail = 0;

    for (size_t off = 0; off < sec->virtual_size; off += kChunk) {
        const size_t to_read = std::min<size_t>(kChunk, sec->virtual_size - off);
        std::fill(buf.begin() + valid_tail, buf.begin() + valid_tail + to_read, 0);

        for (size_t sub = 0; sub < to_read; sub += 4096) {
            const size_t psize = std::min<size_t>(4096, to_read - sub);
            const uintptr_t addr = mod.base + sec->virtual_address + off + sub;
            MEMORY_BASIC_INFORMATION mbi{};
            if (VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) != 0 &&
                mbi.State == MEM_COMMIT && is_readable_protect(mbi.Protect)) {
                safe_read(addr, buf.data() + valid_tail + sub, psize);
            }
        }

        const size_t total = valid_tail + to_read;
        if (auto pos = aob_scan(buf.data(), total, pattern)) {
            return mod.base + sec->virtual_address + off - valid_tail + *pos;
        }

        if (overlap > 0 && total >= overlap) {
            std::memmove(buf.data(), buf.data() + total - overlap, overlap);
            valid_tail = overlap;
        } else {
            valid_tail = 0;
        }
    }
    return std::nullopt;
}

bool dump_main_module(const std::filesystem::path& out_bin, std::string& summary_out) {
    const ModuleInfo mod = get_main_module_info();
    if (mod.base == 0 || mod.size_of_image == 0) {
        summary_out = "ERROR: invalid main module header";
        return false;
    }

    std::error_code ec;
    if (out_bin.has_parent_path()) {
        std::filesystem::create_directories(out_bin.parent_path(), ec);
    }

    std::vector<uint8_t> image(mod.size_of_image, 0);
    constexpr size_t kPage = 4096;
    uint64_t readable_pages = 0;
    uint64_t total_pages = 0;

    for (size_t off = 0; off < mod.size_of_image; off += kPage) {
        const size_t len = std::min<size_t>(kPage, mod.size_of_image - off);
        const uintptr_t addr = mod.base + off;
        ++total_pages;

        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) == 0) {
            continue;
        }
        if (mbi.State != MEM_COMMIT || !is_readable_protect(mbi.Protect)) {
            continue;
        }
        if (safe_read(addr, image.data() + off, len)) {
            ++readable_pages;
        }
    }

    {
        std::ofstream ofs(out_bin, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            summary_out = "ERROR: could not open output bin for writing";
            return false;
        }
        ofs.write(reinterpret_cast<const char*>(image.data()),
                  static_cast<std::streamsize>(image.size()));
        if (!ofs) {
            summary_out = "ERROR: write failed";
            return false;
        }
    }

    // Write companion .meta.json next to .bin
    std::filesystem::path meta_path = out_bin;
    meta_path.replace_extension(".meta.json");

    std::ostringstream json;
    json << "{\n"
         << "  \"image_base\": \"0x" << std::hex << mod.base << "\",\n"
         << "  \"size_of_image\": " << std::dec << mod.size_of_image << ",\n"
         << "  \"timestamp\": \"0x" << std::hex << mod.timestamp << "\",\n"
         << "  \"readable_pages\": " << std::dec << readable_pages << ",\n"
         << "  \"total_pages\": " << std::dec << total_pages << ",\n"
         << "  \"sections\": [\n";

    for (size_t i = 0; i < mod.sections.size(); ++i) {
        const auto& s = mod.sections[i];
        std::array<uint64_t, 256> hist{};
        uint64_t non_zero = 0;
        uint64_t counted = 0;
        const size_t start = std::min<size_t>(s.virtual_address, image.size());
        const size_t end = std::min<size_t>(start + s.virtual_size, image.size());
        for (size_t p = start; p < end; ++p) {
            const uint8_t b = image[p];
            ++hist[b];
            if (b != 0) ++non_zero;
            ++counted;
        }
        const double ent = compute_entropy(hist, counted);

        json << "    {"
             << "\"name\": \"" << s.name << "\", "
             << "\"va\": \"0x" << std::hex << s.virtual_address << "\", "
             << "\"vsize\": " << std::dec << s.virtual_size << ", "
             << "\"flags\": \"0x" << std::hex << s.characteristics << "\", "
             << "\"non_zero\": " << std::dec << non_zero << ", "
             << "\"entropy\": " << ent
             << "}";
        if (i + 1 < mod.sections.size()) {
            json << ",";
        }
        json << "\n";
    }
    json << "  ]\n}\n";

    {
        std::ofstream mfs(meta_path, std::ios::binary | std::ios::trunc);
        const std::string ms = json.str();
        mfs.write(ms.data(), static_cast<std::streamsize>(ms.size()));
    }

    std::ostringstream sum;
    sum << "OK dumped " << mod.size_of_image << " bytes ("
        << readable_pages << "/" << total_pages << " pages) to " << out_bin.string();
    summary_out = sum.str();
    return true;
}

std::string hex_peek(uintptr_t addr, size_t len) {
    if (len == 0 || len > 512) {
        return "ERROR: len must be 1..512";
    }
    std::vector<uint8_t> buf(len, 0);
    if (!safe_read(addr, buf.data(), len)) {
        return "ERROR: ReadProcessMemory failed";
    }
    std::ostringstream oss;
    char tmp[8]{};
    for (size_t i = 0; i < len; ++i) {
        std::snprintf(tmp, sizeof(tmp), "%02X", buf[i]);
        oss << tmp;
        if (i + 1 < len) {
            oss << ((i % 16 == 15) ? '\n' : ' ');
        }
    }
    return oss.str();
}

}  // namespace swbfvr::mem
