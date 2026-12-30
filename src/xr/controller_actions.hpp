#pragma once

#include "common/math.hpp"

#include <windows.h>
#include <xinput.h>
#include <openxr/openxr.h>
#include <array>
#include <cstdint>

namespace swbfvr::xr {

enum class ShortcutAction {
    None = 0,
    Recenter,
    ToggleAimMode,
    ToggleHud,
    CycleVrMode,
    ToggleFirstPerson,
    ToggleVrMenu,
};

struct ShortcutResult {
    ShortcutAction action = ShortcutAction::None;
    bool emit_menu_start_pulse = false;
};

struct HandPose {
    bool valid = false;
    math::Vec3 position{};
    math::Quat orientation{};
};

struct ControllerState {
    bool active = false;
    float move_x = 0.0f;
    float move_y = 0.0f;
    float look_x = 0.0f;
    float look_y = 0.0f;
    float left_trigger = 0.0f;
    float right_trigger = 0.0f;
    float left_grip = 0.0f;
    float right_grip = 0.0f;
    bool a = false;
    bool b = false;
    bool x = false;
    bool y = false;
    bool left_stick_click = false;
    bool right_stick_click = false;
    bool menu = false;
    bool left_bumper = false;         // Dedicated L1/shoulder bumper (e.g. Steam Frame)
    bool right_bumper = false;        // Dedicated R1/shoulder bumper (e.g. Steam Frame)
    bool thumbrest[2]{false, false};  // Left, right thumb touching the rest pad
    bool thumbrest_supported = false;
    uint16_t raw_dpad = 0;            // Physical D-pad XINPUT_GAMEPAD_DPAD_* bits (e.g. Steam Frame)
    uint16_t dpad = 0;                // XINPUT_GAMEPAD_DPAD_* bits from StickDpadProcessor

    std::array<HandPose, 2> aim_poses{};
    std::array<HandPose, 2> grip_poses{};
};

struct XInputMappingOptions {
    bool left_handed_triggers = false;
    bool left_handed_swap_sticks = false;
    bool suppress_left_grip = false;
    bool suppress_right_grip = false;
    bool lock_look_pitch = false;  // Drop the look stick's vertical axis
};

XINPUT_GAMEPAD map_to_xinput(const ControllerState& state);
XINPUT_GAMEPAD map_to_xinput(const ControllerState& state, const XInputMappingOptions& opts);

class SnapTurnProcessor {
public:
    void reset();
    // Returns signed yaw delta in radians (OpenXR +Y-up: +left / -right) when a snap step fires.
    float update(float stick_x, uint64_t now_ms, float snap_deg);

private:
    int active_dir_ = 0;
    uint64_t last_fire_ms_ = 0;
};

enum class GestureEvent {
    None = 0,
    MeleeSwing,
    CoolingFlush,
};

struct GestureResult {
    GestureEvent event = GestureEvent::None;
    int hand_mask = 0;  // 1=left, 2=right, 3=both
};

class PhysicalGestureDetector {
public:
    void reset();
    GestureResult update(const ControllerState& state,
                         uint64_t now_ms,
                         bool enable_melee,
                         bool enable_cooling,
                         bool left_handed);

private:
    bool has_prev_[2]{false, false};
    math::Vec3 prev_pos_[2]{};
    uint64_t prev_ms_ = 0;
    int fast_frames_[2]{0, 0};
    float swing_dist_[2]{0.0f, 0.0f};
    float prev_hand_dist_ = 1.0f;
    bool has_prev_dist_ = false;
    uint64_t last_melee_ms_ = 0;
    uint64_t last_cooling_ms_ = 0;
};

// Turns the look stick into a D-pad while the other thumb is on its rest pad or Menu is held.
class StickDpadProcessor {
public:
    void reset();
    // Sets state.dpad and hides the stick from the game while it is in use.
    // Returns the direction bit on the frame it is first pressed, otherwise 0.
    uint16_t process(ControllerState& state, bool enabled, bool swap_sticks);

private:
    bool owned_ = false;   // The stick belongs to the D-pad until it returns to center
    uint16_t dir_ = 0;
};

class ControllerShortcutProcessor {
public:
    void reset();
    // Call when the held Menu button was used for something else, so releasing it does not open the pause menu.
    void mark_menu_used() { menu_chord_used_ = menu_chord_used_ || menu_holding_; }
    ShortcutResult process(ControllerState& state, uint64_t now_ms, bool enabled);

private:
    bool l3r3_holding_ = false;
    bool l3r3_fired_ = false;
    uint64_t l3r3_start_ms_ = 0;

    bool menu_holding_ = false;
    bool menu_chord_used_ = false;
    uint64_t menu_start_ms_ = 0;

    bool prev_a_ = false;
    bool prev_b_ = false;
    bool prev_x_ = false;
    bool prev_y_ = false;
    bool prev_l3_ = false;
    bool prev_r3_ = false;
    uint8_t suppress_mask_ = 0;
};

class ControllerActions {
public:
    bool create(XrInstance instance,
                XrSession session,
                bool enable_frame_controller = false,
                bool enable_thumbrest = true);
    void destroy();
    void poll(XrSession session, XrSpace base_space, XrTime predicted_time, ControllerState& out_state);
    void log_current_profiles(XrInstance instance, XrSession session) const;
    // Aim poses only, for the frame being predicted. Safe to call from the frame-wait thread.
    void locate_aim_poses(XrSpace base_space, XrTime time, HandPose out[2]) const;
    void apply_haptics(XrSession session, float left_amp, float right_amp);
    void stop_haptics(XrSession session);

private:
    XrActionSet action_set_ = XR_NULL_HANDLE;
    XrPath hand_paths_[2]{XR_NULL_PATH, XR_NULL_PATH};

    XrAction move_ = XR_NULL_HANDLE;
    XrAction look_ = XR_NULL_HANDLE;
    XrAction left_trigger_ = XR_NULL_HANDLE;
    XrAction right_trigger_ = XR_NULL_HANDLE;
    XrAction left_grip_ = XR_NULL_HANDLE;
    XrAction right_grip_ = XR_NULL_HANDLE;
    XrAction a_ = XR_NULL_HANDLE;
    XrAction b_ = XR_NULL_HANDLE;
    XrAction x_ = XR_NULL_HANDLE;
    XrAction y_ = XR_NULL_HANDLE;
    XrAction left_stick_click_ = XR_NULL_HANDLE;
    XrAction right_stick_click_ = XR_NULL_HANDLE;
    XrAction menu_ = XR_NULL_HANDLE;
    XrAction left_bumper_ = XR_NULL_HANDLE;
    XrAction right_bumper_ = XR_NULL_HANDLE;
    XrAction dpad_up_ = XR_NULL_HANDLE;
    XrAction dpad_down_ = XR_NULL_HANDLE;
    XrAction dpad_left_ = XR_NULL_HANDLE;
    XrAction dpad_right_ = XR_NULL_HANDLE;
    XrAction thumbrest_[2]{XR_NULL_HANDLE, XR_NULL_HANDLE};
    bool has_frame_actions_ = false;
    bool has_thumbrest_actions_ = false;
    bool thumbrest_logged_ = false;
    bool thumbrest_touch_logged_ = false;
    bool first_left_stick_logged_ = false;
    bool first_right_stick_logged_ = false;
    bool first_left_btn_logged_ = false;
    bool first_right_btn_logged_ = false;
    XrAction aim_pose_ = XR_NULL_HANDLE;
    XrAction grip_pose_ = XR_NULL_HANDLE;
    XrAction haptic_ = XR_NULL_HANDLE;

    XrSpace aim_spaces_[2]{XR_NULL_HANDLE, XR_NULL_HANDLE};
    XrSpace grip_spaces_[2]{XR_NULL_HANDLE, XR_NULL_HANDLE};
    bool left_grip_latched_ = false;
    bool right_grip_latched_ = false;
    bool haptic_active_[2]{false, false};
};

}  // namespace swbfvr::xr
