#include "core/core.hpp"

#include "common/config.hpp"
#include "common/crash.hpp"
#include "common/log.hpp"
#include "common/math.hpp"
#include "common/mem.hpp"
#include "common/version.hpp"
#include "control/pipe_server.hpp"
#include "engine/firing_data.hpp"
#include "engine/frostbite.hpp"
#include "hooks/aim_hook.hpp"
#include "hooks/camera_hook.hpp"
#include "hooks/muzzle.hpp"
#include "hooks/present_hook.hpp"
#include "hooks/sky_hook.hpp"
#include "hooks/stereo_sbs_hook.hpp"
#include "hooks/xinput_hook.hpp"
#include "safety/offline_guard.hpp"
#include "xr/vr_menu.hpp"
#include "xr/xr_session.hpp"

#include <MinHook.h>
#include <windows.h>
#include <xinput.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>

namespace swbfvr::core {

namespace {

std::filesystem::path get_exe_dir() {
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return std::filesystem::path(buf).parent_path();
}

std::mutex g_cfg_mutex;
config::Config g_cfg{};
std::filesystem::path g_ini_path;
xr::XrTheaterSession g_xr;

std::atomic<int> g_render_mode{static_cast<int>(xr::RenderMode::Theater)};
std::atomic<bool> g_pending_enter_vr{false};
std::atomic<bool> g_pending_leave_vr{false};
std::atomic<bool> g_pending_mode_refresh{false};
std::atomic<int> g_pending_menu_cmd{0};  // 0=none, 1=open, 2=close, 3=toggle

float g_saved_res_scale = 1.0f;
bool g_have_saved_res_scale = false;
bool g_hid_ui_for_sbs = false;

bool g_prev_f5 = false;
bool g_prev_f6 = false;
bool g_prev_f7 = false;
bool g_prev_f8 = false;
bool g_prev_f9 = false;
bool g_prev_f10 = false;
bool g_prev_f11 = false;

bool g_prev_aim_live = false;
bool g_prev_two_handed = false;
bool g_prev_raw_dpad_down = false;
bool g_suppress_b_after_menu_close = false;
uint64_t g_prev_respawn_count = 0;
uint64_t g_last_perf_log_ms = 0;
float g_smoothed_vignette = 0.0f;
uint64_t g_last_vignette_ms = 0;
uint64_t g_snap_vignette_until_ms = 0;
std::atomic<bool> g_logged_cam_state{false};
xr::ControllerShortcutProcessor g_shortcuts;
xr::StickDpadProcessor g_stick_dpad;
config::WeaponOffsetSwitcher g_weapon_offsets;  // Guarded by g_cfg_mutex
xr::SnapTurnProcessor g_snap_turn;
xr::PhysicalGestureDetector g_gestures;
xr::VrMenu g_vr_menu;

hooks::AimMode parse_aim_mode(const std::string& s) {
    if (s == "hand") return hooks::AimMode::Hand;
    if (s == "off") return hooks::AimMode::Off;
    return hooks::AimMode::Head;
}

const char* mode_name(xr::RenderMode m) {
    switch (m) {
        case xr::RenderMode::Theater: return "theater";
        case xr::RenderMode::StereoSBS: return "stereo_sbs";
        case xr::RenderMode::Mono6DOF: return "mono";
        case xr::RenderMode::StereoAER: return "stereo_aer";
    }
    return "theater";
}

engine::VrQualityConfig build_vr_quality_config(xr::RenderMode mode, const config::Config& cfg) {
    engine::VrQualityConfig q{};
    q.resample_mode = engine::parse_resample_mode(cfg.vr_resample_mode);
    q.taa_sharpness = cfg.vr_taa_sharpness;
    q.lod_scale = cfg.vr_lod_scale;
    q.mip_bias = cfg.vr_mip_bias;
    q.force_anisotropy = cfg.vr_anisotropy;
    if (mode == xr::RenderMode::StereoSBS) {
        q.aa_mode = engine::parse_aa_mode(cfg.sbs_aa_mode);
        q.enable_hbao = cfg.vr_hbao;
        q.allow_temporal_ao = false;
        // When rendering exact 1:1 native eye resolution (sbs_res_scale == 1.0), use fast
        // 1-pass Linear instead of 2-pass LanczosSeparable to save 4 fullscreen passes/frame.
        if (cfg.sbs_native_rt && std::fabs(cfg.sbs_res_scale - 1.0f) < 1e-3f) {
            q.resample_mode = engine::offsets::kResampleLinear;
        }
    } else if (mode == xr::RenderMode::Mono6DOF) {
        q.aa_mode = cfg.mono_taa ? engine::offsets::kAaModeTemporalAA
                                 : engine::parse_aa_mode(cfg.sbs_aa_mode);
        q.enable_hbao = cfg.vr_hbao;
        q.allow_temporal_ao = cfg.mono_taa;
        if (cfg.sbs_native_rt) {
            q.resample_mode = engine::offsets::kResampleLinear;
        }
    } else {
        // Legacy StereoAER alternates eyes on a single viewIdx: keep temporal filters off.
        q.aa_mode = engine::offsets::kAaModeFxaaHigh;
        q.enable_hbao = false;
        q.allow_temporal_ao = false;
    }
    return q;
}

void log_aim_diag(const char* tag, xr::RenderMode mode, const xr::XrStatusSnapshot& xr_st) {
    if (mode == xr::RenderMode::Theater) {
        return;
    }
    const hooks::HeadAimState aim_st = hooks::get_head_aim_state();
    constexpr float kRadToDeg = 57.2957795f;
    float base_tf[16]{};
    float base_yaw_deg = 0.0f;
    float base_pitch_deg = 0.0f;
    const bool have_base = hooks::get_base_game_transform(base_tf);
    if (have_base) {
        const float len_xz = std::hypot(base_tf[8], base_tf[10]);
        base_yaw_deg = std::atan2(base_tf[8], base_tf[10]) * kRadToDeg;
        base_pitch_deg = std::atan2(-base_tf[9], len_xz) * kRadToDeg;
    }
    const math::Vec3 rel{
        xr_st.head_pos.x - xr_st.anchor_pos.x,
        xr_st.head_pos.y - xr_st.anchor_pos.y,
        xr_st.head_pos.z - xr_st.anchor_pos.z,
    };
    log::write("diag[%s]: mode=%s src=%s live=%d head=(%.2f,%.2f,%.2f)deg views_y=(%.2f,%.2f)deg hand=(%.2f,%.2f)deg aim=(%.2f,%.2f)deg game=(%.2f,%.2f)deg base=(%.2f,%.2f)deg rel_xr=(%.2f,%.2f,%.2f)m retL=(%.4f,%.4f) retR=(%.4f,%.4f)",
               tag, mode_name(mode), aim_st.is_hand ? "hand" : "head", aim_st.live ? 1 : 0,
               xr_st.head_euler_deg[0], xr_st.head_euler_deg[1], xr_st.head_euler_deg[2],
               xr_st.view_yaw_deg[0], xr_st.view_yaw_deg[1],
               xr_st.right_hand_euler_deg[0], xr_st.right_hand_euler_deg[1],
               aim_st.applied_yaw * kRadToDeg, aim_st.applied_pitch * kRadToDeg,
               aim_st.last_game_yaw * kRadToDeg, aim_st.last_game_pitch * kRadToDeg,
               base_yaw_deg, base_pitch_deg,
               rel.x, rel.y, rel.z,
               xr_st.last_ret_u[0], xr_st.last_ret_v[0],
               xr_st.last_ret_u[1], xr_st.last_ret_v[1]);
}

void switch_mode(xr::RenderMode next_mode) {
    if (next_mode != xr::RenderMode::Theater && !engine::is_supported_build()) {
        log::write("core: %s refused, engine hooks are off for this game build", mode_name(next_mode));
        return;
    }
    const xr::RenderMode prev = static_cast<xr::RenderMode>(g_render_mode.load(std::memory_order_relaxed));
    if (prev != xr::RenderMode::Theater && prev != next_mode) {
        const auto xr_st = g_xr.status();
        const auto spikes = g_xr.consume_perf_window_stats();
        const int active_delay = (prev == xr::RenderMode::StereoAER) ? xr_st.stereo_delay : xr_st.vr_delay;
        const std::string sbs_extra =
            (prev == xr::RenderMode::StereoSBS || prev == xr::RenderMode::Mono6DOF)
                ? (" | " + hooks::format_aim_sync() + " | " + hooks::format_turning() + " | " + hooks::format_sbs_status() + " | " + hooks::format_sky_status())
                : std::string();
        log::write("core: leave %s -> fps=%.1f frame=%.2fms (game=%.2f wait=%.2f blit=%.2f end=%.2f dxgi=%.2f) max=%.1fms(g=%.1f) spikes(>16=%u,>25=%u) period=%.2fms q=%u(drop=%llu miss=%llu) delay=%d eye=%ux%u%s",
                   mode_name(prev), xr_st.avg_fps, xr_st.avg_frame_ms,
                   xr_st.avg_game_ms, xr_st.avg_wait_ms, xr_st.avg_blit_ms, xr_st.avg_end_ms,
                   hooks::get_avg_dxgi_present_ms(),
                   spikes.max_frame_ms, spikes.max_game_ms,
                   spikes.spikes_16ms, spikes.spikes_25ms,
                   xr_st.predicted_period_ms, xr_st.pending_queue_depth,
                   static_cast<unsigned long long>(xr_st.queue_drops),
                   static_cast<unsigned long long>(xr_st.queue_misses),
                   active_delay,
                   xr_st.eye_width, xr_st.eye_height, sbs_extra.c_str());
        log_aim_diag("leave", prev, xr_st);
    }
    g_render_mode.store(static_cast<int>(next_mode), std::memory_order_relaxed);
    bool aim_enabled_cfg = true;
    {
        std::lock_guard<std::mutex> lock(g_cfg_mutex);
        aim_enabled_cfg = (parse_aim_mode(g_cfg.aim_mode) != hooks::AimMode::Off);
    }
    if (next_mode != xr::RenderMode::Theater) {
        hooks::set_present_force_no_vsync(true);
        hooks::set_camera_override_active(true);
        const hooks::WorldViewMode wvm =
            (next_mode == xr::RenderMode::StereoSBS)
                ? hooks::WorldViewMode::StereoSBS
                : ((next_mode == xr::RenderMode::Mono6DOF)
                       ? hooks::WorldViewMode::NativeMono
                       : hooks::WorldViewMode::Off);
        hooks::set_world_view_mode(wvm);
        hooks::set_sky_projective_fix_active(true);
        if (next_mode != xr::RenderMode::StereoSBS && next_mode != xr::RenderMode::Mono6DOF) {
            hooks::set_native_eye_render_targets({});
            engine::release_native_eye_targets();
        }
        g_xr.recenter();
        hooks::set_head_aim_active(aim_enabled_cfg);
        hooks::request_aim_recenter();
        g_logged_cam_state.store(false, std::memory_order_relaxed);
        g_last_perf_log_ms = GetTickCount64() - 10000ull;  // First perf sample ~5s after entering VR, then every 15s
        if (prev == xr::RenderMode::Theater) {
            g_pending_enter_vr.store(true, std::memory_order_relaxed);
        } else if (prev != next_mode) {
            g_pending_mode_refresh.store(true, std::memory_order_relaxed);
        }
    } else {
        hooks::set_present_force_no_vsync(false);
        hooks::set_native_eye_render_targets({});
        engine::release_native_eye_targets();
        hooks::set_world_view_mode(hooks::WorldViewMode::Off);
        hooks::set_sky_projective_fix_active(false);
        hooks::set_camera_override_active(false);
        hooks::set_head_aim_active(false);
        g_logged_cam_state.store(false, std::memory_order_relaxed);
        if (prev != xr::RenderMode::Theater) {
            g_pending_leave_vr.store(true, std::memory_order_relaxed);
        }
    }
    log::write("core: render mode -> %s", mode_name(next_mode));
}

void trigger_toggle_first_person(const char* src) {
    hooks::pulse_virtual_buttons(XINPUT_GAMEPAD_DPAD_DOWN, 750);
    log::write("core: %s -> pulse DPAD_DOWN (750ms) for 1P/3P toggle", src);
}

void trigger_toggle_hud(const char* src) {
    const auto cur = static_cast<xr::RenderMode>(g_render_mode.load(std::memory_order_relaxed));
    bool native_rt_cfg = true;
    {
        std::lock_guard<std::mutex> lock(g_cfg_mutex);
        native_rt_cfg = g_cfg.sbs_native_rt;
    }
    const bool use_vr_hud_toggle =
        native_rt_cfg && (cur == xr::RenderMode::StereoSBS || cur == xr::RenderMode::Mono6DOF);
    if (use_vr_hud_toggle) {
        bool next_hud = true;
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.vr_hud = !g_cfg.vr_hud;
            next_hud = g_cfg.vr_hud;
        }
        if (next_hud) {
            bool cur_ui = true;
            if (engine::get_ui_draw(cur_ui) && !cur_ui) {
                engine::set_ui_draw(true);
            }
        }
        g_xr.set_vr_hud(next_hud);
        log::write("core: %s -> vr_hud=%d", src, next_hud ? 1 : 0);
    } else {
        g_hid_ui_for_sbs = false;
        bool cur_ui = true;
        engine::get_ui_draw(cur_ui);
        log::write("core: %s -> %s", src, engine::set_ui_draw(!cur_ui).c_str());
    }
}

void trigger_cycle_vr_mode(const char* src) {
    const auto cur = static_cast<xr::RenderMode>(g_render_mode.load(std::memory_order_relaxed));
    if (cur == xr::RenderMode::Theater) {
        switch_mode(xr::RenderMode::StereoSBS);
    } else if (cur == xr::RenderMode::StereoSBS) {
        switch_mode(xr::RenderMode::Mono6DOF);
    } else {
        switch_mode(xr::RenderMode::Theater);
    }
    log::write("core: %s -> cycle VR mode (Theater/StereoSBS/Mono6DOF)", src);
}

void trigger_recenter(const char* src) {
    const auto cur = static_cast<xr::RenderMode>(g_render_mode.load(std::memory_order_relaxed));
    log_aim_diag(src, cur, g_xr.status());
    g_xr.recenter();
    hooks::request_aim_recenter();
}

void trigger_toggle_aim_mode(const char* src) {
    std::string prev_am;
    std::string next_am;
    {
        std::lock_guard<std::mutex> lock(g_cfg_mutex);
        prev_am = g_cfg.aim_mode;
        const auto pm = parse_aim_mode(prev_am);
        const hooks::AimMode nm = (pm == hooks::AimMode::Head)
            ? hooks::AimMode::Hand
            : hooks::AimMode::Head;
        next_am = hooks::aim_mode_name(nm);
        g_cfg.aim_mode = next_am;
        g_cfg.head_aim = true;
    }
    const auto cur = static_cast<xr::RenderMode>(g_render_mode.load(std::memory_order_relaxed));
    log_aim_diag(src, cur, g_xr.status());
    hooks::set_head_aim_active(cur != xr::RenderMode::Theater);
    if (prev_am == "off") {
        g_xr.recenter();
        hooks::request_aim_recenter();
    }
    log::write("core: %s -> aim_mode=%s", src, next_am.c_str());
}

int parse_reticle_style_int(const std::string& s) {
    return (s == "dot") ? 1 : 0;
}

const char* menu_mode_label(xr::RenderMode m) {
    switch (m) {
        case xr::RenderMode::Theater:   return "Theater";
        case xr::RenderMode::StereoSBS: return "StereoSBS";
        case xr::RenderMode::Mono6DOF:  return "Mono6DOF";
        case xr::RenderMode::StereoAER: return "StereoAER";
    }
    return "Theater";
}

bool g_menu_changed = false;   // Settings changed in the menu since the last save
bool g_menu_was_open = false;

// Saves what was changed once the menu closes, whichever way it was closed.
void save_after_menu_close() {
    const bool open = g_vr_menu.is_open();
    const bool closed = g_menu_was_open && !open;
    g_menu_was_open = open;
    if (!closed || !g_menu_changed || g_ini_path.empty()) return;
    g_menu_changed = false;
    config::Config snap{};
    {
        std::lock_guard<std::mutex> lock(g_cfg_mutex);
        snap = g_weapon_offsets.for_saving(g_cfg);
    }
    // Off the render thread, so a slow disk can't cause a hitch.
    std::thread([snap, path = g_ini_path] {
        static std::mutex busy;
        std::lock_guard<std::mutex> lock(busy);
        log::write("menu: closed, settings saved -> %s", config::save(path, snap) ? "OK" : "FAILED");
    }).detach();
}

void apply_vr_menu_action(const xr::VrMenuAction& act, uint64_t now_ms) {
    if (!act.adjust) {
        return;
    }
    // Between guns, an adjustment could land on the wrong one.
    if (act.item >= xr::VrMenuItemId::WeaponOwn && act.item <= xr::VrMenuItemId::MuzzleRight &&
        act.item != xr::VrMenuItemId::FireFromGun && hooks::muzzle::weapon_pending()) {
        g_vr_menu.set_toast("ONE MOMENT: CHECKING YOUR GUN", now_ms, 1500u);
        return;
    }
    if (act.item != xr::VrMenuItemId::RenderMode && act.item != xr::VrMenuItemId::Recenter) {
        g_menu_changed = (act.item != xr::VrMenuItemId::SaveConfig);
    }
    const int dir = (act.delta < 0) ? -1 : 1;
    switch (act.item) {
        case xr::VrMenuItemId::RenderMode: {
            const auto cur = static_cast<xr::RenderMode>(g_render_mode.load(std::memory_order_relaxed));
            const xr::RenderMode order[3] = {
                xr::RenderMode::Theater, xr::RenderMode::StereoSBS, xr::RenderMode::Mono6DOF
            };
            int idx = 1;
            if (cur == xr::RenderMode::Theater) idx = 0;
            else if (cur == xr::RenderMode::Mono6DOF) idx = 2;
            const int next = (idx + dir + 3) % 3;
            switch_mode(order[next]);
            break;
        }
        case xr::VrMenuItemId::AimMode: {
            const char* order[3] = {"head", "hand", "off"};
            std::string prev_am;
            std::string next_am;
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                prev_am = g_cfg.aim_mode;
                int idx = (prev_am == "hand") ? 1 : ((prev_am == "off") ? 2 : 0);
                next_am = order[(idx + dir + 3) % 3];
                g_cfg.aim_mode = next_am;
                g_cfg.head_aim = (next_am != "off");
            }
            const auto cur = static_cast<xr::RenderMode>(g_render_mode.load(std::memory_order_relaxed));
            hooks::set_head_aim_active(next_am != "off" && cur != xr::RenderMode::Theater);
            if (prev_am == "off" || next_am == "off") {
                g_xr.recenter();
                hooks::request_aim_recenter();
            }
            log::write("menu: aim_mode -> %s", next_am.c_str());
            break;
        }
        case xr::VrMenuItemId::LocomotionMode: {
            std::string next_lm;
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                g_cfg.locomotion_mode = (g_cfg.locomotion_mode == "hand") ? "head" : "hand";
                next_lm = g_cfg.locomotion_mode;
            }
            log::write("menu: locomotion_mode -> %s", next_lm.c_str());
            break;
        }
        case xr::VrMenuItemId::AaMode: {
            const char* order[4] = {"smaa", "taa", "fxaa", "none"};
            std::string next_aa;
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                int idx = 0;
                for (int i = 0; i < 4; ++i) {
                    if (g_cfg.sbs_aa_mode == order[i]) { idx = i; break; }
                }
                next_aa = order[(idx + dir + 4) % 4];
                g_cfg.sbs_aa_mode = next_aa;
            }
            g_pending_mode_refresh.store(true, std::memory_order_relaxed);
            log::write("menu: sbs_aa_mode -> %s", next_aa.c_str());
            break;
        }
        case xr::VrMenuItemId::StereoHbao: {
            bool en = true;
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                g_cfg.vr_hbao = !g_cfg.vr_hbao;
                en = g_cfg.vr_hbao;
            }
            g_pending_mode_refresh.store(true, std::memory_order_relaxed);
            log::write("menu: vr_hbao -> %d", en ? 1 : 0);
            break;
        }
        case xr::VrMenuItemId::VrScale: {
            float sc = 0.90f;
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                const float stepped = std::round((g_cfg.vr_scale + dir * 0.05f) * 20.0f) / 20.0f;
                g_cfg.vr_scale = std::clamp(stepped, 0.50f, 1.00f);
                sc = g_cfg.vr_scale;
            }
            log::write("menu: vr_scale -> %.2f", sc);
            break;
        }
        case xr::VrMenuItemId::TurnMode: {
            std::string tm;
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                g_cfg.turn_mode = (g_cfg.turn_mode == "snap") ? "smooth" : "snap";
                tm = g_cfg.turn_mode;
            }
            g_snap_turn.reset();
            log::write("menu: turn_mode -> %s", tm.c_str());
            break;
        }
        case xr::VrMenuItemId::TurnSpeed: {
            float spd = 180.0f;
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                g_cfg.turn_speed_deg = std::clamp(std::round(g_cfg.turn_speed_deg / 10.0f + dir) * 10.0f, 30.0f, 360.0f);
                spd = g_cfg.turn_speed_deg;
            }
            log::write("menu: turn_speed_deg -> %.0f", spd);
            break;
        }
        case xr::VrMenuItemId::SnapAngle: {
            constexpr float kAngles[5] = {15.0f, 30.0f, 45.0f, 60.0f, 90.0f};
            float next_deg = 30.0f;
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                int idx = 1;
                float best_d = 999.0f;
                for (int i = 0; i < 5; ++i) {
                    const float d = std::fabs(g_cfg.snap_turn_deg - kAngles[i]);
                    if (d < best_d) { best_d = d; idx = i; }
                }
                next_deg = kAngles[(idx + dir + 5) % 5];
                g_cfg.snap_turn_deg = next_deg;
            }
            log::write("menu: snap_turn_deg -> %.0f", next_deg);
            break;
        }
        case xr::VrMenuItemId::HorizonLock: {
            bool en = false;
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                g_cfg.horizon_lock = !g_cfg.horizon_lock;
                en = g_cfg.horizon_lock;
            }
            log::write("menu: horizon_lock -> %d", en ? 1 : 0);
            break;
        }
        case xr::VrMenuItemId::ThumbrestDpad: {
            bool en = false;
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                g_cfg.thumbrest_dpad = !g_cfg.thumbrest_dpad;
                en = g_cfg.thumbrest_dpad;
            }
            log::write("menu: thumbrest_dpad -> %d", en ? 1 : 0);
            break;
        }
        case xr::VrMenuItemId::ComfortVignette: {
            constexpr float kLevels[6] = {0.0f, 0.20f, 0.35f, 0.50f, 0.65f, 0.80f};
            float next_v = 0.0f;
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                int idx = 0;
                float best_d = 999.0f;
                for (int i = 0; i < 6; ++i) {
                    const float d = std::fabs(g_cfg.comfort_vignette - kLevels[i]);
                    if (d < best_d) { best_d = d; idx = i; }
                }
                next_v = kLevels[(idx + dir + 6) % 6];
                g_cfg.comfort_vignette = next_v;
            }
            log::write("menu: comfort_vignette -> %.2f", next_v);
            break;
        }
        case xr::VrMenuItemId::WeaponOwn: {
            bool ok = false;
            bool own = false;
            std::string wname;
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                ok = g_weapon_offsets.set_own(g_cfg, !g_weapon_offsets.has_own(g_cfg));
                own = g_weapon_offsets.has_own(g_cfg);
                wname = g_weapon_offsets.weapon();
            }
            log::write("menu: offsets for %s -> %s", wname.c_str(), own ? "own" : "shared");
            if (!ok) {
                g_vr_menu.set_toast("WEAPON NOT RECOGNISED YET", now_ms, 2200u);
            }
            break;
        }
        case xr::VrMenuItemId::GripRight:
        case xr::VrMenuItemId::GripUp:
        case xr::VrMenuItemId::GripForward:
        case xr::VrMenuItemId::GripAngle:
        case xr::VrMenuItemId::GripReset: {
            config::Config c{};
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                auto step = [dir](float& m) { m = std::clamp(std::round(m * 100.0f + dir) / 100.0f, -0.30f, 0.30f); };
                if (act.item == xr::VrMenuItemId::GripRight) step(g_cfg.grip_right_m);
                else if (act.item == xr::VrMenuItemId::GripUp) step(g_cfg.grip_up_m);
                else if (act.item == xr::VrMenuItemId::GripForward) step(g_cfg.grip_forward_m);
                else if (act.item == xr::VrMenuItemId::GripAngle) {
                    g_cfg.hand_pitch_offset_deg = std::clamp(std::round(g_cfg.hand_pitch_offset_deg) + dir, -45.0f, 45.0f);
                } else {
                    g_cfg.grip_right_m = g_cfg.grip_up_m = g_cfg.grip_forward_m = 0.0f;
                    g_cfg.hand_pitch_offset_deg = 0.0f;
                }
                c = g_cfg;
            }
            if (act.item == xr::VrMenuItemId::GripReset) {
                g_vr_menu.set_toast("GRIP OFFSETS RESET", now_ms);
            }
            log::write("menu: grip -> right=%.2f up=%.2f fwd=%.2f angle=%.0f", c.grip_right_m, c.grip_up_m,
                       c.grip_forward_m, c.hand_pitch_offset_deg);
            break;
        }
        case xr::VrMenuItemId::FireFromGun:
        case xr::VrMenuItemId::MuzzleForward:
        case xr::VrMenuItemId::MuzzleUp:
        case xr::VrMenuItemId::MuzzleRight: {
            config::Config c{};
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                if (act.item == xr::VrMenuItemId::FireFromGun) {
                    g_cfg.fire_from_gun = !g_cfg.fire_from_gun;
                } else if (act.item == xr::VrMenuItemId::MuzzleForward) {
                    g_cfg.muzzle_forward_m = std::clamp(std::round(g_cfg.muzzle_forward_m * 100.0f + 5.0f * dir) / 100.0f, 0.0f, 1.5f);
                } else if (act.item == xr::VrMenuItemId::MuzzleRight) {
                    g_cfg.muzzle_right_m = std::clamp(std::round(g_cfg.muzzle_right_m * 100.0f + dir) / 100.0f, -0.30f, 0.30f);
                } else {
                    g_cfg.muzzle_up_m = std::clamp(std::round(g_cfg.muzzle_up_m * 100.0f + dir) / 100.0f, -0.30f, 0.30f);
                }
                c = g_cfg;
            }
            log::write("menu: fire_from_gun=%d muzzle fwd=%.2f up=%.2f right=%.2f",
                       c.fire_from_gun ? 1 : 0, c.muzzle_forward_m, c.muzzle_up_m, c.muzzle_right_m);
            break;
        }
        case xr::VrMenuItemId::ArmSync: {
            int sync_mode = 1;
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                g_cfg.arm_sync = (g_cfg.arm_sync + dir + 4) % 4;
                sync_mode = g_cfg.arm_sync;
            }
            log::write("menu: arm_sync -> %d", sync_mode);
            break;
        }
        case xr::VrMenuItemId::WeaponSmoothing: {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.weapon_smoothing = (g_cfg.weapon_smoothing + dir + 4) % 4;
            break;
        }
        case xr::VrMenuItemId::TwoHandedGrip: {
            bool en = true;
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                g_cfg.two_handed_grip = !g_cfg.two_handed_grip;
                en = g_cfg.two_handed_grip;
            }
            g_xr.set_two_handed_grip(en);
            break;
        }
        case xr::VrMenuItemId::LeftHanded: {
            bool lh = false;
            bool sw = false;
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                int state = !g_cfg.left_handed ? 0 : (g_cfg.left_handed_swap_sticks ? 2 : 1);
                state = (state + dir + 3) % 3;
                g_cfg.left_handed = (state != 0);
                g_cfg.left_handed_swap_sticks = (state == 2);
                lh = g_cfg.left_handed;
                sw = g_cfg.left_handed_swap_sticks;
            }
            g_xr.set_left_handed(lh);
            log::write("menu: left_handed -> %d (swap_sticks=%d)", lh ? 1 : 0, sw ? 1 : 0);
            break;
        }
        case xr::VrMenuItemId::HeightOffset: {
            float h = 0.0f;
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                const float stepped = std::round((g_cfg.height_offset_m + dir * 0.05f) * 20.0f) / 20.0f;
                g_cfg.height_offset_m = std::clamp(stepped, -0.60f, 0.60f);
                h = g_cfg.height_offset_m;
            }
            g_xr.set_height_offset_m(h);
            break;
        }
        case xr::VrMenuItemId::VrHud:
            trigger_toggle_hud("menu:VrHud");
            break;
        case xr::VrMenuItemId::VrHudScale: {
            float sc = 1.0f;
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                const float stepped = std::round((g_cfg.vr_hud_scale + dir * 0.10f) * 10.0f) / 10.0f;
                g_cfg.vr_hud_scale = std::clamp(stepped, 0.50f, 2.00f);
                sc = g_cfg.vr_hud_scale;
            }
            g_xr.set_vr_hud_scale(sc);
            log::write("menu: vr_hud_scale -> %.2f", sc);
            break;
        }
        case xr::VrMenuItemId::VrHudOpacity: {
            float op = 1.0f;
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                const float stepped = std::round((g_cfg.vr_hud_opacity + dir * 0.10f) * 10.0f) / 10.0f;
                g_cfg.vr_hud_opacity = std::clamp(stepped, 0.20f, 1.00f);
                op = g_cfg.vr_hud_opacity;
            }
            g_xr.set_vr_hud_opacity(op);
            log::write("menu: vr_hud_opacity -> %.2f", op);
            break;
        }
        case xr::VrMenuItemId::ReticleStyle: {
            bool ret_en = true;
            int style_i = 0;
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                int state = !g_cfg.vr_reticle ? 2 : ((g_cfg.reticle_style == "dot") ? 1 : 0);
                state = (state + dir + 3) % 3;
                g_cfg.vr_reticle = (state != 2);
                if (state == 0) g_cfg.reticle_style = "crosshair";
                else if (state == 1) g_cfg.reticle_style = "dot";
                ret_en = g_cfg.vr_reticle;
                style_i = parse_reticle_style_int(g_cfg.reticle_style);
            }
            g_xr.set_vr_reticle(ret_en);
            g_xr.set_reticle_style(style_i);
            break;
        }
        case xr::VrMenuItemId::MeleeGesture: {
            bool en = true;
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                g_cfg.vr_melee_gesture = !g_cfg.vr_melee_gesture;
                en = g_cfg.vr_melee_gesture;
            }
            log::write("menu: vr_melee_gesture -> %d", en ? 1 : 0);
            break;
        }
        case xr::VrMenuItemId::CoolingGesture: {
            bool en = false;
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                g_cfg.vr_cooling_gesture = !g_cfg.vr_cooling_gesture;
                en = g_cfg.vr_cooling_gesture;
            }
            log::write("menu: vr_cooling_gesture -> %d", en ? 1 : 0);
            break;
        }
        case xr::VrMenuItemId::HapticScale: {
            float hs = 1.0f;
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                const float stepped = std::round((g_cfg.haptic_scale + dir * 0.10f) * 10.0f) / 10.0f;
                g_cfg.haptic_scale = std::clamp(stepped, 0.0f, 1.0f);
                hs = g_cfg.haptic_scale;
            }
            log::write("menu: haptic_scale -> %.2f", hs);
            break;
        }
        case xr::VrMenuItemId::Recenter:
            trigger_recenter("menu:Recenter");
            g_vr_menu.set_toast("VIEW & AIM RECENTERED!", now_ms, 1800u);
            break;
        case xr::VrMenuItemId::SaveConfig: {
            config::Config snap{};
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                snap = g_weapon_offsets.for_saving(g_cfg);
            }
            const bool ok = !g_ini_path.empty() && config::save(g_ini_path, snap);
            log::write("menu: save_config -> %s (%ls)", ok ? "OK" : "FAILED", g_ini_path.c_str());
            g_vr_menu.set_toast(ok ? "SAVED TO swbfvr.ini!" : "ERROR SAVING swbfvr.ini!", now_ms, 2600u);
            break;
        }
        case xr::VrMenuItemId::Count:
            break;
    }
}

bool provide_camera_pose(bool advance_frame,
                         int& out_eye_idx,
                         xr::EyeRenderTargetPose& out_pose,
                         float& out_world_scale,
                         xr::HeadAimTracking& out_aim) {
    if (!g_xr.acquire_eye_camera(advance_frame, out_eye_idx, out_pose, &out_aim)) {
        return false;
    }
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    out_world_scale = g_cfg.world_scale;
    return true;
}

bool provide_stereo_pair(const xr::HeadAimTracking* matched_aim,
                         xr::EyeRenderTargetPose& out_left,
                         xr::EyeRenderTargetPose& out_right,
                         float& out_world_scale,
                         float& out_sbs_res_scale) {
    if (!g_xr.acquire_stereo_pair(out_left, out_right, matched_aim)) {
        return false;
    }
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    out_world_scale = g_cfg.world_scale;
    out_sbs_res_scale = g_cfg.sbs_res_scale;
    return true;
}

std::string handle_pipe_command(const std::string& raw_cmd) {
    std::istringstream iss(raw_cmd);
    std::string verb;
    iss >> verb;

    if (verb == "ping") {
        return "pong";
    }
    if (verb == "help") {
        return "Commands: ping | status | vr_menu [on|off|toggle] | save_config | vr_mode theater|sbs|stereo|mono | vr_quality balanced|ssaa|native4k|max | turn_mode smooth|snap | snap_turn_deg <15..90> | comfort_vignette <0..0.85> | left_handed on|off|sticks | two_handed_grip on|off | height_offset <-0.6..0.6> | reticle_style crosshair|dot | vr_melee_gesture on|off | vr_cooling_gesture on|off | sbs_status | sky_status | sbs_res_scale <0.5..2.0> | sbs_aa_mode smaa|taa|fxaa|none | vr_hbao on|off | vr_resample_mode lanczos|bicubic_sharp|bicubic|linear | vr_taa_sharpness <0..2> | vr_lod_scale <0.5..4.0> | vr_mip_bias <-1.5..1.0> | vr_anisotropy <-1|0..16> | sbs_native_rt on|off | sbs_fov asym|sym | vr_hud on|off | vr_hud_scale <0.4..2.0> | vr_hud_opacity <0.2..1.0> | vr_hud_depth <0.8..10.0> | vr_hud_mask on|off | vr_weapon_6dof on|off | vr_weapon_y_offset <-0.40..0.20> | haptic_scale <0..1> | haptic_test | controller_shortcuts on|off | vr_reticle on|off | reticle_scale <0.25..2.0> | reticle_depth <1..100> | auto_first_person on|off | toggle_1p | aim_mode head|hand|off|status | hand_pitch <-45..45> | head_aim on|off|status|sign <ys> <ps> | vr_sharpen <0..1> | vr_res_scale <0.5..2.0> | mono_taa on|off | vr_delay <0..2> | stereo_phase | stereo_delay <0..2> | stereo_fov sym|asym | vr_scale <0.25..1.0> | world_scale <0.25..4.0> | ipd_scale <0.0..2.0> | fb_status | fb_shadows [...] | fb_vtable | fb_scan_rv | fb_rv_trace | fb_vr_clean on|off | fb_fov <deg> | fb_res_scale <0.5..2.0> | fb_ui on|off | dump [path] | peek <hex> <len> | scan <sec> <aob> | recenter | theater on|off | theater size <w> <d>";
    }
    if (verb == "vr_menu") {
        std::string arg;
        iss >> arg;
        if (arg == "on" || arg == "1") {
            g_pending_menu_cmd.store(1, std::memory_order_relaxed);
            return "OK vr_menu=on";
        }
        if (arg == "off" || arg == "0") {
            g_pending_menu_cmd.store(2, std::memory_order_relaxed);
            return "OK vr_menu=off";
        }
        g_pending_menu_cmd.store(3, std::memory_order_relaxed);
        return "OK vr_menu=toggle";
    }
    if (verb == "save_config") {
        config::Config snap{};
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            snap = g_weapon_offsets.for_saving(g_cfg);
        }
        const bool ok = !g_ini_path.empty() && config::save(g_ini_path, snap);
        log::write("pipe: save_config -> %s", ok ? "OK" : "FAILED");
        return ok ? "OK saved swbfvr.ini" : "ERROR failed to save swbfvr.ini";
    }
    if (verb == "turn_mode") {
        std::string arg;
        iss >> arg;
        if (arg != "smooth" && arg != "snap") {
            return "ERROR usage: turn_mode smooth|snap";
        }
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.turn_mode = arg;
        }
        log::write("pipe: turn_mode -> %s", arg.c_str());
        return "OK turn_mode=" + arg;
    }
    if (verb == "snap_turn_deg") {
        float deg = 30.0f;
        if (!(iss >> deg)) return "ERROR usage: snap_turn_deg <15..90>";
        const float clamped = std::clamp(deg, 15.0f, 90.0f);
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.snap_turn_deg = clamped;
        }
        std::ostringstream o;
        o << "OK snap_turn_deg=" << clamped;
        return o.str();
    }
    if (verb == "comfort_vignette") {
        float v = 0.0f;
        if (!(iss >> v)) return "ERROR usage: comfort_vignette <0.0..0.85>";
        const float clamped = std::clamp(v, 0.0f, 0.85f);
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.comfort_vignette = clamped;
        }
        std::ostringstream o;
        o << "OK comfort_vignette=" << clamped;
        return o.str();
    }
    if (verb == "left_handed") {
        std::string arg;
        iss >> arg;
        if (arg != "on" && arg != "1" && arg != "off" && arg != "0" && arg != "sticks") {
            return "ERROR usage: left_handed on|off|sticks";
        }
        const bool lh = (arg == "on" || arg == "1" || arg == "sticks");
        const bool swap_st = (arg == "sticks");
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.left_handed = lh;
            g_cfg.left_handed_swap_sticks = swap_st;
        }
        g_xr.set_left_handed(lh);
        std::ostringstream o;
        o << "OK left_handed=" << (lh ? 1 : 0) << " swap_sticks=" << (swap_st ? 1 : 0);
        return o.str();
    }
    if (verb == "two_handed_grip") {
        std::string arg;
        iss >> arg;
        if (arg != "on" && arg != "1" && arg != "off" && arg != "0") {
            return "ERROR usage: two_handed_grip on|off";
        }
        const bool en = (arg == "on" || arg == "1");
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.two_handed_grip = en;
        }
        g_xr.set_two_handed_grip(en);
        std::ostringstream o;
        o << "OK two_handed_grip=" << (en ? 1 : 0);
        return o.str();
    }
    if (verb == "height_offset") {
        float h = 0.0f;
        if (!(iss >> h)) return "ERROR usage: height_offset <-0.60..0.60>";
        const float clamped = std::clamp(h, -0.60f, 0.60f);
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.height_offset_m = clamped;
        }
        g_xr.set_height_offset_m(clamped);
        std::ostringstream o;
        o << "OK height_offset=" << clamped;
        return o.str();
    }
    if (verb == "reticle_style") {
        std::string arg;
        iss >> arg;
        if (arg != "crosshair" && arg != "dot") {
            return "ERROR usage: reticle_style crosshair|dot";
        }
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.reticle_style = arg;
        }
        g_xr.set_reticle_style(parse_reticle_style_int(arg));
        return "OK reticle_style=" + arg;
    }
    if (verb == "vr_melee_gesture") {
        std::string arg;
        iss >> arg;
        if (arg != "on" && arg != "1" && arg != "off" && arg != "0") {
            return "ERROR usage: vr_melee_gesture on|off";
        }
        const bool en = (arg == "on" || arg == "1");
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.vr_melee_gesture = en;
        }
        std::ostringstream o;
        o << "OK vr_melee_gesture=" << (en ? 1 : 0);
        return o.str();
    }
    if (verb == "vr_cooling_gesture") {
        std::string arg;
        iss >> arg;
        if (arg != "on" && arg != "1" && arg != "off" && arg != "0") {
            return "ERROR usage: vr_cooling_gesture on|off";
        }
        const bool en = (arg == "on" || arg == "1");
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.vr_cooling_gesture = en;
        }
        std::ostringstream o;
        o << "OK vr_cooling_gesture=" << (en ? 1 : 0);
        return o.str();
    }
    if (verb == "recenter") {
        g_xr.recenter();
        hooks::request_aim_recenter();
        return "OK recentered";
    }
    if (verb == "aim_mode") {
        std::string arg;
        iss >> arg;
        if (arg == "status" || arg.empty()) {
            std::string cur_m;
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                cur_m = g_cfg.aim_mode;
            }
            return "aim_mode=" + cur_m + " " + hooks::format_aim_status();
        }
        if (arg == "head" || arg == "hand" || arg == "off") {
            std::string prev_m;
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                prev_m = g_cfg.aim_mode;
                g_cfg.aim_mode = arg;
                g_cfg.head_aim = (arg != "off");
            }
            const auto cur = static_cast<xr::RenderMode>(g_render_mode.load(std::memory_order_relaxed));
            const bool en = (arg != "off");
            hooks::set_head_aim_active(en && cur != xr::RenderMode::Theater);
            if (prev_m == "off" || arg == "off") {
                g_xr.recenter();
                hooks::request_aim_recenter();
            }
            log::write("pipe: aim_mode -> %s", arg.c_str());
            return "OK aim_mode=" + arg + " " + hooks::format_aim_status();
        }
        return "ERROR usage: aim_mode head|hand|off|status";
    }
    if (verb == "hand_pitch") {
        float deg = 0.0f;
        if (!(iss >> deg)) return "ERROR usage: hand_pitch <-45..45>";
        const float clamped = std::clamp(deg, -45.0f, 45.0f);
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.hand_pitch_offset_deg = clamped;
        }
        std::ostringstream o;
        o << "OK hand_pitch=" << clamped;
        return o.str();
    }
    if (verb == "head_aim") {
        std::string arg;
        iss >> arg;
        if (arg == "status" || arg.empty()) {
            return hooks::format_aim_status();
        }
        if (arg == "on" || arg == "1" || arg == "off" || arg == "0") {
            const bool en = (arg == "on" || arg == "1");
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                g_cfg.head_aim = en;
                g_cfg.aim_mode = en ? "head" : "off";
            }
            const auto cur = static_cast<xr::RenderMode>(g_render_mode.load(std::memory_order_relaxed));
            hooks::set_head_aim_active(en && cur != xr::RenderMode::Theater);
            return "OK " + hooks::format_aim_status();
        }
        if (arg == "sign") {
            float ys = -1.0f, ps = 1.0f;
            if (!(iss >> ys >> ps)) {
                return "ERROR usage: head_aim sign <yaw_sign> <pitch_sign>";
            }
            hooks::set_head_aim_signs(ys, ps);
            return "OK " + hooks::format_aim_status();
        }
        return "ERROR usage: head_aim on|off|status|sign <ys> <ps>";
    }
    if (verb == "vr_sharpen") {
        float s = 0.55f;
        if (!(iss >> s)) return "ERROR usage: vr_sharpen <0.0..1.0>";
        std::lock_guard<std::mutex> lock(g_cfg_mutex);
        g_cfg.vr_sharpen = std::clamp(s, 0.0f, 1.0f);
        std::ostringstream o;
        o << "OK vr_sharpen=" << g_cfg.vr_sharpen;
        return o.str();
    }
    if (verb == "vr_res_scale") {
        float s = 1.5f;
        if (!(iss >> s)) return "ERROR usage: vr_res_scale <0.5..2.0>";
        const float clamped = std::clamp(s, 0.5f, 2.0f);
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.vr_res_scale = clamped;
        }
        const auto cur = static_cast<xr::RenderMode>(g_render_mode.load(std::memory_order_relaxed));
        if (cur != xr::RenderMode::Theater) {
            uint32_t bb_w = 0, bb_h = 0;
            g_xr.get_backbuffer_size(bb_w, bb_h);
            return engine::set_resolution_scale(engine::compute_safe_resolution_scale(clamped, bb_w, bb_h));
        }
        std::ostringstream o;
        o << "OK vr_res_scale=" << clamped << " (will apply on VR enter)";
        return o.str();
    }
    if (verb == "mono_taa") {
        std::string arg;
        iss >> arg;
        if (arg != "on" && arg != "off" && arg != "1" && arg != "0") {
            return "ERROR usage: mono_taa on|off";
        }
        const bool en = (arg == "on" || arg == "1");
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.mono_taa = en;
        }
        g_pending_mode_refresh.store(true, std::memory_order_relaxed);
        std::ostringstream o;
        o << "OK mono_taa=" << (en ? 1 : 0);
        return o.str();
    }
    if (verb == "vr_delay") {
        int d = 0;
        if (!(iss >> d)) return "ERROR usage: vr_delay <0..2>";
        d = std::clamp(d, 0, 2);
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.vr_delay = d;
        }
        g_xr.set_vr_delay(d);
        std::ostringstream o;
        o << "OK vr_delay=" << d;
        return o.str();
    }
    if (verb == "stereo_phase") {
        const int d = g_xr.cycle_stereo_delay();
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.stereo_delay = d;
        }
        std::ostringstream o;
        o << "OK stereo_delay=" << d;
        return o.str();
    }
    if (verb == "stereo_delay") {
        int d = 1;
        if (!(iss >> d)) return "ERROR usage: stereo_delay <0..2>";
        d = std::clamp(d, 0, 2);
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.stereo_delay = d;
        }
        g_xr.set_stereo_delay(d);
        std::ostringstream o;
        o << "OK stereo_delay=" << d;
        return o.str();
    }
    if (verb == "stereo_fov") {
        std::string arg;
        iss >> arg;
        if (arg != "sym" && arg != "asym") {
            return "ERROR usage: stereo_fov sym|asym";
        }
        const bool asym = (arg == "asym");
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.stereo_asym_fov = asym;
        }
        g_xr.set_stereo_asym_fov(asym);
        std::ostringstream o;
        o << "OK stereo_fov=" << (asym ? "asym" : "sym");
        return o.str();
    }
    if (verb == "sbs_status") {
        return hooks::format_sbs_status();
    }
    if (verb == "sky_status") {
        return hooks::format_sky_status();
    }
    if (verb == "sbs_res_scale") {
        float s = 1.5f;
        if (!(iss >> s)) return "ERROR usage: sbs_res_scale <0.5..2.0>";
        const float clamped = std::clamp(s, 0.5f, 2.0f);
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.sbs_res_scale = clamped;
        }
        g_pending_mode_refresh.store(true, std::memory_order_relaxed);
        std::ostringstream o;
        o << "OK sbs_res_scale=" << clamped;
        return o.str();
    }
    if (verb == "sbs_aa_mode") {
        std::string arg;
        iss >> arg;
        if (arg != "smaa" && arg != "taa" && arg != "fxaa" && arg != "none") {
            return "ERROR usage: sbs_aa_mode smaa|taa|fxaa|none";
        }
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.sbs_aa_mode = arg;
        }
        g_pending_mode_refresh.store(true, std::memory_order_relaxed);
        log::write("pipe: sbs_aa_mode -> %s", arg.c_str());
        return "OK sbs_aa_mode=" + arg;
    }
    if (verb == "vr_hbao") {
        std::string arg;
        iss >> arg;
        if (arg != "on" && arg != "off" && arg != "1" && arg != "0") {
            return "ERROR usage: vr_hbao on|off";
        }
        const bool en = (arg == "on" || arg == "1");
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.vr_hbao = en;
        }
        g_pending_mode_refresh.store(true, std::memory_order_relaxed);
        std::ostringstream o;
        o << "OK vr_hbao=" << (en ? 1 : 0);
        return o.str();
    }
    if (verb == "vr_resample_mode") {
        std::string arg;
        iss >> arg;
        if (arg != "lanczos" && arg != "bicubic_sharp" && arg != "bicubic" && arg != "linear") {
            return "ERROR usage: vr_resample_mode lanczos|bicubic_sharp|bicubic|linear";
        }
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.vr_resample_mode = arg;
        }
        g_pending_mode_refresh.store(true, std::memory_order_relaxed);
        return "OK vr_resample_mode=" + arg;
    }
    if (verb == "vr_taa_sharpness") {
        float s = 1.0f;
        if (!(iss >> s)) return "ERROR usage: vr_taa_sharpness <0.0..2.0>";
        const float clamped = std::clamp(s, 0.0f, 2.0f);
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.vr_taa_sharpness = clamped;
        }
        g_pending_mode_refresh.store(true, std::memory_order_relaxed);
        std::ostringstream o;
        o << "OK vr_taa_sharpness=" << clamped;
        return o.str();
    }
    if (verb == "vr_lod_scale") {
        float s = 1.5f;
        if (!(iss >> s)) return "ERROR usage: vr_lod_scale <0.5..4.0>";
        const float clamped = std::clamp(s, 0.5f, 4.0f);
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.vr_lod_scale = clamped;
        }
        g_pending_mode_refresh.store(true, std::memory_order_relaxed);
        std::ostringstream o;
        o << "OK vr_lod_scale=" << clamped;
        return o.str();
    }
    if (verb == "vr_mip_bias") {
        float b = -0.35f;
        if (!(iss >> b)) return "ERROR usage: vr_mip_bias <-1.5..1.0>";
        const float clamped = std::clamp(b, -1.5f, 1.0f);
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.vr_mip_bias = clamped;
        }
        g_pending_mode_refresh.store(true, std::memory_order_relaxed);
        std::ostringstream o;
        o << "OK vr_mip_bias=" << clamped;
        return o.str();
    }
    if (verb == "vr_anisotropy") {
        int a = 16;
        if (!(iss >> a)) return "ERROR usage: vr_anisotropy <-1|0..16>";
        const int clamped = (a < 0) ? -1 : std::clamp(a, 0, 16);
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.vr_anisotropy = clamped;
        }
        g_pending_mode_refresh.store(true, std::memory_order_relaxed);
        std::ostringstream o;
        o << "OK vr_anisotropy=" << clamped;
        return o.str();
    }
    if (verb == "vr_quality") {
        std::string preset;
        iss >> preset;
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            if (preset == "balanced") {
                g_cfg.vr_scale = 0.75f;
                g_cfg.sbs_res_scale = 1.00f;
                g_cfg.sbs_aa_mode = "smaa";
                g_cfg.vr_hbao = true;
                g_cfg.vr_resample_mode = "lanczos";
                g_cfg.vr_lod_scale = 1.25f;
                g_cfg.vr_mip_bias = -0.25f;
                g_cfg.vr_anisotropy = 16;
                g_cfg.vr_sharpen = 0.50f;
            } else if (preset == "ssaa") {
                g_cfg.vr_scale = 0.85f;
                g_cfg.sbs_res_scale = 1.15f;
                g_cfg.sbs_aa_mode = "smaa";
                g_cfg.vr_hbao = true;
                g_cfg.vr_resample_mode = "lanczos";
                g_cfg.vr_lod_scale = 1.50f;
                g_cfg.vr_mip_bias = -0.35f;
                g_cfg.vr_anisotropy = 16;
                g_cfg.vr_sharpen = 0.45f;
            } else if (preset == "native4k") {
                g_cfg.vr_scale = 1.00f;
                g_cfg.sbs_res_scale = 1.00f;
                g_cfg.sbs_aa_mode = "smaa";
                g_cfg.vr_hbao = true;
                g_cfg.vr_resample_mode = "lanczos";
                g_cfg.vr_lod_scale = 1.75f;
                g_cfg.vr_mip_bias = -0.35f;
                g_cfg.vr_anisotropy = 16;
                g_cfg.vr_sharpen = 0.40f;
            } else if (preset == "max") {
                g_cfg.vr_scale = 1.00f;
                g_cfg.sbs_res_scale = 1.10f;
                g_cfg.sbs_aa_mode = "smaa";
                g_cfg.vr_hbao = true;
                g_cfg.vr_resample_mode = "lanczos";
                g_cfg.vr_lod_scale = 2.00f;
                g_cfg.vr_mip_bias = -0.45f;
                g_cfg.vr_anisotropy = 16;
                g_cfg.vr_sharpen = 0.35f;
            } else {
                return "ERROR usage: vr_quality balanced|ssaa|native4k|max";
            }
        }
        g_pending_mode_refresh.store(true, std::memory_order_relaxed);
        log::write("pipe: vr_quality -> %s", preset.c_str());
        return "OK vr_quality=" + preset;
    }
    if (verb == "sbs_fov") {
        std::string arg;
        iss >> arg;
        if (arg != "sym" && arg != "asym") {
            return "ERROR usage: sbs_fov sym|asym";
        }
        const bool asym = (arg == "asym");
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.sbs_asym_fov = asym;
        }
        g_xr.set_sbs_asym_fov(asym);
        std::ostringstream o;
        o << "OK sbs_fov=" << (asym ? "asym" : "sym");
        return o.str();
    }
    if (verb == "vr_reticle") {
        std::string arg;
        iss >> arg;
        if (arg != "on" && arg != "off" && arg != "1" && arg != "0") {
            return "ERROR usage: vr_reticle on|off";
        }
        const bool en = (arg == "on" || arg == "1");
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.vr_reticle = en;
        }
        g_xr.set_vr_reticle(en);
        std::ostringstream o;
        o << "OK vr_reticle=" << (en ? 1 : 0);
        return o.str();
    }
    if (verb == "vr_hud") {
        std::string arg;
        iss >> arg;
        if (arg != "on" && arg != "off" && arg != "1" && arg != "0") {
            return "ERROR usage: vr_hud on|off";
        }
        const bool en = (arg == "on" || arg == "1");
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.vr_hud = en;
        }
        if (en) {
            bool cur_ui = true;
            if (engine::get_ui_draw(cur_ui) && !cur_ui) {
                engine::set_ui_draw(true);
            }
        }
        g_xr.set_vr_hud(en);
        std::ostringstream o;
        o << "OK vr_hud=" << (en ? 1 : 0);
        return o.str();
    }
    if (verb == "vr_hud_scale") {
        float s = 1.0f;
        if (!(iss >> s)) return "ERROR usage: vr_hud_scale <0.4..2.0>";
        const float clamped = std::clamp(s, 0.4f, 2.0f);
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.vr_hud_scale = clamped;
        }
        g_xr.set_vr_hud_scale(clamped);
        std::ostringstream o;
        o << "OK vr_hud_scale=" << clamped;
        return o.str();
    }
    if (verb == "vr_hud_opacity") {
        float op = 1.0f;
        if (!(iss >> op)) return "ERROR usage: vr_hud_opacity <0.2..1.0>";
        const float clamped = std::clamp(op, 0.2f, 1.0f);
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.vr_hud_opacity = clamped;
        }
        g_xr.set_vr_hud_opacity(clamped);
        std::ostringstream o;
        o << "OK vr_hud_opacity=" << clamped;
        return o.str();
    }
    if (verb == "vr_hud_depth") {
        float d = 2.2f;
        if (!(iss >> d)) return "ERROR usage: vr_hud_depth <0.8..10.0>";
        const float clamped = std::clamp(d, 0.8f, 10.0f);
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.vr_hud_depth_m = clamped;
        }
        g_xr.set_vr_hud_depth_m(clamped);
        std::ostringstream o;
        o << "OK vr_hud_depth=" << clamped;
        return o.str();
    }
    if (verb == "vr_hud_mask") {
        std::string arg;
        iss >> arg;
        if (arg != "on" && arg != "off" && arg != "1" && arg != "0") {
            return "ERROR usage: vr_hud_mask on|off";
        }
        const bool en = (arg == "on" || arg == "1");
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.vr_hud_mask_center = en;
        }
        g_xr.set_vr_hud_mask_center(en);
        std::ostringstream o;
        o << "OK vr_hud_mask=" << (en ? 1 : 0);
        return o.str();
    }
    if (verb == "vr_weapon_6dof") {
        std::string arg;
        iss >> arg;
        if (arg != "on" && arg != "off" && arg != "1" && arg != "0") {
            return "ERROR usage: vr_weapon_6dof on|off";
        }
        const bool en = (arg == "on" || arg == "1");
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.vr_weapon_6dof = en;
        }
        hooks::set_weapon_6dof_enabled(en);
        std::ostringstream o;
        o << "OK vr_weapon_6dof=" << (en ? 1 : 0);
        return o.str();
    }
    if (verb == "vr_weapon_y_offset") {
        float y = -0.12f;
        if (!(iss >> y)) return "ERROR usage: vr_weapon_y_offset <-0.40..0.20>";
        const float clamped = std::clamp(y, -0.40f, 0.20f);
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.vr_weapon_y_offset = clamped;
        }
        hooks::set_weapon_y_offset(clamped);
        std::ostringstream o;
        o << "OK vr_weapon_y_offset=" << clamped;
        return o.str();
    }
    if (verb == "haptic_scale") {
        float s = 1.0f;
        if (!(iss >> s)) return "ERROR usage: haptic_scale <0.0..1.0>";
        const float clamped = std::clamp(s, 0.0f, 1.0f);
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.haptic_scale = clamped;
        }
        std::ostringstream o;
        o << "OK haptic_scale=" << clamped;
        return o.str();
    }
    if (verb == "haptic_test") {
        hooks::trigger_haptic_pulse(3, 0.75f, 200);
        return "OK haptic_test (200ms both hands)";
    }
    if (verb == "controller_shortcuts") {
        std::string arg;
        iss >> arg;
        if (arg != "on" && arg != "off" && arg != "1" && arg != "0") {
            return "ERROR usage: controller_shortcuts on|off";
        }
        const bool en = (arg == "on" || arg == "1");
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.controller_shortcuts = en;
        }
        std::ostringstream o;
        o << "OK controller_shortcuts=" << (en ? 1 : 0);
        return o.str();
    }
    if (verb == "sbs_native_rt") {
        std::string arg;
        iss >> arg;
        if (arg != "on" && arg != "off" && arg != "1" && arg != "0") {
            return "ERROR usage: sbs_native_rt on|off";
        }
        const bool en = (arg == "on" || arg == "1");
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.sbs_native_rt = en;
        }
        if (!en) {
            hooks::set_native_eye_render_targets({});
            engine::release_native_eye_targets();
        }
        g_pending_mode_refresh.store(true, std::memory_order_relaxed);
        std::ostringstream o;
        o << "OK sbs_native_rt=" << (en ? 1 : 0);
        return o.str();
    }
    if (verb == "reticle_scale") {
        float s = 0.62f;
        if (!(iss >> s)) return "ERROR usage: reticle_scale <0.25..2.0>";
        const float clamped = std::clamp(s, 0.25f, 2.0f);
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.reticle_scale = clamped;
        }
        g_xr.set_reticle_scale(clamped);
        std::ostringstream o;
        o << "OK reticle_scale=" << clamped;
        return o.str();
    }
    if (verb == "reticle_depth") {
        float d = 12.0f;
        if (!(iss >> d)) return "ERROR usage: reticle_depth <1..100>";
        const float clamped = std::clamp(d, 1.0f, 100.0f);
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.reticle_depth_m = clamped;
        }
        g_xr.set_reticle_depth_m(clamped);
        std::ostringstream o;
        o << "OK reticle_depth=" << clamped;
        return o.str();
    }
    if (verb == "auto_first_person") {
        std::string arg;
        iss >> arg;
        if (arg != "on" && arg != "off" && arg != "1" && arg != "0") {
            return "ERROR usage: auto_first_person on|off";
        }
        const bool en = (arg == "on" || arg == "1");
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.auto_first_person = en;
        }
        std::ostringstream o;
        o << "OK auto_first_person=" << (en ? 1 : 0);
        return o.str();
    }
    if (verb == "toggle_1p") {
        hooks::pulse_virtual_buttons(XINPUT_GAMEPAD_DPAD_DOWN, 750);
        log::write("pipe: toggle_1p -> pulsing DPAD_DOWN (750ms)");
        return "OK pulsing DPAD_DOWN (750ms)";
    }
    if (verb == "vr_mode") {
        std::string arg;
        iss >> arg;
        if (arg == "theater") {
            switch_mode(xr::RenderMode::Theater);
            return "OK vr_mode=theater";
        }
        if (arg == "stereo" || arg == "sbs") {
            switch_mode(xr::RenderMode::StereoSBS);
            return "OK vr_mode=stereo_sbs";
        }
        if (arg == "aer") {
            switch_mode(xr::RenderMode::StereoAER);
            return "OK vr_mode=stereo_aer";
        }
        if (arg == "mono") {
            switch_mode(xr::RenderMode::Mono6DOF);
            return "OK vr_mode=mono";
        }
        return "ERROR usage: vr_mode theater|sbs|stereo|mono|aer";
    }
    if (verb == "vr_scale") {
        float s = 0.5f;
        if (!(iss >> s)) return "ERROR usage: vr_scale <0.25..1.0>";
        std::lock_guard<std::mutex> lock(g_cfg_mutex);
        g_cfg.vr_scale = std::clamp(s, 0.25f, 1.0f);
        std::ostringstream o;
        o << "OK vr_scale=" << g_cfg.vr_scale;
        return o.str();
    }
    if (verb == "world_scale") {
        float s = 1.0f;
        if (!(iss >> s)) return "ERROR usage: world_scale <0.25..4.0>";
        const float clamped = std::clamp(s, 0.25f, 4.0f);
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.world_scale = clamped;
        }
        g_xr.set_world_scale(clamped);
        std::ostringstream o;
        o << "OK world_scale=" << clamped;
        return o.str();
    }
    if (verb == "ipd_scale") {
        float s = 1.0f;
        if (!(iss >> s)) return "ERROR usage: ipd_scale <0.0..2.0>";
        std::lock_guard<std::mutex> lock(g_cfg_mutex);
        g_cfg.ipd_scale = std::clamp(s, 0.0f, 2.0f);
        std::ostringstream o;
        o << "OK ipd_scale=" << g_cfg.ipd_scale;
        return o.str();
    }
    if (verb == "theater") {
        std::string sub;
        iss >> sub;
        if (sub == "on") {
            switch_mode(xr::RenderMode::Theater);
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.theater = true;
            return "OK theater=1";
        }
        if (sub == "off") {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.theater = false;
            return "OK theater=0";
        }
        if (sub == "size") {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            float w = g_cfg.theater_width_m;
            float d = g_cfg.theater_distance_m;
            if (iss >> w >> d) {
                g_cfg.theater_width_m = w;
                g_cfg.theater_distance_m = d;
                std::ostringstream o;
                o << "OK theater width=" << w << "m distance=" << d << "m";
                return o.str();
            }
            return "ERROR usage: theater size <width_m> <distance_m>";
        }
        return "ERROR usage: theater on|off | theater size <w> <d>";
    }
    if (verb == "status") {
        const auto xr_st = g_xr.status();
        const mem::ModuleInfo mod = mem::get_main_module_info();
        config::Config cfg_copy{};
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            cfg_copy = g_cfg;
        }
        const auto cur_mode = static_cast<xr::RenderMode>(g_render_mode.load(std::memory_order_relaxed));
        const hooks::HeadAimState aim_st = hooks::get_head_aim_state();
        std::ostringstream o;
        o << "SWBF2015-VR v" << SWBFVR_VERSION_STRING
          << " | mode=" << mode_name(cur_mode)
          << " sbs_hits=" << hooks::get_stereo_sbs_hits()
          << " cam_hits=" << hooks::get_camera_hook_hits()
          << " aim_mode=" << cfg_copy.aim_mode
          << " head_aim=" << (aim_st.live ? 1 : (aim_st.active ? 2 : 0))
          << " hand_pitch=" << cfg_copy.hand_pitch_offset_deg
          << " rhand=" << (xr_st.right_hand_valid ? 1 : 0)
          << " aim_hits=" << aim_st.hits
          << " | base=0x" << std::hex << mod.base
          << " ts=0x" << mod.timestamp << std::dec
          << " | presents=" << hooks::get_present_count()
          << " | vr_scale=" << cfg_copy.vr_scale
          << " vr_res=" << cfg_copy.vr_res_scale
          << " sbs_res=" << cfg_copy.sbs_res_scale
          << " sbs_aa=" << cfg_copy.sbs_aa_mode
          << " hbao=" << (cfg_copy.vr_hbao ? 1 : 0)
          << " resample=" << cfg_copy.vr_resample_mode
          << " lod=" << cfg_copy.vr_lod_scale
          << " mip=" << cfg_copy.vr_mip_bias
          << " aniso=" << cfg_copy.vr_anisotropy
          << " native_rt=" << (cfg_copy.sbs_native_rt ? 1 : 0)
          << " (active=" << (xr_st.native_eye_rt ? 1 : 0) << ")"
          << " sharpen=" << cfg_copy.vr_sharpen
          << " mono_taa=" << (cfg_copy.mono_taa ? 1 : 0)
          << " reticle=" << (xr_st.vr_reticle ? 1 : 0)
          << "(" << cfg_copy.reticle_style << ")"
          << " reticle_scale=" << xr_st.reticle_scale
          << " ret_depth=" << xr_st.reticle_depth_m
          << " turn=" << cfg_copy.turn_mode << "(" << cfg_copy.snap_turn_deg << "deg)"
          << " vig=" << cfg_copy.comfort_vignette
          << " lh=" << (cfg_copy.left_handed ? 1 : 0)
          << "(sw=" << (cfg_copy.left_handed_swap_sticks ? 1 : 0) << ")"
          << " 2h=" << (cfg_copy.two_handed_grip ? 1 : 0)
          << "(act=" << (xr_st.two_handed_active ? 1 : 0) << ")"
          << " h_off=" << cfg_copy.height_offset_m
          << " melee=" << (cfg_copy.vr_melee_gesture ? 1 : 0)
          << " cool=" << (cfg_copy.vr_cooling_gesture ? 1 : 0)
          << " menu=" << (xr_st.menu_visible ? 1 : 0)
          << " lhand=" << (xr_st.left_hand_valid ? 1 : 0)
          << " vr_hud=" << (xr_st.vr_hud ? 1 : 0)
          << "(act=" << (xr_st.vr_hud_active ? 1 : 0)
          << ",sc=" << xr_st.vr_hud_scale
          << ",op=" << xr_st.vr_hud_opacity
          << ",d=" << xr_st.vr_hud_depth_m
          << ",mask=" << (xr_st.vr_hud_mask_center ? 1 : 0) << ")"
          << " fp6dof=" << (cfg_copy.vr_weapon_6dof ? 1 : 0)
          << "(" << hooks::get_weapon_6dof_hits() << ",y=" << cfg_copy.vr_weapon_y_offset << ")"
          << " haptic=" << cfg_copy.haptic_scale
          << "(pkts=" << hooks::get_rumble_packets() << ")"
          << " pad_sc=" << (cfg_copy.controller_shortcuts ? 1 : 0)
          << " auto_1p=" << (cfg_copy.auto_first_person ? 1 : 0)
          << " fg=" << (hooks::is_foreground_enabled() ? 1 : 0)
          << " respawns=" << aim_st.respawn_count
          << " sbs_fov=" << (xr_st.sbs_asym_fov ? "asym" : "sym")
          << " world_scale=" << cfg_copy.world_scale
          << " ipd_scale=" << cfg_copy.ipd_scale
          << " vr_delay=" << xr_st.vr_delay
          << " delay=" << xr_st.stereo_delay
          << " sfov=" << (xr_st.stereo_asym_fov ? "asym" : "sym")
          << " | xr_init=" << (xr_st.initialized ? 1 : 0)
          << " xr_run=" << (xr_st.session_running ? 1 : 0)
          << " xr_frames=" << xr_st.frames_submitted
          << " q=" << xr_st.pending_queue_depth
          << " q_drop=" << xr_st.queue_drops
          << " q_miss=" << xr_st.queue_misses
          << " fps=" << xr_st.avg_fps
          << " frame_ms=" << xr_st.avg_frame_ms
          << " game_ms=" << xr_st.avg_game_ms
          << " wait_ms=" << xr_st.avg_wait_ms
          << " blit_ms=" << xr_st.avg_blit_ms
          << " end_ms=" << xr_st.avg_end_ms
          << " dxgi_ms=" << hooks::get_avg_dxgi_present_ms()
          << " period_ms=" << xr_st.predicted_period_ms
          << " runtime='" << xr_st.runtime_name << "'"
          << " system='" << xr_st.system_name << "'"
          << " rec_eye=" << xr_st.rec_eye_width << "x" << xr_st.rec_eye_height
          << " bb=" << xr_st.bb_width << "x" << xr_st.bb_height
          << " eye_swap=" << xr_st.eye_width << "x" << xr_st.eye_height
          << " quad=" << xr_st.quad_width << "x" << xr_st.quad_height;
        if (xr_st.head_valid) {
            const float yaw_deg = math::extract_yaw_rad(xr_st.head_orient) * 57.2957795f;
            char hb[128]{};
            std::snprintf(hb, sizeof(hb), " | head=(%.2f,%.2f,%.2f) yaw=%.1fdeg",
                          xr_st.head_pos.x, xr_st.head_pos.y, xr_st.head_pos.z, yaw_deg);
            o << hb;
        }
        if (xr_st.views_valid) {
            char vb[160]{};
            std::snprintf(vb, sizeof(vb),
                          " | ipd=%.1fmm L_fov=(%.1f,%.1f,%.1f,%.1f)deg",
                          xr_st.ipd_m * 1000.0f,
                          xr_st.left_fov_deg[0], xr_st.left_fov_deg[1],
                          xr_st.left_fov_deg[2], xr_st.left_fov_deg[3]);
            o << vb;
        }
        if (!xr_st.last_error.empty()) {
            o << " last_err='" << xr_st.last_error << "'";
        }
        return o.str();
    }

    if (verb == "fb_status") {
        return engine::format_status();
    }
    if (verb == "fb_shadows") {
        std::string opt, val;
        iss >> opt >> val;
        if (opt.empty() || opt == "status") {
            return engine::format_shadow_status();
        }
        return engine::set_shadow_option(opt, val);
    }
    if (verb == "fb_vtable") {
        return engine::dump_game_renderer_vtable(32);
    }
    if (verb == "fb_scan_rv") {
        return engine::scan_render_view();
    }
    if (verb == "fb_rv_trace") {
        return hooks::format_rv_trace();
    }
    if (verb == "fb_vr_clean") {
        std::string arg;
        iss >> arg;
        const auto cur_mode = static_cast<xr::RenderMode>(g_render_mode.load(std::memory_order_relaxed));
        config::Config cfg_copy{};
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            cfg_copy = g_cfg;
        }
        const engine::VrQualityConfig quality = build_vr_quality_config(cur_mode, cfg_copy);
        if (arg == "on" || arg == "1") return engine::set_vr_clean(true, quality);
        if (arg == "off" || arg == "0") return engine::set_vr_clean(false, quality);
        return "ERROR usage: fb_vr_clean on|off";
    }
    if (verb == "fb_fov") {
        float deg = -1.0f;
        if (!(iss >> deg)) return "ERROR usage: fb_fov <deg> (-1 = default)";
        return engine::set_force_fov(deg);
    }
    if (verb == "fb_res_scale") {
        float s = 1.0f;
        if (!(iss >> s)) return "ERROR usage: fb_res_scale <0.5..2.0>";
        return engine::set_resolution_scale(s);
    }
    if (verb == "fb_ui") {
        std::string arg;
        iss >> arg;
        if (arg == "on" || arg == "1") return engine::set_ui_draw(true);
        if (arg == "off" || arg == "0") return engine::set_ui_draw(false);
        return "ERROR usage: fb_ui on|off";
    }

    bool research = false;
    std::string dump_dir;
    {
        std::lock_guard<std::mutex> lock(g_cfg_mutex);
        research = g_cfg.research;
        dump_dir = g_cfg.dump_dir;
    }
    if (!research) {
        return "ERROR research=0 in swbfvr.ini";
    }

    if (verb == "dump") {
        std::string custom_path;
        std::getline(iss >> std::ws, custom_path);
        std::filesystem::path out_path = custom_path.empty()
            ? (std::filesystem::path(dump_dir) / "swbf2015_mem.bin")
            : std::filesystem::path(custom_path);
        std::string summary;
        mem::dump_main_module(out_path, summary);
        log::write("pipe: dump -> %s", summary.c_str());
        return summary;
    }
    if (verb == "peek") {
        std::string addr_str;
        size_t len = 16;
        iss >> addr_str >> len;
        if (addr_str.empty()) {
            return "ERROR usage: peek <hex_addr> <len>";
        }
        const uintptr_t addr = static_cast<uintptr_t>(std::strtoull(addr_str.c_str(), nullptr, 16));
        return mem::hex_peek(addr, len);
    }
    if (verb == "scan") {
        std::string sec;
        std::string pat;
        iss >> sec;
        std::getline(iss >> std::ws, pat);
        if (sec.empty() || pat.empty()) {
            return "ERROR usage: scan <section> <aob>";
        }
        const auto res = mem::aob_scan_section(sec, pat);
        if (!res.has_value()) {
            return "NOT_FOUND";
        }
        std::ostringstream o;
        o << "FOUND 0x" << std::hex << *res;
        return o.str();
    }

    return "ERROR unknown command (try 'help')";
}

void on_present(IDXGISwapChain* sc, ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    crash::Scope crash_scope(crash::Step::Present);
    engine::tick_deferred_rt_releases();

    const uint64_t now_ms = GetTickCount64();

    const bool f5_down = (GetAsyncKeyState(VK_F5) & 0x8000) != 0;
    const bool f6_down = (GetAsyncKeyState(VK_F6) & 0x8000) != 0;
    const bool f7_down = (GetAsyncKeyState(VK_F7) & 0x8000) != 0;
    const bool f8_down = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
    const bool f9_down = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
    const bool f10_down = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
    const bool f11_down = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;

    if (f5_down && !g_prev_f5) {
        trigger_toggle_first_person("F5");
    }
    if (f6_down && !g_prev_f6) {
        trigger_cycle_vr_mode("F6");
    }
    if (f7_down && !g_prev_f7) {
        trigger_toggle_hud("F7");
    }
    if (f8_down && !g_prev_f8) {
        g_vr_menu.toggle(now_ms);
        hooks::trigger_haptic_pulse(3, 0.35f, 45);
        log::write("core: F8 -> vr_menu=%d", g_vr_menu.is_open() ? 1 : 0);
    }
    const int pending_menu = g_pending_menu_cmd.exchange(0, std::memory_order_relaxed);
    if (pending_menu == 1) {
        g_vr_menu.set_open(true, now_ms);
    } else if (pending_menu == 2) {
        g_vr_menu.set_open(false, now_ms);
    } else if (pending_menu == 3) {
        g_vr_menu.toggle(now_ms);
    }
    if (f9_down && !g_prev_f9) {
        trigger_recenter("F9");
    }
    if (f10_down && !g_prev_f10) {
        const auto cur = static_cast<xr::RenderMode>(g_render_mode.load(std::memory_order_relaxed));
        if (cur == xr::RenderMode::StereoAER) {
            const int d = g_xr.cycle_stereo_delay();
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.stereo_delay = d;
        } else {
            const int d = g_xr.cycle_vr_delay();
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            g_cfg.vr_delay = d;
        }
    }
    if (f11_down && !g_prev_f11) {
        trigger_toggle_aim_mode("F11");
    }
    g_prev_f5 = f5_down;
    g_prev_f6 = f6_down;
    g_prev_f7 = f7_down;
    g_prev_f8 = f8_down;
    g_prev_f9 = f9_down;
    g_prev_f10 = f10_down;
    g_prev_f11 = f11_down;

    config::Config cfg_copy{};
    {
        std::lock_guard<std::mutex> lock(g_cfg_mutex);
        cfg_copy = g_cfg;
    }

    const auto mode = static_cast<xr::RenderMode>(g_render_mode.load(std::memory_order_relaxed));
    const engine::VrQualityConfig quality = build_vr_quality_config(mode, cfg_copy);
    uint32_t bb_w = 0;
    uint32_t bb_h = 0;
    g_xr.get_backbuffer_size(bb_w, bb_h);
    const float eff_res = engine::compute_safe_resolution_scale(cfg_copy.vr_res_scale, bb_w, bb_h);
    const float target_rs =
        (mode == xr::RenderMode::StereoSBS || (mode == xr::RenderMode::Mono6DOF && cfg_copy.sbs_native_rt))
            ? 1.0f : eff_res;
    const bool need_hide_ui_for_sbs = (mode == xr::RenderMode::StereoSBS && !cfg_copy.sbs_native_rt);

    if (g_pending_enter_vr.exchange(false, std::memory_order_relaxed)) {
        float cur_rs = 1.0f;
        if (engine::get_resolution_scale(cur_rs)) {
            g_saved_res_scale = cur_rs;
            g_have_saved_res_scale = true;
        }
        log::write("core: enter VR resScale (bb=%ux%u req=%.2f target=%.2f) -> %s",
                   bb_w, bb_h, cfg_copy.vr_res_scale, target_rs,
                   engine::set_resolution_scale(target_rs).c_str());
        if (need_hide_ui_for_sbs) {
            bool cur_ui = true;
            if (engine::get_ui_draw(cur_ui) && cur_ui) {
                log::write("core: StereoSBS auto-hide 2D UI -> %s", engine::set_ui_draw(false).c_str());
                g_hid_ui_for_sbs = true;
            }
        }
        if (cfg_copy.auto_vr_clean) {
            log::write("core: enter VR -> %s", engine::set_vr_clean(true, quality).c_str());
        }
    }
    if (g_pending_leave_vr.exchange(false, std::memory_order_relaxed)) {
        if (g_hid_ui_for_sbs) {
            log::write("core: leave StereoSBS restore 2D UI -> %s", engine::set_ui_draw(true).c_str());
            g_hid_ui_for_sbs = false;
        }
        log::write("core: leave VR -> %s", engine::set_force_fov(-1.0f).c_str());
        if (cfg_copy.auto_vr_clean) {
            log::write("core: leave VR clean -> %s", engine::set_vr_clean(false, quality).c_str());
        }
        if (g_have_saved_res_scale) {
            log::write("core: leave VR resScale -> %s", engine::set_resolution_scale(g_saved_res_scale).c_str());
            g_have_saved_res_scale = false;
        }
    }
    if (g_pending_mode_refresh.exchange(false, std::memory_order_relaxed) &&
        mode != xr::RenderMode::Theater) {
        if (need_hide_ui_for_sbs) {
            bool cur_ui = true;
            if (engine::get_ui_draw(cur_ui) && cur_ui) {
                log::write("core: StereoSBS auto-hide 2D UI -> %s", engine::set_ui_draw(false).c_str());
                g_hid_ui_for_sbs = true;
            }
        } else if (g_hid_ui_for_sbs) {
            log::write("core: leave StereoSBS restore 2D UI -> %s", engine::set_ui_draw(true).c_str());
            g_hid_ui_for_sbs = false;
        }
        engine::enforce_resolution_scale(target_rs);
        if (cfg_copy.auto_vr_clean) {
            engine::enforce_vr_clean(quality);
            log::write("core: mode refresh (%s, aa=%s, hbao=%d) -> %s",
                       mode_name(mode), engine::aa_mode_name(quality.aa_mode),
                       quality.enable_hbao ? 1 : 0, engine::format_status().c_str());
        }
    }

    hooks::set_virtual_gamepad_enabled(cfg_copy.virtual_gamepad);
    hooks::set_horizon_lock(cfg_copy.horizon_lock);
    hooks::set_arm_sync(cfg_copy.arm_sync);
    hooks::set_max_turn_speed(cfg_copy.turn_speed_deg);
    g_xr.set_weapon_smoothing(cfg_copy.weapon_smoothing);
    {
        const std::string weapon = hooks::muzzle::current_weapon();
        std::lock_guard<std::mutex> lock(g_cfg_mutex);
        if (weapon != g_weapon_offsets.weapon()) {
            const bool changed = g_weapon_offsets.select(g_cfg, weapon);
            log::write("core: offsets for %s: %s", weapon.c_str(), g_weapon_offsets.has_own(g_cfg) ? "own" : "shared");
            if (changed) {
                config::set_offsets(cfg_copy, config::get_offsets(g_cfg));
            }
        }
    }
    hooks::muzzle::set_settings({cfg_copy.fire_from_gun, cfg_copy.muzzle_right_m, cfg_copy.muzzle_up_m, cfg_copy.muzzle_forward_m});
    hooks::muzzle::on_tick(mode != xr::RenderMode::Theater && hooks::get_head_aim_state().live);

    if (mode != xr::RenderMode::Theater && (hooks::get_present_count() % 60u) == 0u) {
        engine::enforce_resolution_scale(target_rs);
        if (cfg_copy.auto_vr_clean) {
            engine::enforce_vr_clean(quality);
        }
    }
    const xr::RenderMode effective_mode =
        (mode == xr::RenderMode::Theater && !cfg_copy.theater) ? xr::RenderMode::Theater : mode;

    ID3D11Texture2D* native_eye_ptrs[2]{nullptr, nullptr};
    bool pass_native_eyes = false;
    const bool want_native_rt =
        cfg_copy.sbs_native_rt &&
        (effective_mode == xr::RenderMode::StereoSBS || effective_mode == xr::RenderMode::Mono6DOF);
    if (want_native_rt) {
        uint32_t target_eye_w = 0;
        uint32_t target_eye_h = 0;
        if (g_xr.get_target_eye_size(cfg_copy.vr_scale, target_eye_w, target_eye_h)) {
            engine::NativeEyeTargets nat_rt{};
            if (engine::ensure_native_eye_targets(target_eye_w, target_eye_h, nat_rt) && nat_rt.valid) {
                hooks::NativeEyeRenderTargets h_rt{};
                h_rt.rtv[0] = nat_rt.rtv[0];
                h_rt.rtv[1] = nat_rt.rtv[1];
                h_rt.depth[0] = nat_rt.depth_tex[0];
                h_rt.depth[1] = nat_rt.depth_tex[1];
                h_rt.width = nat_rt.width;
                h_rt.height = nat_rt.height;
                h_rt.active = true;
                hooks::set_native_eye_render_targets(h_rt);
                if (hooks::is_using_native_eye_rt()) {
                    if (effective_mode == xr::RenderMode::StereoSBS) {
                        native_eye_ptrs[0] = static_cast<ID3D11Texture2D*>(nat_rt.d3d_color_tex[0]);
                        native_eye_ptrs[1] = static_cast<ID3D11Texture2D*>(nat_rt.d3d_color_tex[1]);
                        pass_native_eyes = (native_eye_ptrs[0] != nullptr && native_eye_ptrs[1] != nullptr);
                    } else {
                        native_eye_ptrs[0] = static_cast<ID3D11Texture2D*>(nat_rt.d3d_color_tex[0]);
                        native_eye_ptrs[1] = native_eye_ptrs[0];
                        pass_native_eyes = (native_eye_ptrs[0] != nullptr);
                    }
                }
            } else {
                hooks::set_native_eye_render_targets({});
            }
        }
    } else {
        hooks::set_native_eye_render_targets({});
    }

    bool ui_visible = false;
    engine::get_ui_draw(ui_visible);

    if (mode != xr::RenderMode::Theater) {
        const hooks::HeadAimState aim_st = hooks::get_head_aim_state();
        const bool had_cam_state = g_logged_cam_state.load(std::memory_order_relaxed);
        if (had_cam_state &&
            (aim_st.respawn_count != g_prev_respawn_count || (aim_st.live && !g_prev_aim_live))) {
            hooks::notify_sbs_respawn();
        }
        if (!had_cam_state || aim_st.live != g_prev_aim_live) {
            log::write("core: gameplay state aim_live=%d respawns=%llu",
                       aim_st.live ? 1 : 0,
                       static_cast<unsigned long long>(aim_st.respawn_count));
        }
        g_prev_aim_live = aim_st.live;
        g_prev_respawn_count = aim_st.respawn_count;
        g_logged_cam_state.store(true, std::memory_order_relaxed);

        if (g_last_perf_log_ms == 0) {
            g_last_perf_log_ms = now_ms;
        } else if (now_ms - g_last_perf_log_ms >= 15000ull) {
            g_last_perf_log_ms = now_ms;
            const auto xr_st = g_xr.status();
            const auto spikes = g_xr.consume_perf_window_stats();
            const std::string sbs_extra =
                (mode == xr::RenderMode::StereoSBS || mode == xr::RenderMode::Mono6DOF)
                    ? (" | " + hooks::format_aim_sync() + " | " + hooks::format_turning() + " | " + hooks::format_sbs_status())
                    : std::string();
            log::write("core: perf[%s] fps=%.1f frame=%.2fms (game=%.2f wait=%.2f blit=%.2f end=%.2f dxgi=%.2f) max=%.1fms(g=%.1f) spikes(>16=%u,>25=%u) period=%.2fms q=%u(drop=%llu miss=%llu) eye=%ux%u aa=%s hbao=%d aim_live=%d%s",
                       mode_name(mode), xr_st.avg_fps, xr_st.avg_frame_ms,
                       xr_st.avg_game_ms, xr_st.avg_wait_ms, xr_st.avg_blit_ms, xr_st.avg_end_ms,
                       hooks::get_avg_dxgi_present_ms(),
                       spikes.max_frame_ms, spikes.max_game_ms,
                       spikes.spikes_16ms, spikes.spikes_25ms,
                       xr_st.predicted_period_ms, xr_st.pending_queue_depth,
                       static_cast<unsigned long long>(xr_st.queue_drops),
                       static_cast<unsigned long long>(xr_st.queue_misses),
                       xr_st.eye_width, xr_st.eye_height,
                       engine::aa_mode_name(quality.aa_mode),
                       quality.enable_hbao ? 1 : 0,
                       aim_st.live ? 1 : 0,
                       sbs_extra.c_str());
        }
    }

    const hooks::RumbleState rumble = hooks::get_virtual_rumble();
    const float hap_l = (cfg_copy.left_handed ? rumble.right : rumble.left) * cfg_copy.haptic_scale;
    const float hap_r = (cfg_copy.left_handed ? rumble.left : rumble.right) * cfg_copy.haptic_scale;
    g_xr.set_haptic_rumble(hap_l, hap_r);

    if (g_vr_menu.is_open()) {
        const auto xr_snap = g_xr.status();
        xr::VrMenuDisplayState disp{};
        disp.mode_label = menu_mode_label(mode);
        disp.fps = xr_snap.avg_fps;
        disp.eye_w = xr_snap.eye_width;
        disp.eye_h = xr_snap.eye_height;
        disp.two_handed_active = xr_snap.two_handed_active;
        disp.cfg = cfg_copy;
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            disp.weapon = engine::firing::short_weapon_name(g_weapon_offsets.weapon());
            disp.weapon_own = g_weapon_offsets.has_own(g_cfg);
            disp.weapon_pending = hooks::muzzle::weapon_pending();
        }
        g_vr_menu.render_if_needed(disp, now_ms);
        g_xr.set_menu_overlay(true, g_vr_menu.rgba_pixels(),
                              xr::VrMenu::kWidth, xr::VrMenu::kHeight,
                              g_vr_menu.texture_version());
    } else {
        g_xr.set_menu_overlay(false, nullptr, 0, 0, 0);
    }

    xr::ControllerState ctrl{};
    if (g_xr.tick_frame(sc, dev, ctx, effective_mode,
                        cfg_copy.theater_width_m, cfg_copy.theater_distance_m, cfg_copy.theater_height_m,
                        cfg_copy.vr_scale, cfg_copy.ipd_scale, cfg_copy.vr_sharpen, ctrl,
                        pass_native_eyes ? native_eye_ptrs : nullptr, !ui_visible)) {
        const uint16_t dpad_press = g_stick_dpad.process(
            ctrl, cfg_copy.thumbrest_dpad && !g_vr_menu.is_open(),
            cfg_copy.left_handed && cfg_copy.left_handed_swap_sticks);
        const xr::ShortcutResult sc_res = g_shortcuts.process(
            ctrl, now_ms, cfg_copy.controller_shortcuts);
        if (dpad_press != 0) {
            g_shortcuts.mark_menu_used();
            hooks::trigger_haptic_pulse(3, 0.35f, 40);
            if (dpad_press == XINPUT_GAMEPAD_DPAD_DOWN && hooks::get_head_aim_state().live) {
                trigger_toggle_first_person("pad:DPad-Down");  // A quick flick is held long enough to register
            } else {
                log::write("core: pad:DPad %s", dpad_press == XINPUT_GAMEPAD_DPAD_UP     ? "up"
                                                : dpad_press == XINPUT_GAMEPAD_DPAD_DOWN ? "down"
                                                : dpad_press == XINPUT_GAMEPAD_DPAD_LEFT ? "left"
                                                                                         : "right");
            }
        }
        const bool raw_dpad_down = (ctrl.raw_dpad & XINPUT_GAMEPAD_DPAD_DOWN) != 0;
        if (raw_dpad_down && !g_prev_raw_dpad_down && !g_vr_menu.is_open() && hooks::get_head_aim_state().live) {
            trigger_toggle_first_person("pad:RawDPad-Down");
        }
        g_prev_raw_dpad_down = raw_dpad_down;
        if (sc_res.emit_menu_start_pulse && !g_vr_menu.is_open()) {
            hooks::pulse_virtual_buttons(XINPUT_GAMEPAD_START, 140);
        }
        switch (sc_res.action) {
            case xr::ShortcutAction::None:
                break;
            case xr::ShortcutAction::Recenter:
                trigger_recenter("pad:Recenter");
                hooks::trigger_haptic_pulse(3, 0.45f, 75);
                break;
            case xr::ShortcutAction::ToggleAimMode:
                trigger_toggle_aim_mode("pad:AimMode");
                hooks::trigger_haptic_pulse(cfg_copy.left_handed ? 1 : 2, 0.50f, 80);
                break;
            case xr::ShortcutAction::ToggleHud:
                trigger_toggle_hud("pad:Hud");
                hooks::trigger_haptic_pulse(1, 0.45f, 75);
                break;
            case xr::ShortcutAction::CycleVrMode:
                trigger_cycle_vr_mode("pad:CycleMode");
                hooks::trigger_haptic_pulse(3, 0.55f, 95);
                break;
            case xr::ShortcutAction::ToggleFirstPerson:
                trigger_toggle_first_person("pad:1P3P");
                hooks::trigger_haptic_pulse(1, 0.45f, 75);
                break;
            case xr::ShortcutAction::ToggleVrMenu:
                g_vr_menu.toggle(now_ms);
                hooks::trigger_haptic_pulse(3, 0.40f, 55);
                log::write("core: pad:Menu+R3 -> vr_menu=%d", g_vr_menu.is_open() ? 1 : 0);
                break;
        }

        if (g_vr_menu.is_open()) {
            xr::VrMenuKeyInput keys{};
            keys.up = (GetAsyncKeyState(VK_UP) & 0x8000) != 0;
            keys.down = (GetAsyncKeyState(VK_DOWN) & 0x8000) != 0;
            keys.left = (GetAsyncKeyState(VK_LEFT) & 0x8000) != 0;
            keys.right = (GetAsyncKeyState(VK_RIGHT) & 0x8000) != 0;
            keys.accept = (GetAsyncKeyState(VK_RETURN) & 0x8000) != 0;
            keys.back = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;

            const xr::VrMenuAction mact = g_vr_menu.update_input(ctrl, keys, now_ms);
            if (mact.navigated) {
                hooks::trigger_haptic_pulse(3, 0.22f, 25);
            }
            if (mact.adjust) {
                apply_vr_menu_action(mact, now_ms);
                hooks::trigger_haptic_pulse(3, 0.38f, 45);
            }
            if (mact.closed) {
                g_suppress_b_after_menu_close = true;
                hooks::trigger_haptic_pulse(3, 0.30f, 35);
                log::write("core: vr_menu closed");
            }
            g_snap_turn.reset();
            g_gestures.reset();
            g_smoothed_vignette = 0.0f;
            g_xr.set_vignette_strength(0.0f);

            xr::ControllerState neutral{};
            neutral.active = ctrl.active;
            hooks::publish_virtual_gamepad_state(neutral);
        } else {
            if (g_suppress_b_after_menu_close) {
                if (ctrl.b) {
                    ctrl.b = false;
                } else {
                    g_suppress_b_after_menu_close = false;
                }
            }
            const hooks::HeadAimState aim_st = hooks::get_head_aim_state();
            const bool in_vr_gameplay = (mode != xr::RenderMode::Theater && aim_st.live);

            // Two-handed virtual stock haptic feedback & off-hand Star Card guard
            const bool two_hand_now = in_vr_gameplay && aim_st.is_hand && g_xr.is_two_handed_active();
            if (two_hand_now != g_prev_two_handed) {
                const int support_mask = cfg_copy.left_handed ? 2 : 1;
                hooks::trigger_haptic_pulse(support_mask, two_hand_now ? 0.38f : 0.20f, 35);
                g_prev_two_handed = two_hand_now;
            }

            xr::XInputMappingOptions map_opts{};
            map_opts.left_handed_triggers = cfg_copy.left_handed;
            map_opts.left_handed_swap_sticks = cfg_copy.left_handed && cfg_copy.left_handed_swap_sticks;
            map_opts.lock_look_pitch = in_vr_gameplay && cfg_copy.horizon_lock;
            map_opts.suppress_left_grip = two_hand_now && !cfg_copy.left_handed;
            map_opts.suppress_right_grip = two_hand_now && cfg_copy.left_handed;
            hooks::set_virtual_gamepad_options(map_opts);

            // Snap-Turn vs Smooth-Turn
            const bool swap_sticks = map_opts.left_handed_swap_sticks;
            // Head-oriented locomotion: rotate movement stick from head frame into Frostbite aim frame
            // so pushing forward always moves where the player is looking even while aiming elsewhere.
            if (in_vr_gameplay && aim_st.is_hand && cfg_copy.locomotion_mode == "head") {
                float head_yaw = 0.0f;
                float head_pitch = 0.0f;
                if (g_xr.get_latest_head_euler(head_yaw, head_pitch)) {
                    if (swap_sticks) {
                        math::rotate_move_to_aim_frame(ctrl.look_x, ctrl.look_y, head_yaw, aim_st.applied_yaw);
                    } else {
                        math::rotate_move_to_aim_frame(ctrl.move_x, ctrl.move_y, head_yaw, aim_st.applied_yaw);
                    }
                }
            }
            const float raw_turn_x = swap_sticks ? ctrl.move_x : ctrl.look_x;
            const float raw_move_x = swap_sticks ? ctrl.look_x : ctrl.move_x;
            const float raw_move_y = swap_sticks ? ctrl.look_y : ctrl.move_y;
            if (in_vr_gameplay && cfg_copy.turn_mode == "snap") {
                const float snap_delta = g_snap_turn.update(raw_turn_x, now_ms, cfg_copy.snap_turn_deg);
                if (swap_sticks) {
                    ctrl.move_x = 0.0f;
                } else {
                    ctrl.look_x = 0.0f;
                }
                if (std::fabs(snap_delta) > 1e-5f) {
                    hooks::add_snap_turn_yaw(snap_delta);
                    hooks::trigger_haptic_pulse(cfg_copy.left_handed ? 1 : 2, 0.25f, 25);
                    g_snap_vignette_until_ms = now_ms + 130ull;
                }
            } else {
                g_snap_turn.reset();
            }

            // Optional Comfort Vignette
            const float dt_s = (g_last_vignette_ms > 0 && now_ms > g_last_vignette_ms)
                ? std::clamp(static_cast<float>(now_ms - g_last_vignette_ms) * 0.001f, 0.001f, 0.10f)
                : 0.011f;
            g_last_vignette_ms = now_ms;
            if (in_vr_gameplay && cfg_copy.comfort_vignette > 0.001f) {
                const float move_mag = std::clamp(std::hypot(raw_move_x, raw_move_y), 0.0f, 1.0f);
                const float turn_mag = (cfg_copy.turn_mode == "snap")
                    ? ((now_ms < g_snap_vignette_until_ms) ? 1.0f : 0.0f)
                    : std::fabs(raw_turn_x);
                const float motion = std::max(move_mag, turn_mag);
                const float target_vig = (motion > 0.15f)
                    ? cfg_copy.comfort_vignette * std::clamp((motion - 0.15f) / 0.65f, 0.0f, 1.0f)
                    : 0.0f;
                const float rate = (target_vig > g_smoothed_vignette) ? 14.0f : 5.5f;
                g_smoothed_vignette += (target_vig - g_smoothed_vignette) * std::min(1.0f, rate * dt_s);
            } else {
                g_smoothed_vignette = 0.0f;
            }
            g_xr.set_vignette_strength(g_smoothed_vignette);

            // Physical VR Gestures (Melee Swing & optional Cooling-Flush Tap)
            if (in_vr_gameplay) {
                const xr::GestureResult g_res = g_gestures.update(
                    ctrl, now_ms, cfg_copy.vr_melee_gesture, cfg_copy.vr_cooling_gesture, cfg_copy.left_handed);
                if (g_res.event == xr::GestureEvent::MeleeSwing) {
                    hooks::pulse_virtual_buttons(XINPUT_GAMEPAD_RIGHT_THUMB, 120);
                    hooks::trigger_haptic_pulse(g_res.hand_mask, 0.72f, 85);
                    log::write("core: gesture -> MeleeSwing (hand=%d)", g_res.hand_mask);
                } else if (g_res.event == xr::GestureEvent::CoolingFlush) {
                    hooks::pulse_virtual_buttons(XINPUT_GAMEPAD_X, 120);
                    hooks::trigger_haptic_pulse(3, 0.45f, 65);
                    log::write("core: gesture -> CoolingFlush");
                }
            } else {
                g_gestures.reset();
            }

            hooks::publish_virtual_gamepad_state(ctrl);
        }
    }
    save_after_menu_close();
}

void on_post_present(IDXGISwapChain* sc, ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    g_xr.clear_backbuffer_for_hud(sc, dev, ctx);
}

void on_resize(IDXGISwapChain* /*sc*/, UINT w, UINT h) {
    g_xr.on_resize(w, h);
}

}  // namespace

void start() {
    const std::filesystem::path exe_dir = get_exe_dir();
    log::init(exe_dir / "swbfvr.log");
    log::write("=== %s v%s by %s starting ===",
               SWBFVR_PROJECT_NAME, SWBFVR_VERSION_STRING, SWBFVR_BRAND_NAME);

    // Let DRM/emulator static DLL initialization settle before creating D3D11 hooks.
    Sleep(500);

    g_ini_path = exe_dir / "swbfvr.ini";
    const config::Config loaded = config::load(g_ini_path);
    {
        std::lock_guard<std::mutex> lock(g_cfg_mutex);
        g_cfg = loaded;
    }
    g_xr.set_vr_delay(loaded.vr_delay);
    g_xr.set_stereo_delay(loaded.stereo_delay);
    g_xr.set_stereo_asym_fov(loaded.stereo_asym_fov);
    g_xr.set_sbs_asym_fov(loaded.sbs_asym_fov);
    g_xr.set_vr_reticle(loaded.vr_reticle);
    g_xr.set_reticle_scale(loaded.reticle_scale);
    g_xr.set_reticle_depth_m(loaded.reticle_depth_m);
    g_xr.set_reticle_style(parse_reticle_style_int(loaded.reticle_style));
    g_xr.set_world_scale(loaded.world_scale);
    g_xr.set_left_handed(loaded.left_handed);
    g_xr.set_two_handed_grip(loaded.two_handed_grip);
    g_xr.set_height_offset_m(loaded.height_offset_m);
    g_xr.set_vr_hud(loaded.vr_hud);
    g_xr.set_vr_hud_scale(loaded.vr_hud_scale);
    g_xr.set_vr_hud_opacity(loaded.vr_hud_opacity);
    g_xr.set_vr_hud_depth_m(loaded.vr_hud_depth_m);
    g_xr.set_vr_hud_mask_center(loaded.vr_hud_mask_center);
    hooks::set_weapon_6dof_enabled(loaded.vr_weapon_6dof);
    hooks::set_weapon_y_offset(loaded.vr_weapon_y_offset);
    hooks::set_horizon_lock(loaded.horizon_lock);
    hooks::set_arm_sync(loaded.arm_sync);
    hooks::set_max_turn_speed(loaded.turn_speed_deg);
    g_xr.set_weapon_smoothing(loaded.weapon_smoothing);
    {
        xr::XInputMappingOptions init_opts{};
        init_opts.left_handed_triggers = loaded.left_handed;
        init_opts.left_handed_swap_sticks = loaded.left_handed && loaded.left_handed_swap_sticks;
        hooks::set_virtual_gamepad_options(init_opts);
    }
    log::write("config: enabled=%d theater=%d vr_scale=%.2f vr_res=%.2f sbs_res=%.2f sbs_aa=%s hbao=%d resample=%s lod=%.2f mip=%.2f aniso=%d native_rt=%d sharpen=%.2f mono_taa=%d reticle=%d(%s) reticle_scale=%.2f ret_depth=%.1f vr_hud=%d(sc=%.2f,op=%.2f,d=%.1fm,mask=%d) fp6dof=%d(y=%.2f) turn=%s(%.0fdeg) vig=%.2f lh=%d(sw=%d) 2h=%d h_off=%+.2fm melee=%d cool=%d haptic=%.2f pad_sc=%d auto_1p=%d sbs_fov=%s aim_mode=%s hand_pitch=%.1f world_scale=%.2f ipd_scale=%.2f culling_fov=%.1f vr_delay=%d delay=%d sfov=%s",
               loaded.enabled ? 1 : 0, loaded.theater ? 1 : 0,
               loaded.vr_scale, loaded.vr_res_scale, loaded.sbs_res_scale,
               loaded.sbs_aa_mode.c_str(), loaded.vr_hbao ? 1 : 0, loaded.vr_resample_mode.c_str(),
               loaded.vr_lod_scale, loaded.vr_mip_bias, loaded.vr_anisotropy,
               loaded.sbs_native_rt ? 1 : 0,
               loaded.vr_sharpen,
               loaded.mono_taa ? 1 : 0, loaded.vr_reticle ? 1 : 0, loaded.reticle_style.c_str(),
               loaded.reticle_scale, loaded.reticle_depth_m,
               loaded.vr_hud ? 1 : 0, loaded.vr_hud_scale, loaded.vr_hud_opacity, loaded.vr_hud_depth_m, loaded.vr_hud_mask_center ? 1 : 0,
               loaded.vr_weapon_6dof ? 1 : 0, loaded.vr_weapon_y_offset,
               loaded.turn_mode.c_str(), loaded.snap_turn_deg, loaded.comfort_vignette,
               loaded.left_handed ? 1 : 0, loaded.left_handed_swap_sticks ? 1 : 0,
               loaded.two_handed_grip ? 1 : 0, loaded.height_offset_m,
               loaded.vr_melee_gesture ? 1 : 0, loaded.vr_cooling_gesture ? 1 : 0,
               loaded.haptic_scale, loaded.controller_shortcuts ? 1 : 0,
               loaded.auto_first_person ? 1 : 0, loaded.sbs_asym_fov ? "asym" : "sym",
               loaded.aim_mode.c_str(), loaded.hand_pitch_offset_deg,
               loaded.world_scale, loaded.ipd_scale, loaded.culling_fov,
               loaded.vr_delay, loaded.stereo_delay, loaded.stereo_asym_fov ? "asym" : "sym");

    log::write("config: horizon_lock=%d locomotion=%s thumbrest_dpad=%d arm_sync=%d turn_speed=%.0f weapon_smoothing=%d grip=(%.2f,%.2f,%.2f) fire_from_gun=%d muzzle=(%.2f,%.2f,%.2f) weapons=%zu",
               loaded.horizon_lock ? 1 : 0, loaded.locomotion_mode.c_str(),
               loaded.thumbrest_dpad ? 1 : 0, loaded.arm_sync, loaded.turn_speed_deg,
               loaded.weapon_smoothing,
               loaded.grip_right_m, loaded.grip_up_m, loaded.grip_forward_m,
               loaded.fire_from_gun ? 1 : 0, loaded.muzzle_forward_m, loaded.muzzle_up_m, loaded.muzzle_right_m,
               loaded.weapons.size());

    if (!loaded.enabled) {
        log::write("core: disabled by swbfvr.ini");
        return;
    }

    const safety::GuardStatus guard = safety::evaluate(false);
    log::write("safety: %s (exe=%s ts=0x%08X)",
               guard.reason.c_str(), guard.exe_name.c_str(), guard.timestamp);
    if (!guard.safe) {
        return;
    }
    crash::install(exe_dir / "swbfvr_crash.log");

    const mem::ModuleInfo mod = mem::get_main_module_info();
    if (auto xp = mem::find_section(mod, ".xpdata")) {
        log::write("mem: .xpdata code section at VA 0x%X size=%u bytes",
                   xp->virtual_address, xp->virtual_size);
    }

    control::start_pipe_server(handle_pipe_command);

    if (MH_Initialize() != MH_OK) {
        log::write("core: MH_Initialize failed");
        return;
    }

    g_xr.set_head_aim_query([]() {
        const hooks::HeadAimState st = hooks::get_head_aim_state();
        return xr::HeadAimTracking{st.live, st.applied_yaw, st.applied_pitch, st.is_hand, st.hand_tracked};
    });
    g_xr.set_muzzle_origin_query([](math::Vec3& out_off) {
        return hooks::muzzle::get_active_muzzle_offset(out_off);
    });

    hooks::install_present_hook(on_present, on_resize, on_post_present);
    hooks::install_xinput_hook();
    engine::wait_for_game_code(60000);
    hooks::install_camera_hook(provide_camera_pose);
    hooks::install_stereo_sbs_hook(provide_stereo_pair);
    hooks::set_weapon_6dof_provider([](const xr::HeadAimTracking* matched_aim,
                                       xr::WeaponHandPose& out_hand,
                                       float& out_world_scale) {
        float pitch_off = 0.0f;
        math::Vec3 grip{};
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            pitch_off = g_cfg.hand_pitch_offset_deg;
            out_world_scale = g_cfg.world_scale;
            grip = {g_cfg.grip_right_m, g_cfg.grip_up_m, g_cfg.grip_forward_m};
        }
        const bool ok = g_xr.get_weapon_hand_pose(pitch_off, out_hand, matched_aim);
        out_hand.grip_offset = grip;
        if (ok && out_hand.valid && out_hand.is_hand_aim) {
            hooks::muzzle::on_drawn(hooks::weapon_delta_for(out_hand));
        }
        return ok;
    });
    if (engine::is_supported_build()) {
        const std::filesystem::path weapon_report =
            loaded.research ? (exe_dir / "swbfvr_weapons.txt") : std::filesystem::path{};
        hooks::muzzle::start(weapon_report, [](float yaw, float pitch, math::FirstPersonWeaponDelta& out) {
            const xr::HeadAimTracking aim{true, yaw, pitch, true, true};
            xr::WeaponHandPose pose{};
            float pitch_off = 0.0f;
            math::Vec3 grip{};
            {
                std::lock_guard<std::mutex> lock(g_cfg_mutex);
                pitch_off = g_cfg.hand_pitch_offset_deg;
                grip = {g_cfg.grip_right_m, g_cfg.grip_up_m, g_cfg.grip_forward_m};
            }
            if (!g_xr.get_weapon_hand_pose(pitch_off, pose, &aim, true) || !pose.valid) {
                return false;
            }
            pose.grip_offset = grip;
            out = hooks::weapon_delta_for(pose);
            return true;
        });
    }
    hooks::install_sky_hook();
    hooks::install_aim_hook([](hooks::AimSourceSample& out_sample) {
        bool use_hand = false;
        float pitch_off = 0.0f;
        {
            std::lock_guard<std::mutex> lock(g_cfg_mutex);
            use_hand = (parse_aim_mode(g_cfg.aim_mode) == hooks::AimMode::Hand);
            pitch_off = g_cfg.hand_pitch_offset_deg;
        }
        out_sample.is_hand = use_hand;
        return g_xr.get_latest_aim_euler(use_hand, pitch_off,
                                         out_sample.yaw_rad, out_sample.pitch_rad,
                                         out_sample.head_yaw_rad, out_sample.hand_tracked);
    });
    log::write("core: v%s hooks active (F5=1P/3P, F6=Mode(Theater/StereoSBS/Mono6DOF), F7=VR HUD, F8=VR Menu, F9=Recenter, F11=Aim Mode | Pad: L3+R3=Recenter, Menu+A/B/X/Y/L3/R3)",
               SWBFVR_VERSION_STRING);
}

}  // namespace swbfvr::core
