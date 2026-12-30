#pragma once

#include "common/math.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

// Makes shots start at the gun drawn in the player's hand instead of the soldier's eye.
namespace swbfvr::hooks::muzzle {

struct Settings {
    bool enabled = true;
    float right_m = -0.05f;
    float up_m = 0.12f;
    float forward_m = 0.85f;
};

// Weapon pose for the given aim, or false if the hand isn't tracked.
using PoseProvider = std::function<bool(float aim_yaw, float aim_pitch, math::FirstPersonWeaponDelta& out)>;

void start(const std::filesystem::path& report_path, PoseProvider provider);
void set_settings(const Settings& s);
void on_aim_update(uintptr_t aimer, float aim_yaw, float aim_pitch, bool hand_aim);
void on_drawn(const math::FirstPersonWeaponDelta& delta);  // The weapon pose used for a rendered frame, for the log
bool get_active_muzzle_offset(math::Vec3& out_offset_m); // Current live 3D muzzle offset in tracking space relative to soldier eye when Fire From Gun is active
std::string current_weapon();  // The game's asset name for the weapon in hand, empty if it can't be told
bool weapon_pending();         // True for a few seconds after a respawn, until the weapon is known
void on_tick(bool aim_live);   // Puts the game's own values back once hand aiming stops

}  // namespace swbfvr::hooks::muzzle
