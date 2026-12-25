#include "safety/offline_guard.hpp"

#include "common/mem.hpp"
#include "common/version.hpp"

#include <windows.h>
#include <algorithm>
#include <cctype>
#include <filesystem>

namespace swbfvr::safety {

namespace {

std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

}  // namespace

GuardStatus evaluate(bool allow_non_game) {
    GuardStatus st{};

    wchar_t exe_path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
    std::filesystem::path p(exe_path);
    st.exe_name = p.filename().string();

    const std::string low_exe = to_lower(st.exe_name);
    st.is_target_exe = (low_exe == "starwarsbattlefront.exe");

    const mem::ModuleInfo mod = mem::get_main_module_info();
    st.timestamp = mod.timestamp;
    st.timestamp_matches = (mod.timestamp == SWBFVR_EXPECTED_PE_TIMESTAMP ||
                             mod.timestamp == SWBFVR_EXPECTED_PE_TIMESTAMP_DEC2026);

    const std::string cmd = to_lower(GetCommandLineA() ? GetCommandLineA() : "");
    if (cmd.find("-online") != std::string::npos ||
        cmd.find("-mp") != std::string::npos ||
        cmd.find("+connect") != std::string::npos) {
        st.online_flag_blocked = true;
    }

    if (st.online_flag_blocked) {
        st.safe = false;
        st.reason = "Blocked: online/multiplayer command-line flag detected";
        return st;
    }

    if (!st.is_target_exe && !allow_non_game) {
        st.safe = false;
        st.reason = "Skipped: host process is not starwarsbattlefront.exe (" + st.exe_name + ")";
        return st;
    }

    st.safe = true;
    st.reason = st.timestamp_matches
        ? "OK: offline guard passed (supported build)"
        : "OK: offline guard passed (unknown build, engine hooks stay off)";
    return st;
}

}  // namespace swbfvr::safety
