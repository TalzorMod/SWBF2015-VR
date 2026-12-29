#include "hooks/stereo_sbs_hook.hpp"

#include "common/crash.hpp"
#include "common/log.hpp"
#include "common/math.hpp"
#include "common/mem.hpp"
#include "engine/frostbite.hpp"
#include "hooks/camera_hook.hpp"

#include <MinHook.h>
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace swbfvr::hooks {

namespace {

using BuildWorldViewsFn = void (*)(uintptr_t wrm, uint32_t view_count, uint32_t frame_idx, uintptr_t view_params_array);
using WvdCopyFn = uintptr_t (*)(uintptr_t dst, uintptr_t src);
using SetupFirstPersonRvFn = void (*)(uintptr_t self,
                                      uintptr_t view_ctx,
                                      uintptr_t mesh,
                                      uintptr_t world_ctx,
                                      uint8_t is_1p,
                                      uintptr_t cur_rv,
                                      uintptr_t prev_rv,
                                      uintptr_t arg8,
                                      uint8_t* dirty_out);
using RvSetTransformFn = void (*)(uintptr_t rv, uintptr_t tf_0x90);
using RvSetViewportOffsetFn = void (*)(uintptr_t rv, uintptr_t vp_off);

BuildWorldViewsFn g_orig_build_world_views = nullptr;
void* g_build_views_target = nullptr;
SetupFirstPersonRvFn g_orig_setup_fp_rv = nullptr;
void* g_setup_fp_rv_target = nullptr;
bool g_installed = false;

std::mutex g_provider_mutex;
StereoPairProvider g_provider;
WeaponPoseProvider g_weapon_provider;

std::atomic<int> g_wv_mode{static_cast<int>(WorldViewMode::Off)};
std::atomic<bool> g_using_native_rt{false};
std::atomic<bool> g_last_fg_enable{false};
std::atomic<bool> g_weapon_6dof_enabled{true};
std::atomic<float> g_weapon_y_offset{-0.12f};
std::atomic<uint64_t> g_total_calls{0};
std::atomic<uint64_t> g_sbs_hits{0};
std::atomic<uint64_t> g_weapon_6dof_hits{0};
std::atomic<uint64_t> g_fp_fov_fixes{0};
std::atomic<bool> g_log_next_respawn{false};
std::atomic<bool> g_logged_fp_tf_once{false};
std::atomic<bool> g_logged_fp_fov_once{false};

std::mutex g_native_rt_mutex;
std::atomic<int> g_arm_sync{1};
NativeEyeRenderTargets g_native_rt{};

std::mutex g_state_mutex;
bool g_has_prev_eye[2]{false, false};
float g_prev_base_tf[2][16]{};
xr::EyeRenderTargetPose g_prev_eye[2]{};
bool g_has_prev_fp[2]{false, false};
float g_prev_fp_tf[2][16]{};
uint32_t g_last_half_w = 0;
uint32_t g_last_vp_h = 0;
uint32_t g_last_rw = 0;
uint32_t g_last_rh = 0;

struct ViewportRect {
    uint16_t x;
    uint16_t y;
    uint16_t w;
    uint16_t h;
};

void write_wvd_target_and_rect(uintptr_t wvd,
                               uintptr_t rtv,
                               uintptr_t depth,
                               const ViewportRect& vp_rect,
                               uint32_t rw,
                               uint32_t rh,
                               bool write_targets) {
    if (write_targets) {
        std::memcpy(reinterpret_cast<void*>(wvd + engine::offsets::kWvdOutputColor),
                    &rtv, sizeof(rtv));
        if (depth != 0) {
            std::memcpy(reinterpret_cast<void*>(wvd + engine::offsets::kWvdOutputDepth),
                        &depth, sizeof(depth));
        }
    }
    const uint8_t enable_rs = 1u;
    std::memcpy(reinterpret_cast<void*>(wvd + engine::offsets::kWvdEnableResScale), &enable_rs, sizeof(enable_rs));
    std::memcpy(reinterpret_cast<void*>(wvd + engine::offsets::kWvdViewportRect), &vp_rect, sizeof(ViewportRect));
    std::memcpy(reinterpret_cast<void*>(wvd + engine::offsets::kWvdRenderWidth), &rw, sizeof(rw));
    std::memcpy(reinterpret_cast<void*>(wvd + engine::offsets::kWvdMaxRenderWidth), &rw, sizeof(rw));
    std::memcpy(reinterpret_cast<void*>(wvd + engine::offsets::kWvdRenderHeight), &rh, sizeof(rh));
    std::memcpy(reinterpret_cast<void*>(wvd + engine::offsets::kWvdMaxRenderHeight), &rh, sizeof(rh));
}

void write_wvd_first_person_transform(uintptr_t dst_0x90, const float tf[16]) {
    const float origin_zero[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    std::memcpy(reinterpret_cast<void*>(dst_0x90 + 0x00), tf, 64);
    std::memcpy(reinterpret_cast<void*>(dst_0x90 + 0x40), tf, 64);
    std::memcpy(reinterpret_cast<void*>(dst_0x90 + 0x80), origin_zero, sizeof(origin_zero));
}

math::FirstPersonWeaponDelta make_weapon_delta(const xr::WeaponHandPose& wp) {
    math::FirstPersonWeaponDelta d{};
    d.aim_yaw_rad = wp.aim_yaw_rad;
    d.cancel_head_translation = wp.head_valid;
    if (wp.head_valid) {
        d.head_offset_world = {
            wp.head_pos.x - wp.anchor_pos.x,
            wp.head_pos.y - wp.anchor_pos.y,
            wp.head_pos.z - wp.anchor_pos.z,
        };
    }
    if (!wp.valid || !wp.is_hand_aim) {
        d.apply_hand_6dof = false;
        return d;
    }
    float hy = 0.0f;
    float hp = 0.0f;
    float hr = 0.0f;
    math::extract_euler_yxz(wp.hand_orient, hy, hp, hr);
    // Smoothly attenuate roll near pitch gimbal poles (~72..84 deg).
    const float abs_p = std::fabs(hp);
    const float pole_fade = (abs_p <= 1.26f)
        ? 1.0f
        : std::clamp((1.47f - abs_p) / (1.47f - 1.26f), 0.0f, 1.0f);
    const math::Vec3 ref_pos = wp.head_valid ? wp.head_pos : wp.anchor_pos;
    d.hand_offset_from_head = {
        wp.hand_pos.x - ref_pos.x,
        wp.hand_pos.y - ref_pos.y,
        wp.hand_pos.z - ref_pos.z,
    };
    d.hand_roll_rad = hr * pole_fade;
    d.apply_hand_6dof = true;
    d.lock_grip_to_hand = true;
    d.hand_orient = wp.hand_orient;
    d.aim_pitch_rad = wp.aim_pitch_rad;
    d.grip_offset = wp.grip_offset;
    d.left_handed = wp.left_handed;
    return d;
}

void log_first_person_transform_once(uintptr_t wvd0, const float base_tf[16], const float fp_tf[16], bool hand_6dof) {
    if (g_logged_fp_tf_once.exchange(true, std::memory_order_relaxed)) {
        return;
    }
    float orig_local[16]{};
    float orig_world[16]{};
    const bool r0 = mem::safe_read(wvd0 + engine::offsets::kWvdFirstPersonTransform + 0x00, orig_local, sizeof(orig_local));
    const bool r1 = mem::safe_read(wvd0 + engine::offsets::kWvdFirstPersonTransform + 0x40, orig_world, sizeof(orig_world));
    log::write("stereo_sbs_hook: 1P weapon transform active (hand6dof=%d) origLocal=(%.2f,%.2f,%.2f,ok=%d) origWorld=(%.2f,%.2f,%.2f,ok=%d) base=(%.2f,%.2f,%.2f) fp=(%.2f,%.2f,%.2f)",
               hand_6dof ? 1 : 0,
               orig_local[12], orig_local[13], orig_local[14], r0 ? 1 : 0,
               orig_world[12], orig_world[13], orig_world[14], r1 ? 1 : 0,
               base_tf[12], base_tf[13], base_tf[14],
               fp_tf[12], fp_tf[13], fp_tf[14]);
}

void patch_render_view(uintptr_t rv,
                       const float base_tf[16],
                       const xr::EyeRenderTargetPose& eye,
                       float world_scale,
                       float* out_patched = nullptr) {
    float patched[16]{};
    math::compose_vr_camera_transform(base_tf, eye.rel_pos, eye.rel_orient, world_scale, patched);
    if (out_patched) {
        std::memcpy(out_patched, patched, sizeof(patched));
    }
    std::memcpy(reinterpret_cast<void*>(rv + engine::offsets::kRvTransform), patched, sizeof(patched));

    uint32_t proj_mode = 1;
    if (mem::safe_read(rv + engine::offsets::kRvProjectionMode, &proj_mode, sizeof(proj_mode)) &&
        proj_mode == 0) {
        const math::FrostbiteProjParams pp = math::compute_frostbite_proj_params(
            eye.fov.left, eye.fov.right, eye.fov.up, eye.fov.down);
        const float vp_off[2] = {pp.off_x, pp.off_y};
        const float vp_scale[2] = {1.0f, 1.0f};
        const float subpixel_zero[3] = {0.0f, 0.0f, 0.0f};
        std::memcpy(reinterpret_cast<void*>(rv + engine::offsets::kRvViewportOffset), vp_off, sizeof(vp_off));
        std::memcpy(reinterpret_cast<void*>(rv + engine::offsets::kRvViewportScale), vp_scale, sizeof(vp_scale));
        std::memcpy(reinterpret_cast<void*>(rv + engine::offsets::kRvFovY), &pp.fov_y_rad, sizeof(pp.fov_y_rad));
        std::memcpy(reinterpret_cast<void*>(rv + engine::offsets::kRvAspect), &pp.aspect, sizeof(pp.aspect));
        std::memcpy(reinterpret_cast<void*>(rv + engine::offsets::kRvSubpixelOffset), subpixel_zero, sizeof(subpixel_zero));
        std::memcpy(reinterpret_cast<void*>(rv + engine::offsets::kRvFovX), &pp.fov_x_rad, sizeof(pp.fov_x_rad));
    }

    auto* dirty_flags = reinterpret_cast<uint32_t*>(rv + engine::offsets::kRvDirtyFlags);
    *dirty_flags |= 0xFu;
    call_original_rv_update(rv, 0xFu);
}

void detour_setup_first_person_rv(uintptr_t self,
                                  uintptr_t view_ctx,
                                  uintptr_t mesh,
                                  uintptr_t world_ctx,
                                  uint8_t is_1p,
                                  uintptr_t cur_rv,
                                  uintptr_t prev_rv,
                                  uintptr_t arg8,
                                  uint8_t* dirty_out) {
    const auto wv_mode = static_cast<WorldViewMode>(g_wv_mode.load(std::memory_order_relaxed));
    if (wv_mode != WorldViewMode::StereoSBS || is_1p == 0 || cur_rv == 0 || prev_rv == 0) {
        g_orig_setup_fp_rv(self, view_ctx, mesh, world_ctx, is_1p, cur_rv, prev_rv, arg8, dirty_out);
        return;
    }

    crash::Scope crash_scope(crash::Step::SetupFirstPerson);
    // In StereoSBS (asymmetric Vision Pro FOV + stereo IPD), skip Frostbite's narrow ~55 deg
    // flat-screen 1P weapon FOV override ([mesh + 0x16C]) which otherwise creates a ~20 deg
    // binocular convergence error against the asymmetric viewportOffset and shoves the 1P blaster
    // into the viewer's chin/face. Preserve the exact eye FOV and still apply m_firstPersonTransform.
    if (mesh != 0) {
        uint8_t mesh_flags = 0;
        float custom_1p_fov = -1.0f;
        if (mem::safe_read(mesh + 0x142, &mesh_flags, sizeof(mesh_flags)) &&
            (mesh_flags & 0x8u) != 0 &&
            mem::safe_read(mesh + 0x16C, &custom_1p_fov, sizeof(custom_1p_fov)) &&
            custom_1p_fov != -1.0f) {
            g_fp_fov_fixes.fetch_add(1, std::memory_order_relaxed);
            if (!g_logged_fp_fov_once.exchange(true, std::memory_order_relaxed)) {
                float eye_fov_rad = 0.0f;
                float vp_off[2]{};
                mem::safe_read(cur_rv + engine::offsets::kRvFovY, &eye_fov_rad, sizeof(eye_fov_rad));
                mem::safe_read(cur_rv + engine::offsets::kRvViewportOffset, vp_off, sizeof(vp_off));
                log::write("stereo_sbs_hook: 1P stereo FOV fix active (skipped flat 1P fov=%.1fdeg, kept eye fovY=%.1fdeg vpOff=(%.4f,%.4f))",
                           custom_1p_fov, eye_fov_rad * 57.2957795f, vp_off[0], vp_off[1]);
            }
        }
    }

    if (world_ctx != 0 && mesh != 0 && view_ctx != 0) {
        uintptr_t wrs = 0;
        uint8_t fp_en = 0;
        uint8_t mesh_flags = 0;
        uintptr_t wvd = 0;
        if (mem::safe_read(world_ctx + 0x548, &wrs, sizeof(wrs)) && wrs != 0 &&
            mem::safe_read(wrs + engine::offsets::kWrsSoldierRenderFirstPersonTransformEnable, &fp_en, sizeof(fp_en)) &&
            fp_en != 0 &&
            mem::safe_read(mesh + 0x142, &mesh_flags, sizeof(mesh_flags)) &&
            (mesh_flags & 0x8u) != 0 &&
            mem::safe_read(view_ctx + 0x8, &wvd, sizeof(wvd)) && wvd != 0) {
            auto set_tf = reinterpret_cast<RvSetTransformFn>(engine::offsets::kRvSetTransformFn);
            auto set_vp_off = reinterpret_cast<RvSetViewportOffsetFn>(engine::offsets::kRvSetViewportOffsetFn);
            set_tf(cur_rv, wvd + engine::offsets::kWvdFirstPersonTransform);
            set_tf(prev_rv, wvd + engine::offsets::kWvdPrevFirstPersonTransform);
            if (dirty_out != nullptr) {
                *dirty_out |= 1u;
            }
            set_vp_off(prev_rv, cur_rv + engine::offsets::kRvViewportOffset);
        }
    }

    auto base_fn = reinterpret_cast<SetupFirstPersonRvFn>(engine::offsets::kSetupFirstPersonRenderViewBaseFn);
    base_fn(self, view_ctx, mesh, world_ctx, is_1p, cur_rv, prev_rv, arg8, dirty_out);
}

void detour_build_world_views(uintptr_t wrm, uint32_t view_count, uint32_t frame_idx, uintptr_t view_params_array) {
    crash::Scope crash_scope(crash::Step::BuildViews);
    g_orig_build_world_views(wrm, view_count, frame_idx, view_params_array);
    g_total_calls.fetch_add(1, std::memory_order_relaxed);

    uintptr_t views_begin = 0;
    uintptr_t views_end = 0;
    uintptr_t views_cap = 0;
    constexpr size_t kWvdSize = engine::offsets::kWorldViewDescSize;
    if (wrm != 0 &&
        mem::safe_read(wrm + engine::offsets::kWrmViewsBegin, &views_begin, sizeof(views_begin)) &&
        mem::safe_read(wrm + engine::offsets::kWrmViewsEnd, &views_end, sizeof(views_end)) &&
        mem::safe_read(wrm + engine::offsets::kWrmViewsCap, &views_cap, sizeof(views_cap)) &&
        views_begin >= 0x10000ull &&
        views_end == views_begin + kWvdSize) {
        uint32_t main_vt = 99;
        ViewportRect main_vp{};
        uint8_t fg_now = 0;
        if (mem::safe_read(views_begin + engine::offsets::kWvdViewType, &main_vt, sizeof(main_vt)) &&
            main_vt == 0 &&
            mem::safe_read(views_begin + engine::offsets::kWvdViewportRect, &main_vp, sizeof(main_vp)) &&
            main_vp.w >= 640 && main_vp.h >= 360 &&
            mem::safe_read(views_begin + engine::offsets::kWvdForegroundEnable, &fg_now, sizeof(fg_now))) {
            g_last_fg_enable.store(fg_now != 0, std::memory_order_relaxed);
        }
    }

    const auto wv_mode = static_cast<WorldViewMode>(g_wv_mode.load(std::memory_order_relaxed));
    if (wv_mode == WorldViewMode::Off || wrm == 0) {
        g_using_native_rt.store(false, std::memory_order_relaxed);
        std::lock_guard<std::mutex> lock(g_state_mutex);
        g_has_prev_eye[0] = false;
        g_has_prev_eye[1] = false;
        g_has_prev_fp[0] = false;
        g_has_prev_fp[1] = false;
        return;
    }

    if (views_begin < 0x10000ull ||
        views_end != views_begin + kWvdSize ||
        (wv_mode == WorldViewMode::StereoSBS && views_cap < views_begin + 2 * kWvdSize)) {
        g_using_native_rt.store(false, std::memory_order_relaxed);
        return;
    }

    uint32_t view_type = 99;
    if (!mem::safe_read(views_begin + engine::offsets::kWvdViewType, &view_type, sizeof(view_type)) ||
        view_type != 0) {
        return;
    }

    ViewportRect vp{};
    if (!mem::safe_read(views_begin + engine::offsets::kWvdViewportRect, &vp, sizeof(vp)) ||
        vp.w < 640 || vp.h < 360) {
        return;
    }

    if (wv_mode == WorldViewMode::NativeMono) {
        NativeEyeRenderTargets nrt{};
        {
            std::lock_guard<std::mutex> nlock(g_native_rt_mutex);
            nrt = g_native_rt;
        }
        if (!nrt.active || nrt.rtv[0] == 0 || nrt.width < 256 || nrt.height < 256) {
            g_using_native_rt.store(false, std::memory_order_relaxed);
            return;
        }
        const uint16_t mono_w = static_cast<uint16_t>(nrt.width);
        const uint16_t mono_h = static_cast<uint16_t>(nrt.height);
        const ViewportRect mono_vp{0, 0, mono_w, mono_h};

        bool do_wp = g_weapon_6dof_enabled.load(std::memory_order_relaxed);
        float mono_eye_tf[16]{};
        float mono_base_tf[16]{};
        hooks::CameraPatchMatch mono_cam{};
        bool mono_matched = false;
        xr::WeaponHandPose wp{};
        float wp_scale = 1.0f;
        if (do_wp) {
            WeaponPoseProvider wp_cb;
            {
                std::lock_guard<std::mutex> pl(g_provider_mutex);
                wp_cb = g_weapon_provider;
            }
            if (wp_cb &&
                mem::safe_read(views_begin + engine::offsets::kWvdMainView + engine::offsets::kRvTransform,
                               mono_eye_tf, sizeof(mono_eye_tf))) {
                hooks::CameraPatchMatch cm{};
                const bool matched = hooks::match_camera_patch(mono_eye_tf, cm);
                mono_cam = cm;
                mono_matched = matched;
                if (matched) {
                    std::memcpy(mono_base_tf, cm.base_transform, sizeof(mono_base_tf));
                } else {
                    std::memcpy(mono_base_tf, mono_eye_tf, sizeof(mono_base_tf));
                }
                if (!wp_cb(matched ? &cm.aim : nullptr, wp, wp_scale)) {
                    do_wp = false;
                }
            } else {
                do_wp = false;
            }
        }

        std::lock_guard<std::mutex> lock(g_state_mutex);
        write_wvd_target_and_rect(views_begin, nrt.rtv[0], nrt.depth[0], mono_vp, nrt.width, nrt.height, true);
        if (do_wp) {
            const math::FirstPersonWeaponDelta delta = make_weapon_delta(wp);
            float rig_tf[16]{};
            const bool have_rig = mono_matched && choose_rig_transform(g_arm_sync.load(std::memory_order_relaxed), mono_cam, rig_tf);
            float fp_tf[16]{};
            math::compute_first_person_weapon_view_transform(mono_base_tf, mono_eye_tf, delta, wp_scale, fp_tf, have_rig ? rig_tf : nullptr);
            log_first_person_transform_once(views_begin, mono_base_tf, fp_tf, delta.apply_hand_6dof);
            write_wvd_first_person_transform(views_begin + engine::offsets::kWvdFirstPersonTransform, fp_tf);
            write_wvd_first_person_transform(views_begin + engine::offsets::kWvdPrevFirstPersonTransform,
                                             g_has_prev_fp[0] ? g_prev_fp_tf[0] : fp_tf);
            std::memcpy(g_prev_fp_tf[0], fp_tf, sizeof(fp_tf));
            g_has_prev_fp[0] = true;
            g_weapon_6dof_hits.fetch_add(1, std::memory_order_relaxed);
        }
        g_using_native_rt.store(true, std::memory_order_relaxed);
        g_last_half_w = mono_w;
        g_last_vp_h = mono_h;
        g_last_rw = nrt.width;
        g_last_rh = nrt.height;
        g_sbs_hits.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    StereoPairProvider provider_copy;
    {
        std::lock_guard<std::mutex> lock(g_provider_mutex);
        provider_copy = g_provider;
    }
    if (!provider_copy) {
        return;
    }

    float wvd0_main_tf[16]{};
    float base_main_tf[16]{};
    float base_fg_tf[16]{};
    uint8_t fg_enable = 0;
    if (!mem::safe_read(views_begin + engine::offsets::kWvdMainView + engine::offsets::kRvTransform,
                        wvd0_main_tf, sizeof(wvd0_main_tf)) ||
        !mem::safe_read(views_begin + engine::offsets::kWvdForegroundEnable, &fg_enable, sizeof(fg_enable))) {
        return;
    }

    hooks::CameraPatchMatch cam_match{};
    const bool matched_cam = hooks::match_camera_patch(wvd0_main_tf, cam_match);
    if (matched_cam) {
        std::memcpy(base_main_tf, cam_match.base_transform, sizeof(base_main_tf));
    } else {
        std::memcpy(base_main_tf, wvd0_main_tf, sizeof(base_main_tf));
    }

    xr::EyeRenderTargetPose eyes[2]{};
    float world_scale = 1.0f;
    float sbs_res_scale = 1.5f;
    if (!provider_copy(matched_cam ? &cam_match.aim : nullptr,
                       eyes[0], eyes[1], world_scale, sbs_res_scale) ||
        !eyes[0].valid || !eyes[1].valid) {
        return;
    }

    if (g_log_next_respawn.exchange(false, std::memory_order_relaxed)) {
        uint32_t ids[4]{};
        mem::safe_read(views_begin + engine::offsets::kWvdLocalPlayerId, &ids[0], sizeof(ids[0]));
        mem::safe_read(views_begin + engine::offsets::kWvdViewId1, &ids[1], sizeof(ids[1]));
        mem::safe_read(views_begin + engine::offsets::kWvdViewId2, &ids[2], sizeof(ids[2]));
        mem::safe_read(views_begin + engine::offsets::kWvdViewId3, &ids[3], sizeof(ids[3]));
        log::write("stereo_sbs_hook: post-respawn view match=%d(age=%u) fg=%u vp=%ux%u wvd_pos=(%.2f,%.2f,%.2f) base_pos=(%.2f,%.2f,%.2f) ids=(%u,%u,%u,%u)",
                   matched_cam ? 1 : 0,
                   matched_cam ? cam_match.age : 0u,
                   static_cast<unsigned>(fg_enable),
                   static_cast<unsigned>(vp.w), static_cast<unsigned>(vp.h),
                   wvd0_main_tf[12], wvd0_main_tf[13], wvd0_main_tf[14],
                   base_main_tf[12], base_main_tf[13], base_main_tf[14],
                   ids[0], ids[1], ids[2], ids[3]);
    }
    if (fg_enable != 0 &&
        !mem::safe_read(views_begin + engine::offsets::kWvdForegroundView + engine::offsets::kRvTransform,
                        base_fg_tf, sizeof(base_fg_tf))) {
        fg_enable = 0;
    } else if (fg_enable != 0) {
        bool matches_wvd0 = true;
        for (int k = 0; k < 16; ++k) {
            if (std::fabs(base_fg_tf[k] - wvd0_main_tf[k]) > 1e-3f) {
                matches_wvd0 = false;
                break;
            }
        }
        if (matches_wvd0) {
            std::memcpy(base_fg_tf, base_main_tf, sizeof(base_fg_tf));
        }
    }

    NativeEyeRenderTargets nrt{};
    {
        std::lock_guard<std::mutex> nlock(g_native_rt_mutex);
        nrt = g_native_rt;
    }
    const bool use_native_rt =
        nrt.active && nrt.rtv[0] != 0 && nrt.rtv[1] != 0 &&
        nrt.width >= 256 && nrt.height >= 256;

    if (!use_native_rt && engine::is_dec2026_build()) {
        static std::atomic<bool> logged_skip{false};
        if (!logged_skip.exchange(true, std::memory_order_relaxed)) {
            log::write("stereo_sbs_hook: native eye RT not ready on Dec 2026 build; skipping half-width fallback to prevent crash");
        }
        g_using_native_rt.store(false, std::memory_order_relaxed);
        return;
    }

    const uintptr_t wvd0 = views_begin;
    const uintptr_t wvd1 = views_begin + kWvdSize;
    auto copy_wvd = reinterpret_cast<WvdCopyFn>(engine::offsets::kWorldViewDescCopyFn);
    crash::Scope crash_patched(crash::Step::BuildViewsPatched);
    copy_wvd(wvd1, wvd0);
    *reinterpret_cast<uintptr_t*>(wrm + engine::offsets::kWrmViewsEnd) = views_begin + 2 * kWvdSize;

    const uint16_t eye_vp_w = use_native_rt
        ? static_cast<uint16_t>(nrt.width)
        : static_cast<uint16_t>((vp.w / 2u) & ~1u);
    const uint16_t eye_vp_h = use_native_rt
        ? static_cast<uint16_t>(nrt.height)
        : vp.h;
    const ViewportRect vp_eye[2] = {
        use_native_rt ? ViewportRect{0, 0, eye_vp_w, eye_vp_h}
                      : ViewportRect{vp.x, vp.y, eye_vp_w, eye_vp_h},
        use_native_rt ? ViewportRect{0, 0, eye_vp_w, eye_vp_h}
                      : ViewportRect{static_cast<uint16_t>(vp.x + eye_vp_w), vp.y,
                                     static_cast<uint16_t>(vp.w - eye_vp_w), eye_vp_h},
    };

    uint32_t eye_rw = eye_vp_w;
    uint32_t eye_rh = eye_vp_h;
    engine::compute_sbs_internal_size(eye_vp_w, eye_vp_h, sbs_res_scale, use_native_rt, eye_rw, eye_rh);

    const bool do_wp_sbs = g_weapon_6dof_enabled.load(std::memory_order_relaxed);
    xr::WeaponHandPose sbs_wp{};
    math::FirstPersonWeaponDelta sbs_wp_delta{};
    if (do_wp_sbs) {
        WeaponPoseProvider wp_cb;
        {
            std::lock_guard<std::mutex> pl(g_provider_mutex);
            wp_cb = g_weapon_provider;
        }
        float unused_ws = world_scale;
        if (wp_cb && wp_cb(matched_cam ? &cam_match.aim : nullptr, sbs_wp, unused_ws)) {
            // In StereoSBS the 1P weapon uses true ~95deg eye FOV instead of Frostbite's 55deg
            // flat-screen FOV; lower the chin-mounted 1P mesh down to chest level to match F8.
            sbs_wp_delta = weapon_delta_for(sbs_wp);
        }
    }

    float rig_tf[16]{};
    const int arm_sync = g_arm_sync.load(std::memory_order_relaxed);
    const bool have_rig = matched_cam && choose_rig_transform(arm_sync, cam_match, rig_tf);
    std::lock_guard<std::mutex> lock(g_state_mutex);
    for (int i = 0; i < 2; ++i) {
        const uintptr_t wvd = (i == 0) ? wvd0 : wvd1;
        write_wvd_target_and_rect(wvd, nrt.rtv[i], nrt.depth[i], vp_eye[i], eye_rw, eye_rh, use_native_rt);

        float patched_eye[16]{};
        patch_render_view(wvd + engine::offsets::kWvdMainView, base_main_tf, eyes[i], world_scale, patched_eye);
        patch_render_view(wvd + engine::offsets::kWvdCullView, base_main_tf, eyes[i], world_scale);

        if (g_has_prev_eye[i]) {
            patch_render_view(wvd + engine::offsets::kWvdPrevView, g_prev_base_tf[i], g_prev_eye[i], world_scale);
        } else {
            patch_render_view(wvd + engine::offsets::kWvdPrevView, base_main_tf, eyes[i], world_scale);
        }
        std::memcpy(g_prev_base_tf[i], base_main_tf, sizeof(base_main_tf));
        g_prev_eye[i] = eyes[i];
        g_has_prev_eye[i] = true;

        if (fg_enable != 0) {
            patch_render_view(wvd + engine::offsets::kWvdForegroundView, base_fg_tf, eyes[i], world_scale);
        }

        if (do_wp_sbs) {
            float fp_tf[16]{};
            math::compute_first_person_weapon_view_transform(
                base_main_tf, patched_eye, sbs_wp_delta, world_scale, fp_tf, have_rig ? rig_tf : nullptr);
            if (i == 0) {
                log_first_person_transform_once(wvd0, base_main_tf, fp_tf, sbs_wp_delta.apply_hand_6dof);
            }
            write_wvd_first_person_transform(wvd + engine::offsets::kWvdFirstPersonTransform, fp_tf);
            write_wvd_first_person_transform(wvd + engine::offsets::kWvdPrevFirstPersonTransform,
                                             g_has_prev_fp[i] ? g_prev_fp_tf[i] : fp_tf);
            std::memcpy(g_prev_fp_tf[i], fp_tf, sizeof(fp_tf));
            g_has_prev_fp[i] = true;
            if (i == 0) {
                g_weapon_6dof_hits.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }

    g_using_native_rt.store(use_native_rt, std::memory_order_relaxed);
    g_last_half_w = eye_vp_w;
    g_last_vp_h = eye_vp_h;
    g_last_rw = eye_rw;
    g_last_rh = eye_rh;
    g_sbs_hits.fetch_add(1, std::memory_order_relaxed);
}

}  // namespace

void set_arm_sync(int mode) { g_arm_sync.store(std::clamp(mode, 0, 3), std::memory_order_relaxed); }

bool choose_rig_transform(int mode, const hooks::CameraPatchMatch& cam, float out[16]) {
    if (mode == 3) {
        std::memcpy(out, cam.previous_transform, sizeof(cam.previous_transform));
    } else if (mode == 1 || mode == 2) {
        if (cam.trail.count < mode) return false;
        const AimRecord& r = cam.trail.records[mode - 1];
        math::turn_transform_to(cam.base_transform, 3.14159265f - r.game_yaw, r.game_pitch, out);
    } else {
        return false;
    }
    // A large gap is a respawn, a cut or a camera that isn't the soldier's.
    const float* b = cam.base_transform;
    const float along = b[8] * out[8] + b[9] * out[9] + b[10] * out[10];
    const float up = b[4] * out[4] + b[5] * out[5] + b[6] * out[6];
    const float moved = std::hypot(b[12] - out[12], b[13] - out[13], b[14] - out[14]);
    return along > 0.94f && up > 0.94f && moved < 0.6f;
}

math::FirstPersonWeaponDelta weapon_delta_for(const xr::WeaponHandPose& pose) {
    math::FirstPersonWeaponDelta d = make_weapon_delta(pose);
    d.base_y_offset = std::clamp(g_weapon_y_offset.load(std::memory_order_relaxed), -0.40f, 0.20f);
    d.base_z_offset = -0.04f;
    return d;
}

bool install_stereo_sbs_hook(StereoPairProvider provider) {
    if (g_installed) {
        return true;
    }

    {
        std::lock_guard<std::mutex> lock(g_provider_mutex);
        g_provider = std::move(provider);
    }

    const auto mod = mem::get_main_module_info();
    if (!engine::is_supported_build()) {
        log::write("stereo_sbs_hook: skipped (unsupported build ts=0x%08X)", mod.timestamp);
        return false;
    }

    constexpr uint8_t kExpectedPrologue[19] = {
        0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57,
        0x48, 0x8D, 0xAC, 0x24, 0x80, 0x68, 0xFF, 0xFF
    };
    if (!engine::code_matches(engine::offsets::kBuildWorldViewsFn, kExpectedPrologue, sizeof(kExpectedPrologue),
                              "40 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 80 68 FF FF B8 80 98 00 00")) {
        log::write("stereo_sbs_hook: prologue mismatch at 0x%llX",
                   static_cast<unsigned long long>(engine::offsets::kBuildWorldViewsFn));
        return false;
    }

    g_build_views_target = reinterpret_cast<void*>(engine::offsets::kBuildWorldViewsFn);
    if (MH_CreateHook(g_build_views_target, reinterpret_cast<void*>(&detour_build_world_views),
                      reinterpret_cast<void**>(&g_orig_build_world_views)) != MH_OK ||
        MH_EnableHook(g_build_views_target) != MH_OK) {
        log::write("stereo_sbs_hook: MinHook failed at %p", g_build_views_target);
        return false;
    }

    g_installed = true;
    log::write("stereo_sbs_hook: installed buildWorldViews hook at %p", g_build_views_target);

    constexpr uint8_t kExpectedFpPrologue[24] = {
        0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89,
        0x74, 0x24, 0x18, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57
    };
    if (engine::code_matches(engine::offsets::kSetupFirstPersonRenderViewFn, kExpectedFpPrologue, sizeof(kExpectedFpPrologue),
                             "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 54 41 55 41 56 41 57 48 81 EC 80 00 00 00")) {
        g_setup_fp_rv_target = reinterpret_cast<void*>(engine::offsets::kSetupFirstPersonRenderViewFn);
        if (MH_CreateHook(g_setup_fp_rv_target, reinterpret_cast<void*>(&detour_setup_first_person_rv),
                          reinterpret_cast<void**>(&g_orig_setup_fp_rv)) == MH_OK &&
            MH_EnableHook(g_setup_fp_rv_target) == MH_OK) {
            log::write("stereo_sbs_hook: installed setupFirstPersonRenderView hook at %p", g_setup_fp_rv_target);
        } else {
            g_setup_fp_rv_target = nullptr;
            log::write("stereo_sbs_hook: warning: MinHook failed for setupFirstPersonRenderView");
        }
    } else {
        log::write("stereo_sbs_hook: warning: prologue mismatch at setupFirstPersonRenderView 0x%llX",
                   static_cast<unsigned long long>(engine::offsets::kSetupFirstPersonRenderViewFn));
    }
    return true;
}

void remove_stereo_sbs_hook() {
    if (!g_installed) {
        return;
    }
    if (g_setup_fp_rv_target) {
        MH_DisableHook(g_setup_fp_rv_target);
        MH_RemoveHook(g_setup_fp_rv_target);
        g_setup_fp_rv_target = nullptr;
    }
    if (g_build_views_target) {
        MH_DisableHook(g_build_views_target);
        MH_RemoveHook(g_build_views_target);
        g_build_views_target = nullptr;
    }
    g_installed = false;
}

void set_weapon_6dof_provider(WeaponPoseProvider provider) {
    std::lock_guard<std::mutex> lock(g_provider_mutex);
    g_weapon_provider = std::move(provider);
}

void set_weapon_6dof_enabled(bool enabled) {
    const bool prev = g_weapon_6dof_enabled.exchange(enabled, std::memory_order_relaxed);
    if (prev != enabled) {
        std::lock_guard<std::mutex> lock(g_state_mutex);
        g_has_prev_fp[0] = false;
        g_has_prev_fp[1] = false;
    }
    log::write("stereo_sbs_hook: vr_weapon_6dof -> %d", enabled ? 1 : 0);
}

void set_weapon_y_offset(float y_offset_m) {
    const float clamped = std::clamp(y_offset_m, -0.40f, 0.20f);
    g_weapon_y_offset.store(clamped, std::memory_order_relaxed);
    log::write("stereo_sbs_hook: vr_weapon_y_offset -> %.3fm", clamped);
}

void set_world_view_mode(WorldViewMode mode) {
    const int next_v = static_cast<int>(mode);
    const int prev_v = g_wv_mode.exchange(next_v, std::memory_order_relaxed);
    if (mode == WorldViewMode::Off || next_v != prev_v) {
        g_using_native_rt.store(false, std::memory_order_relaxed);
    }
    if (next_v != prev_v) {
        std::lock_guard<std::mutex> lock(g_state_mutex);
        g_has_prev_eye[0] = false;
        g_has_prev_eye[1] = false;
        g_has_prev_fp[0] = false;
        g_has_prev_fp[1] = false;
    }
}

void set_stereo_sbs_active(bool active) {
    set_world_view_mode(active ? WorldViewMode::StereoSBS : WorldViewMode::Off);
}

void notify_sbs_respawn() {
    g_log_next_respawn.store(true, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(g_state_mutex);
    g_has_prev_eye[0] = false;
    g_has_prev_eye[1] = false;
    g_has_prev_fp[0] = false;
    g_has_prev_fp[1] = false;
}

void set_native_eye_render_targets(const NativeEyeRenderTargets& rt) {
    std::lock_guard<std::mutex> lock(g_native_rt_mutex);
    g_native_rt = rt;
    if (!rt.active) {
        g_using_native_rt.store(false, std::memory_order_relaxed);
    }
}

bool is_using_native_eye_rt() {
    return g_using_native_rt.load(std::memory_order_relaxed);
}

bool is_foreground_enabled() {
    return g_last_fg_enable.load(std::memory_order_relaxed);
}

uint64_t get_stereo_sbs_hits() {
    return g_sbs_hits.load(std::memory_order_relaxed);
}

uint64_t get_weapon_6dof_hits() {
    return g_weapon_6dof_hits.load(std::memory_order_relaxed);
}

std::string format_sbs_status() {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    const CameraMatchStats ms = get_camera_match_stats();
    char buf[352]{};
    std::snprintf(buf, sizeof(buf),
                  "wv_mode=%d native_rt=%d fg=%d fp6dof=%d(%llu) fp_fov_fix=%llu calls=%llu hits=%llu cam_match=%llu(aged=%llu) miss=%llu eye_vp=%ux%u internal=%ux%u",
                  g_wv_mode.load(std::memory_order_relaxed),
                  g_using_native_rt.load(std::memory_order_relaxed) ? 1 : 0,
                  g_last_fg_enable.load(std::memory_order_relaxed) ? 1 : 0,
                  g_weapon_6dof_enabled.load(std::memory_order_relaxed) ? 1 : 0,
                  static_cast<unsigned long long>(g_weapon_6dof_hits.load(std::memory_order_relaxed)),
                  static_cast<unsigned long long>(g_fp_fov_fixes.load(std::memory_order_relaxed)),
                  static_cast<unsigned long long>(g_total_calls.load(std::memory_order_relaxed)),
                  static_cast<unsigned long long>(g_sbs_hits.load(std::memory_order_relaxed)),
                  static_cast<unsigned long long>(ms.hits),
                  static_cast<unsigned long long>(ms.aged_hits),
                  static_cast<unsigned long long>(ms.misses),
                  g_last_half_w, g_last_vp_h, g_last_rw, g_last_rh);
    return buf;
}

}  // namespace swbfvr::hooks
