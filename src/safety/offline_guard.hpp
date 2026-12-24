#pragma once

#include <string>

namespace swbfvr::safety {

struct GuardStatus {
    bool safe = false;
    bool is_target_exe = false;
    bool timestamp_matches = false;
    bool online_flag_blocked = false;
    std::string exe_name;
    uint32_t timestamp = 0;
    std::string reason;
};

GuardStatus evaluate(bool allow_non_game = false);

}  // namespace swbfvr::safety
