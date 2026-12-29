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
// Horizon lock: the aimer's pitch is set to the head/hand pitch every update instead of following its
// changes, so stick, mouse or recoil can't leave the view tilted.
void set_horizon_lock(bool enabled);
float next_aim_pitch(float current, float source, float source_delta, bool delta_valid, float sign, bool locked);
// Limits how fast the game itself may turn the aim (stick turning speeds up while held, without a firm limit).
void set_max_turn_speed(float deg_per_s);
float cap_turn(float yaw_delta, float dt_s, float max_deg_per_s);
std::string format_turning();
void request_aim_recenter();
void add_snap_turn_yaw(float openxr_yaw_delta_rad);
void set_head_aim_signs(float yaw_sign, float pitch_sign);
HeadAimState get_head_aim_state();

// One aimer update: the angles written to the game and the head/hand angles they came from.
struct AimRecord {
    float game_yaw = 0.0f;
    float game_pitch = 0.0f;
    float applied_yaw = 0.0f;
    float applied_pitch = 0.0f;
};
enum class AimMatch { None, Newest, Older, Between };
// The newest aim updates, first = latest, with the time step and turn the game used for it.
struct AimTrail {
    AimRecord records[3]{};
    int count = 0;
    float dt_s = 0.0f;
    float game_turn = 0.0f;
    uint32_t updates = 0;
};
AimTrail latest_aim_trail();
// Finds which update (records[0] = newest) a game camera with these angles was built from.
AimMatch match_aim_record(const AimRecord* records, size_t count, float cam_yaw, float cam_pitch, AimRecord& out);
// While alive, get_head_aim_state() on this thread reports the aim matching `game_transform`.
class CameraAimScope {
public:
    explicit CameraAimScope(const float game_transform[16]);
    ~CameraAimScope();
    CameraAimScope(const CameraAimScope&) = delete;
    CameraAimScope& operator=(const CameraAimScope&) = delete;
};
std::string format_aim_sync();
std::string format_aim_status();

}  // namespace swbfvr::hooks
