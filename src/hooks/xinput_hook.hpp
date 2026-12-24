#pragma once

#include "xr/controller_actions.hpp"

#include <cstdint>

namespace swbfvr::hooks {

struct RumbleState {
    float left = 0.0f;
    float right = 0.0f;
};

void install_xinput_hook();
void remove_xinput_hook();
void set_virtual_gamepad_enabled(bool enabled);
void set_virtual_gamepad_options(const xr::XInputMappingOptions& opts);
void publish_virtual_gamepad_state(const xr::ControllerState& state);
void pulse_virtual_buttons(uint16_t buttons, uint32_t duration_ms);
RumbleState get_virtual_rumble();
void trigger_haptic_pulse(int hand_mask, float amplitude, uint32_t duration_ms);
uint64_t get_rumble_packets();

}  // namespace swbfvr::hooks
