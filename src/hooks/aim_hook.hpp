#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace swbfvr::hooks {

enum class AimMode {
    Off = 0,
    Head = 1,
    Hand = 2,
};

struct AimSourceSample {
    float yaw_rad = 0.0f;
    float pitch_rad = 0.0f;
    float head_yaw_rad = 0.0f;
    bool is_hand = false;
    bool hand_tracked = false;
};

using AimPoseProvider = std::function<bool(AimSourceSample& out_sample)>;

struct HeadAimState {
    bool active = false;
    bool live = false;
    bool is_hand = false;
    bool hand_tracked = false;
    float applied_yaw = 0.0f;
    float applied_pitch = 0.0f;
    float last_game_yaw = 0.0f;
    float last_game_pitch = 0.0f;
    float yaw_sign = -1.0f;
    float pitch_sign = 1.0f;
    uint64_t hits = 0;
    uint64_t respawn_count = 0;
};

const char* aim_mode_name(AimMode m);
bool install_aim_hook(AimPoseProvider provider);
void remove_aim_hook();
void set_head_aim_active(bool active);
void request_aim_recenter();
void add_snap_turn_yaw(float openxr_yaw_delta_rad);
void set_head_aim_signs(float yaw_sign, float pitch_sign);
HeadAimState get_head_aim_state();
std::string format_aim_status();

}  // namespace swbfvr::hooks
