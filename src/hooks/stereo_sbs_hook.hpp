#pragma once

#include "hooks/camera_hook.hpp"
#include "xr/xr_session.hpp"

#include <cstdint>
#include <functional>
#include <string>

namespace swbfvr::hooks {

using StereoPairProvider = std::function<bool(const xr::HeadAimTracking* matched_aim,
                                              xr::EyeRenderTargetPose& out_left,
                                              xr::EyeRenderTargetPose& out_right,
                                              float& out_world_scale,
                                              float& out_sbs_res_scale)>;
using WeaponPoseProvider = std::function<bool(const xr::HeadAimTracking* matched_aim,
                                              xr::WeaponHandPose& out_hand,
                                              float& out_world_scale)>;

struct NativeEyeRenderTargets {
    uintptr_t rtv[2]{};
    uintptr_t depth[2]{};
    uint32_t width = 0;
    uint32_t height = 0;
    bool active = false;
};

enum class WorldViewMode : int {
    Off = 0,
    StereoSBS = 1,
    NativeMono = 2,
};

bool install_stereo_sbs_hook(StereoPairProvider provider);
void remove_stereo_sbs_hook();
void set_weapon_6dof_provider(WeaponPoseProvider provider);
void set_weapon_6dof_enabled(bool enabled);
void set_weapon_y_offset(float y_offset_m);
// Which moment the game placed the arms at: 0 camera, 1 latest aim, 2 aim before it, 3 previous camera.
void set_arm_sync(int mode);
bool choose_rig_transform(int mode, const hooks::CameraPatchMatch& cam, float out[16]);
// The weapon placement used for StereoSBS rendering.
math::FirstPersonWeaponDelta weapon_delta_for(const xr::WeaponHandPose& pose);
void set_world_view_mode(WorldViewMode mode);
void set_stereo_sbs_active(bool active);
void notify_sbs_respawn();
void set_native_eye_render_targets(const NativeEyeRenderTargets& rt);
bool is_using_native_eye_rt();
bool is_foreground_enabled();
uint64_t get_stereo_sbs_hits();
uint64_t get_weapon_6dof_hits();
std::string format_sbs_status();

}  // namespace swbfvr::hooks
