#include "hooks/aim_hook.hpp"

#include "common/crash.hpp"
#include "hooks/muzzle.hpp"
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
std::atomic<bool> g_horizon_lock{true};
float g_last_dt = 0.0f;         // Under g_state_mutex
float g_last_game_turn = 0.0f;
std::atomic<float> g_max_turn{180.0f};
std::atomic<float> g_turn_peak{0.0f};       // Fastest turn the game asked for since the last log line, deg/s
std::atomic<uint32_t> g_turn_capped{0};

constexpr float kMaxPitchRad = 1.466f;  // ~84 deg (AimAssist clamps to ~85 deg)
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

constexpr size_t kHistory = 8;
AimRecord g_history[kHistory]{};  // Newest first, under g_state_mutex
size_t g_history_count = 0;
std::atomic<uint64_t> g_match_counts[4]{};
thread_local bool tl_have_match = false;
thread_local AimRecord tl_match{};

bool safe_write_float(uintptr_t addr, float value) {
    return mem::safe_write(addr, &value, sizeof(value));
}

void detour_aim_assist_update(uintptr_t aimer, uintptr_t ctx) {
    crash::Scope crash_scope(crash::Step::AimUpdate);
    float yaw_before = 0.0f;
    const bool have_before = aimer != 0 && mem::safe_read(aimer + engine::offsets::kAimAssistYaw, &yaw_before, sizeof(yaw_before)) &&
                             std::isfinite(yaw_before);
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

    // Runs after the lock below is released.
    struct Notify {
        uintptr_t aimer;
        const AimSourceSample& src;
        ~Notify() { muzzle::on_aim_update(aimer, src.yaw_rad, src.pitch_rad, src.is_hand && src.hand_tracked); }
    } notify{aimer, src};
    std::lock_guard<std::mutex> lock(g_state_mutex);
    float cur_yaw = 0.0f;
    float cur_pitch = 0.0f;
    if (!mem::safe_read(aimer + engine::offsets::kAimAssistYaw, &cur_yaw, sizeof(cur_yaw)) ||
        !mem::safe_read(aimer + engine::offsets::kAimAssistPitch, &cur_pitch, sizeof(cur_pitch)) ||
        !std::isfinite(cur_yaw) || !std::isfinite(cur_pitch)) {
        return;
    }

    // The update's own time step and stick, as the game passed them in.
    float input[5]{};
    bool capped = false;
    if (have_before && mem::safe_read(ctx, input, sizeof(input)) && input[0] > 0.0005f && input[0] < 0.2f) {
        const float turned = math::wrap_angle_pi(cur_yaw - yaw_before);
        g_last_dt = input[0];
        g_last_game_turn = turned;
        const float allowed = cap_turn(turned, input[0], g_max_turn.load(std::memory_order_relaxed));
        g_turn_peak.store(std::max(g_turn_peak.load(std::memory_order_relaxed), std::fabs(turned) / input[0] * 57.29578f),
                          std::memory_order_relaxed);
        if (allowed != turned) {
            cur_yaw = math::wrap_angle_2pi(yaw_before + allowed);
            capped = true;
            g_turn_capped.fetch_add(1, std::memory_order_relaxed);
        }
        // The game's speed-up timer only runs down as fast as it ran up. Clear it when the stick is let go.
        if (engine::is_dec2026_build() && std::fabs(input[3]) < 0.02f && std::fabs(input[4]) < 0.02f) {
            safe_write_float(aimer + engine::offsets::kAimAssistTurnTimer, 0.0f);
        }
    }

    const bool recenter = g_recenter_pending.exchange(false, std::memory_order_relaxed);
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
        g_history_count = 0;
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
        const bool locked = g_horizon_lock.load(std::memory_order_relaxed);
        if (valid_hmd || locked || capped || std::fabs(snap_yaw) > 1e-5f) {
            const float eff_dyaw = (valid_hmd ? dyaw : 0.0f) + snap_yaw;
            cur_yaw = math::wrap_angle_2pi(cur_yaw + g_yaw_sign * eff_dyaw);
            cur_pitch = next_aim_pitch(cur_pitch, src.pitch_rad, dpitch, valid_hmd, g_pitch_sign, locked);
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
    for (size_t i = kHistory - 1; i > 0; --i) g_history[i] = g_history[i - 1];
    g_history[0] = {cur_yaw, cur_pitch, src.yaw_rad, src.pitch_rad};
    g_history_count = std::min(g_history_count + 1, kHistory);
}

}  // namespace

AimMatch match_aim_record(const AimRecord* records, size_t count, float cam_yaw, float cam_pitch, AimRecord& out) {
    constexpr float kPi = 3.14159265f;
    constexpr float kMaxError = 0.0052f;    // 0.3 deg: beyond this the camera isn't following the aimer
    constexpr float kMaxSegment = 0.35f;    // Don't blend across snap turns
    constexpr float kClearlyBetter = 2e-5f;  // Prefer the newest when the aim is still
    const float want_yaw = kPi - cam_yaw;
    float best = 1e9f;
    AimMatch kind = AimMatch::None;
    auto consider = [&](const AimRecord& r, AimMatch k) {
        const float dy = math::wrap_angle_pi(want_yaw - r.game_yaw) * std::cos(cam_pitch);
        const float err = std::hypot(dy, cam_pitch - r.game_pitch);
        if (err + kClearlyBetter < best) {
            best = err;
            out = r;
            kind = k;
        }
    };
    for (size_t i = 0; i < count; ++i) consider(records[i], i == 0 ? AimMatch::Newest : AimMatch::Older);
    for (size_t i = 0; i + 1 < count; ++i) {
        const AimRecord& a = records[i];
        const AimRecord& b = records[i + 1];
        const float sy = math::wrap_angle_pi(b.game_yaw - a.game_yaw);
        const float sp = b.game_pitch - a.game_pitch;
        const float len2 = sy * sy + sp * sp;
        if (len2 < 1e-10f || len2 > kMaxSegment * kMaxSegment) continue;
        const float t = (math::wrap_angle_pi(want_yaw - a.game_yaw) * sy + (cam_pitch - a.game_pitch) * sp) / len2;
        if (t <= 0.0f || t >= 1.0f) continue;
        consider({a.game_yaw + t * sy, a.game_pitch + t * sp,
                  a.applied_yaw + t * math::wrap_angle_pi(b.applied_yaw - a.applied_yaw),
                  a.applied_pitch + t * (b.applied_pitch - a.applied_pitch)}, AimMatch::Between);
    }
    return best <= kMaxError ? kind : AimMatch::None;
}

AimTrail latest_aim_trail() {
    AimTrail t{};
    std::lock_guard<std::mutex> lock(g_state_mutex);
    if (!g_live_valid) return t;
    t.count = static_cast<int>(std::min<size_t>(g_history_count, 3));
    for (int i = 0; i < t.count; ++i) t.records[i] = g_history[i];
    t.dt_s = g_last_dt;
    t.game_turn = g_last_game_turn;
    t.updates = static_cast<uint32_t>(g_hits.load(std::memory_order_relaxed));
    return t;
}

CameraAimScope::CameraAimScope(const float tf[16]) {
    const float yaw = std::atan2(tf[8], tf[10]);
    const float pitch = std::atan2(-tf[9], std::hypot(tf[8], tf[10]));
    const uint64_t now = GetTickCount64();
    std::lock_guard<std::mutex> lock(g_state_mutex);
    if (!g_live_valid || g_history_count == 0 || (now - g_last_tick_ms) > 150) return;
    const AimMatch k = match_aim_record(g_history, g_history_count, yaw, pitch, tl_match);
    g_match_counts[static_cast<int>(k)].fetch_add(1, std::memory_order_relaxed);
    tl_have_match = (k != AimMatch::None);
}

CameraAimScope::~CameraAimScope() { tl_have_match = false; }

std::string format_aim_sync() {
    char b[96]{};
    std::snprintf(b, sizeof(b), "aim_sync=new:%llu/old:%llu/mid:%llu/none:%llu",
                  static_cast<unsigned long long>(g_match_counts[1].load()), static_cast<unsigned long long>(g_match_counts[2].load()),
                  static_cast<unsigned long long>(g_match_counts[3].load()), static_cast<unsigned long long>(g_match_counts[0].load()));
    return b;
}

void set_max_turn_speed(float deg_per_s) { g_max_turn.store(deg_per_s, std::memory_order_relaxed); }

float cap_turn(float yaw_delta, float dt_s, float max_deg_per_s) {
    const float limit = max_deg_per_s * 0.0174532925f * dt_s;
    return std::clamp(yaw_delta, -limit, limit);
}

std::string format_turning() {
    char b[64]{};
    std::snprintf(b, sizeof(b), "turn_peak=%.0f capped=%u", g_turn_peak.exchange(0.0f), g_turn_capped.exchange(0));
    return b;
}

void set_horizon_lock(bool enabled) { g_horizon_lock.store(enabled, std::memory_order_relaxed); }

float next_aim_pitch(float current, float source, float source_delta, bool delta_valid, float sign, bool locked) {
    const float next = locked ? sign * source : current + (delta_valid ? sign * source_delta : 0.0f);
    return std::clamp(next, -kMaxPitchRad, kMaxPitchRad);
}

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
    if (!engine::is_supported_build()) {
        log::write("aim_hook: skipped (unsupported build ts=0x%08X)", mod.timestamp);
        return false;
    }

    constexpr uint8_t kExpectedPrologue[17] = {
        0x48, 0x89, 0xE0, 0x48, 0x89, 0x58, 0x18, 0x48,
        0x89, 0x70, 0x20, 0x55, 0x57, 0x41, 0x56, 0x48, 0x8D
    };
    if (!engine::code_matches(engine::offsets::kAimAssistUpdateFn, kExpectedPrologue, sizeof(kExpectedPrologue),
                              "48 8B C4 48 89 58 18 48 89 70 20 55 57 41 56 48 8D 68 A1 48 81 EC A0 00 00 00")) {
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
    if (tl_have_match) {
        st.applied_yaw = tl_match.applied_yaw;
        st.applied_pitch = tl_match.applied_pitch;
    }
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
