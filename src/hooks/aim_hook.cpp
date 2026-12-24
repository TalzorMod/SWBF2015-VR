#include "hooks/aim_hook.hpp"

#include "common/log.hpp"
#include "common/math.hpp"
#include "common/mem.hpp"
#include "engine/frostbite.hpp"

#include <MinHook.h>
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <sstream>

namespace swbfvr::hooks {

namespace {

using AimAssistUpdateFn = void (*)(uintptr_t aimer, uintptr_t ctx);

AimAssistUpdateFn g_orig_aim_update = nullptr;
void* g_aim_target = nullptr;
bool g_installed = false;

std::mutex g_provider_mutex;
AimPoseProvider g_provider;

std::atomic<bool> g_active{false};
std::atomic<bool> g_recenter_pending{false};
std::atomic<uint64_t> g_hits{0};

std::mutex g_state_mutex;
bool g_has_prev = false;
bool g_live_valid = false;
bool g_prev_is_hand = false;
bool g_last_is_hand = false;
bool g_last_hand_tracked = false;
float g_prev_hmd_yaw = 0.0f;
float g_prev_hmd_pitch = 0.0f;
float g_applied_yaw = 0.0f;
float g_applied_pitch = 0.0f;
float g_last_game_yaw = 0.0f;
float g_last_game_pitch = 0.0f;
float g_yaw_sign = -1.0f;
float g_pitch_sign = 1.0f;
float g_pending_snap_yaw = 0.0f;
uint64_t g_last_tick_ms = 0;
uintptr_t g_last_aimer = 0;
uint64_t g_respawn_count = 0;

bool safe_write_float(uintptr_t addr, float value) {
    SIZE_T written = 0;
    return WriteProcessMemory(GetCurrentProcess(),
                              reinterpret_cast<LPVOID>(addr),
                              &value,
                              sizeof(value),
                              &written) != FALSE &&
           written == sizeof(value);
}

void detour_aim_assist_update(uintptr_t aimer, uintptr_t ctx) {
    g_orig_aim_update(aimer, ctx);

    g_hits.fetch_add(1, std::memory_order_relaxed);
    const uint64_t now = GetTickCount64();

    if (!g_active.load(std::memory_order_relaxed) || aimer == 0) {
        std::lock_guard<std::mutex> lock(g_state_mutex);
        g_has_prev = false;
        g_live_valid = false;
        g_pending_snap_yaw = 0.0f;
        return;
    }

    AimPoseProvider provider_copy;
    {
        std::lock_guard<std::mutex> lock(g_provider_mutex);
        provider_copy = g_provider;
    }
    AimSourceSample src{};
    if (!provider_copy || !provider_copy(src) ||
        !std::isfinite(src.yaw_rad) || !std::isfinite(src.pitch_rad) ||
        !std::isfinite(src.head_yaw_rad)) {
        return;
    }

    std::lock_guard<std::mutex> lock(g_state_mutex);
    float cur_yaw = 0.0f;
    float cur_pitch = 0.0f;
    if (!mem::safe_read(aimer + engine::offsets::kAimAssistYaw, &cur_yaw, sizeof(cur_yaw)) ||
        !mem::safe_read(aimer + engine::offsets::kAimAssistPitch, &cur_pitch, sizeof(cur_pitch)) ||
        !std::isfinite(cur_yaw) || !std::isfinite(cur_pitch)) {
        return;
    }

    const bool recenter = g_recenter_pending.exchange(false, std::memory_order_relaxed);
    constexpr float kMaxPitchRad = 1.466f;  // ~84 deg (AimAssist clamps to ~85 deg)

    const bool gap_or_new = (!g_has_prev || (now - g_last_tick_ms) > 250 || aimer != g_last_aimer);
    if (g_has_prev && ((now - g_last_tick_ms) > 250 || aimer != g_last_aimer)) {
        ++g_respawn_count;
        log::write("aim_hook: respawn/resume detected (#%llu gap=%llums aimer=0x%llX->0x%llX)",
                   static_cast<unsigned long long>(g_respawn_count),
                   static_cast<unsigned long long>(now - g_last_tick_ms),
                   static_cast<unsigned long long>(g_last_aimer),
                   static_cast<unsigned long long>(aimer));
    }

    const bool mode_switched = g_has_prev && (src.is_hand != g_prev_is_hand);

    const float snap_yaw = g_pending_snap_yaw;
    g_pending_snap_yaw = 0.0f;

    if (gap_or_new || recenter) {
        if (gap_or_new && src.is_hand && src.hand_tracked) {
            const float rel_hand_yaw = math::wrap_angle_pi(src.yaw_rad - src.head_yaw_rad);
            cur_yaw = math::wrap_angle_2pi(cur_yaw + g_yaw_sign * rel_hand_yaw);
            safe_write_float(aimer + engine::offsets::kAimAssistYaw, cur_yaw);
            safe_write_float(aimer + engine::offsets::kAimAssistYawTarget, cur_yaw);
        }
        const float target_pitch = std::clamp(g_pitch_sign * src.pitch_rad, -kMaxPitchRad, kMaxPitchRad);
        safe_write_float(aimer + engine::offsets::kAimAssistPitch, target_pitch);
        safe_write_float(aimer + engine::offsets::kAimAssistPitchTarget, target_pitch);
        cur_pitch = target_pitch;
        g_prev_hmd_yaw = src.yaw_rad;
        g_prev_hmd_pitch = src.pitch_rad;
        g_has_prev = true;
    } else if (mode_switched) {
        const float align_dyaw = math::wrap_angle_pi(src.yaw_rad - g_applied_yaw);
        cur_yaw = math::wrap_angle_2pi(cur_yaw + g_yaw_sign * (align_dyaw + snap_yaw));
        const float target_pitch = std::clamp(g_pitch_sign * src.pitch_rad, -kMaxPitchRad, kMaxPitchRad);
        safe_write_float(aimer + engine::offsets::kAimAssistYaw, cur_yaw);
        safe_write_float(aimer + engine::offsets::kAimAssistYawTarget, cur_yaw);
        safe_write_float(aimer + engine::offsets::kAimAssistPitch, target_pitch);
        safe_write_float(aimer + engine::offsets::kAimAssistPitchTarget, target_pitch);
        cur_pitch = target_pitch;
        g_prev_hmd_yaw = src.yaw_rad;
        g_prev_hmd_pitch = src.pitch_rad;
    } else {
        const float dyaw = math::wrap_angle_pi(src.yaw_rad - g_prev_hmd_yaw);
        const float dpitch = src.pitch_rad - g_prev_hmd_pitch;
        const bool valid_hmd = (std::fabs(dyaw) < 1.5f && std::fabs(dpitch) < 1.5f);
        if (valid_hmd || std::fabs(snap_yaw) > 1e-5f) {
            const float eff_dyaw = (valid_hmd ? dyaw : 0.0f) + snap_yaw;
            const float eff_dpitch = valid_hmd ? dpitch : 0.0f;
            cur_yaw = math::wrap_angle_2pi(cur_yaw + g_yaw_sign * eff_dyaw);
            cur_pitch = std::clamp(cur_pitch + g_pitch_sign * eff_dpitch, -kMaxPitchRad, kMaxPitchRad);
            safe_write_float(aimer + engine::offsets::kAimAssistYaw, cur_yaw);
            safe_write_float(aimer + engine::offsets::kAimAssistYawTarget, cur_yaw);
            safe_write_float(aimer + engine::offsets::kAimAssistPitch, cur_pitch);
            safe_write_float(aimer + engine::offsets::kAimAssistPitchTarget, cur_pitch);
        }
        g_prev_hmd_yaw = src.yaw_rad;
        g_prev_hmd_pitch = src.pitch_rad;
    }

    g_last_aimer = aimer;
    g_prev_is_hand = src.is_hand;
    g_last_is_hand = src.is_hand;
    g_last_hand_tracked = src.hand_tracked;
    g_applied_yaw = src.yaw_rad;
    g_applied_pitch = src.pitch_rad;
    g_last_game_yaw = cur_yaw;
    g_last_game_pitch = cur_pitch;
    g_last_tick_ms = now;
    g_live_valid = true;
}

}  // namespace

const char* aim_mode_name(AimMode m) {
    switch (m) {
        case AimMode::Off: return "off";
        case AimMode::Head: return "head";
        case AimMode::Hand: return "hand";
    }
    return "head";
}

bool install_aim_hook(AimPoseProvider provider) {
    if (g_installed) {
        return true;
    }

    {
        std::lock_guard<std::mutex> lock(g_provider_mutex);
        g_provider = std::move(provider);
    }

    const auto mod = mem::get_main_module_info();
    if (mod.base != 0x140000000ull || mod.timestamp != engine::offsets::kBuildTimestamp) {
        log::write("aim_hook: skipped (build ts=0x%08X != 0x%08X)",
                   mod.timestamp, engine::offsets::kBuildTimestamp);
        return false;
    }

    constexpr uint8_t kExpectedPrologue[17] = {
        0x48, 0x89, 0xE0, 0x48, 0x89, 0x58, 0x18, 0x48,
        0x89, 0x70, 0x20, 0x55, 0x57, 0x41, 0x56, 0x48, 0x8D
    };
    uint8_t actual[17]{};
    if (!mem::safe_read(engine::offsets::kAimAssistUpdateFn, actual, sizeof(actual)) ||
        std::memcmp(actual, kExpectedPrologue, sizeof(kExpectedPrologue)) != 0) {
        log::write("aim_hook: prologue mismatch at 0x%llX",
                   static_cast<unsigned long long>(engine::offsets::kAimAssistUpdateFn));
        return false;
    }

    g_aim_target = reinterpret_cast<void*>(engine::offsets::kAimAssistUpdateFn);
    if (MH_CreateHook(g_aim_target, reinterpret_cast<void*>(&detour_aim_assist_update),
                      reinterpret_cast<void**>(&g_orig_aim_update)) != MH_OK ||
        MH_EnableHook(g_aim_target) != MH_OK) {
        log::write("aim_hook: MinHook failed at %p", g_aim_target);
        return false;
    }

    g_installed = true;
    log::write("aim_hook: installed AimAssist::update hook at %p", g_aim_target);
    return true;
}

void remove_aim_hook() {
    if (!g_installed) {
        return;
    }
    if (g_aim_target) {
        MH_DisableHook(g_aim_target);
        MH_RemoveHook(g_aim_target);
    }
    g_installed = false;
}

void set_head_aim_active(bool active) {
    const bool prev = g_active.exchange(active, std::memory_order_relaxed);
    if (active && !prev) {
        g_recenter_pending.store(true, std::memory_order_relaxed);
        std::lock_guard<std::mutex> lock(g_state_mutex);
        g_has_prev = false;
    } else if (!active) {
        std::lock_guard<std::mutex> lock(g_state_mutex);
        g_has_prev = false;
        g_live_valid = false;
        g_last_aimer = 0;
    }
}

void request_aim_recenter() {
    g_recenter_pending.store(true, std::memory_order_relaxed);
}

void add_snap_turn_yaw(float openxr_yaw_delta_rad) {
    if (!std::isfinite(openxr_yaw_delta_rad)) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_state_mutex);
    g_pending_snap_yaw = std::clamp(g_pending_snap_yaw + openxr_yaw_delta_rad, -3.14159265f, 3.14159265f);
}

void set_head_aim_signs(float yaw_sign, float pitch_sign) {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    g_yaw_sign = (yaw_sign < 0.0f) ? -1.0f : 1.0f;
    g_pitch_sign = (pitch_sign < 0.0f) ? -1.0f : 1.0f;
}

HeadAimState get_head_aim_state() {
    HeadAimState st{};
    st.active = g_active.load(std::memory_order_relaxed);
    st.hits = g_hits.load(std::memory_order_relaxed);
    const uint64_t now = GetTickCount64();

    std::lock_guard<std::mutex> lock(g_state_mutex);
    st.live = st.active && g_live_valid && (now - g_last_tick_ms) <= 150;
    st.is_hand = g_last_is_hand;
    st.hand_tracked = g_last_hand_tracked;
    st.applied_yaw = g_applied_yaw;
    st.applied_pitch = g_applied_pitch;
    st.last_game_yaw = g_last_game_yaw;
    st.last_game_pitch = g_last_game_pitch;
    st.yaw_sign = g_yaw_sign;
    st.pitch_sign = g_pitch_sign;
    st.respawn_count = g_respawn_count;
    return st;
}

std::string format_aim_status() {
    const HeadAimState st = get_head_aim_state();
    constexpr float kRadToDeg = 57.2957795f;
    char buf[280]{};
    std::snprintf(buf, sizeof(buf),
                  "head_aim=%d live=%d src=%s tracked=%d hits=%llu respawns=%llu aim=(%.1f,%.1f)deg game=(%.1f,%.1f)deg signs=(%.0f,%.0f)",
                  st.active ? 1 : 0, st.live ? 1 : 0,
                  st.is_hand ? "hand" : "head",
                  st.hand_tracked ? 1 : 0,
                  static_cast<unsigned long long>(st.hits),
                  static_cast<unsigned long long>(st.respawn_count),
                  st.applied_yaw * kRadToDeg, st.applied_pitch * kRadToDeg,
                  st.last_game_yaw * kRadToDeg, st.last_game_pitch * kRadToDeg,
                  st.yaw_sign, st.pitch_sign);
    return buf;
}

}  // namespace swbfvr::hooks
