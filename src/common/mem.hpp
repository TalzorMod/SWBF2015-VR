#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace swbfvr::mem {

struct SectionInfo {
    std::string name;
    uint32_t virtual_address = 0;
    uint32_t virtual_size = 0;
    uint32_t raw_ptr = 0;
    uint32_t raw_size = 0;
    uint32_t characteristics = 0;
};

struct ModuleInfo {
    uintptr_t base = 0;
    uint32_t size_of_image = 0;
    uint32_t timestamp = 0;
    bool has_aslr = false;
    std::vector<SectionInfo> sections;
};

bool safe_read(uintptr_t addr, void* out_buf, size_t len);
// Same for writing. Unlike WriteProcessMemory it doesn't first measure the surrounding memory region, which
// takes milliseconds in this game's multi-gigabyte heaps.
bool safe_write(uintptr_t addr, const void* buf, size_t len);
ModuleInfo get_main_module_info();
std::optional<SectionInfo> find_section(const ModuleInfo& mod, std::string_view name);

bool is_xcode_decrypted(uint64_t* non_zero_bytes_out = nullptr,
                        uint64_t* total_sampled_out = nullptr,
                        double* entropy_out = nullptr);

std::optional<size_t> aob_scan(const uint8_t* data, size_t size, std::string_view pattern);
std::optional<uintptr_t> aob_scan_section(std::string_view section_name, std::string_view pattern);

bool dump_main_module(const std::filesystem::path& out_bin, std::string& summary_out);
std::string hex_peek(uintptr_t addr, size_t len);

}  // namespace swbfvr::mem
