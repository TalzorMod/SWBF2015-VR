#pragma once

#include "hooks/aim_hook.hpp"
#include "xr/xr_session.hpp"

#include <cstdint>
#include <functional>
#include <string>

namespace swbfvr::hooks {

using CameraPoseProvider = std::function<bool(bool advance_frame,
                                              int& out_eye_idx,
                                              xr::EyeRenderTargetPose& out_pose,
                                              float& out_world_scale,
                                              xr::HeadAimTracking& out_aim)>;

struct CameraPatchMatch {
    float base_transform[16]{};
    float previous_transform[16]{};  // The game's camera one frame earlier
    AimTrail trail{};                // Aim updates known when this camera was made
    xr::HeadAimTracking aim{};
    uint32_t age = 0;
};

struct CameraMatchStats {
    uint64_t hits = 0;
    uint64_t aged_hits = 0;
    uint64_t misses = 0;
};

bool install_camera_hook(CameraPoseProvider provider);
void remove_camera_hook();
void set_camera_override_active(bool active);
void call_original_rv_update(uintptr_t rv, uint32_t mask);
bool get_base_game_transform(float out_tf[16]);
bool get_base_game_transform_if_matching(const float cur_tf[16], float out_tf[16]);
void record_camera_patch(const float base_tf[16],
                         const float patched_tf[16],
                         const xr::HeadAimTracking& aim,
                         uint64_t now_ms = 0);
void reset_camera_patch_history();
bool match_camera_patch(const float cur_tf[16],
                        CameraPatchMatch& out_match,
                        uint64_t now_ms = 0);
CameraMatchStats get_camera_match_stats();
uint64_t get_camera_hook_hits();
std::string format_rv_trace();

}  // namespace swbfvr::hooks
