#include "hooks/camera_hook.hpp"

#include "common/crash.hpp"
#include "common/log.hpp"
#include "common/math.hpp"
#include "common/mem.hpp"
#include "engine/frostbite.hpp"
#include "hooks/aim_hook.hpp"

#include <MinHook.h>
#include <windows.h>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <sstream>

namespace swbfvr::hooks {

namespace {

using RenderViewUpdateFn = void (*)(uintptr_t rv, uint32_t mask);

RenderViewUpdateFn g_orig_rv_update = nullptr;
void* g_rv_target = nullptr;
bool g_installed = false;

std::mutex g_provider_mutex;
CameraPoseProvider g_provider;
std::atomic<bool> g_override_active{false};
std::atomic<uint64_t> g_total_calls{0};
std::atomic<uint64_t> g_main_hits{0};
std::atomic<uint64_t> g_eye0_hits{0};
std::atomic<uint64_t> g_eye1_hits{0};
std::atomic<uint64_t> g_asym_frustum_fixes{0};
std::atomic<bool> g_logged_asym_frustum{false};

std::mutex g_trace_mutex;
std::array<uintptr_t, 16> g_recent_rvs{};
size_t g_recent_count = 0;
int g_last_eye = 0;
float g_last_pos[3]{};
float g_last_sx = 0.0f;
float g_last_sy = 0.0f;
float g_last_ox = 0.0f;
float g_last_oy = 0.0f;

struct CameraPatchEntry {
    float base_game_tf[16]{};
    float previous_tf[16]{};
    AimTrail trail{};
    float patched_out[16]{};
    xr::HeadAimTracking aim{};
    uint64_t timestamp_ms = 0;
    bool valid = false;
};

constexpr size_t kPatchRingSize = 16;

std::mutex g_patch_mutex;
bool g_has_patched = false;
uintptr_t g_last_patched_rv = 0;
float g_base_game_transform[16]{};
float g_last_patched_out[16]{};
std::array<CameraPatchEntry, kPatchRingSize> g_patch_ring{};
size_t g_patch_ring_head = 0;
size_t g_patch_ring_count = 0;
std::atomic<uint64_t> g_match_hits{0};
std::atomic<uint64_t> g_match_aged_hits{0};
std::atomic<uint64_t> g_match_misses{0};

void push_patch_ring_locked(const float base_tf[16],
                            const float patched_tf[16],
                            const xr::HeadAimTracking& aim,
                            const AimTrail& trail,
                            uint64_t now_ms,
                            bool update_latest_in_place) {
    const bool can_update_in_place =
        update_latest_in_place && g_patch_ring_count > 0 &&
        std::memcmp(patched_tf, g_patch_ring[g_patch_ring_head].patched_out, sizeof(g_last_patched_out)) == 0;
    if (can_update_in_place) {
        auto& entry = g_patch_ring[g_patch_ring_head];
        std::memcpy(entry.base_game_tf, base_tf, sizeof(entry.base_game_tf));
        std::memcpy(entry.patched_out, patched_tf, sizeof(entry.patched_out));
        entry.aim = aim;
        entry.timestamp_ms = now_ms;
        entry.valid = true;
    } else {
        if (g_patch_ring_count > 0) {
            g_patch_ring_head = (g_patch_ring_head + 1u) % kPatchRingSize;
        } else {
            g_patch_ring_head = 0;
        }
        auto& entry = g_patch_ring[g_patch_ring_head];
        std::memcpy(entry.previous_tf, g_patch_ring_count > 0 ? g_base_game_transform : base_tf, sizeof(entry.previous_tf));
        entry.trail = trail;
        std::memcpy(entry.base_game_tf, base_tf, sizeof(entry.base_game_tf));
        std::memcpy(entry.patched_out, patched_tf, sizeof(entry.patched_out));
        entry.aim = aim;
        entry.timestamp_ms = now_ms;
        entry.valid = true;
        if (g_patch_ring_count < kPatchRingSize) {
            ++g_patch_ring_count;
        }
    }
    std::memcpy(g_base_game_transform, base_tf, sizeof(g_base_game_transform));
    std::memcpy(g_last_patched_out, patched_tf, sizeof(g_last_patched_out));
    g_has_patched = true;
}

void record_rv(uintptr_t rv) {
    std::lock_guard<std::mutex> lock(g_trace_mutex);
    for (size_t i = 0; i < g_recent_count; ++i) {
        if (g_recent_rvs[i] == rv) return;
    }
    if (g_recent_count < g_recent_rvs.size()) {
        g_recent_rvs[g_recent_count++] = rv;
    }
}

void invoke_rv_update_with_asym_frustum(uintptr_t rv, uint32_t mask) {
    if (rv == 0) {
        return;
    }
    RenderViewUpdateFn orig_fn = g_orig_rv_update
        ? g_orig_rv_update
        : reinterpret_cast<RenderViewUpdateFn>(engine::offsets::kRenderViewUpdateFn);

    uint32_t dirty = 0;
    uint32_t proj_mode = 1;
    uint8_t inf_far = 0;
    uint8_t rev_z = 0;
    float near_p = 0.0f;
    float far_p = 0.0f;
    float vp_off[2]{};

    const bool apply_asym_fix =
        ((mask & 0x8u) != 0) &&
        mem::safe_read(rv + engine::offsets::kRvDirtyFlags, &dirty, sizeof(dirty)) &&
        ((dirty & 0x8u) != 0) &&
        mem::safe_read(rv + engine::offsets::kRvProjectionMode, &proj_mode, sizeof(proj_mode)) &&
        (proj_mode == 0) &&
        mem::safe_read(rv + engine::offsets::kRvInfiniteFarPlane, &inf_far, sizeof(inf_far)) &&
        (inf_far != 0) &&
        mem::safe_read(rv + engine::offsets::kRvReversedZ, &rev_z, sizeof(rev_z)) &&
        mem::safe_read(rv + engine::offsets::kRvNearPlane, &near_p, sizeof(near_p)) &&
        mem::safe_read(rv + engine::offsets::kRvFarPlane, &far_p, sizeof(far_p)) &&
        std::isfinite(near_p) && std::isfinite(far_p) && near_p > 0.0f && far_p > near_p * 2.0f &&
        mem::safe_read(rv + engine::offsets::kRvViewportOffset, vp_off, sizeof(vp_off)) &&
        (std::fabs(vp_off[0]) > 1e-5f || std::fabs(vp_off[1]) > 1e-5f);

    if (!apply_asym_fix) {
        orig_fn(rv, mask);
        return;
    }

    // Run projection/viewProj/fovScale updates with the real infinite-far state first and ensure
    // dirty bit 0x1 is cleared so the finite asymmetric frustum pass doesn't overwrite proj matrices.
    const uint32_t pre_mask = (mask & ~0x8u) | (dirty & 0x1u);
    if (pre_mask != 0) {
        orig_fn(rv, pre_mask);
    }

    const uint8_t zero = 0u;
    const uint8_t one = 1u;
    std::memcpy(reinterpret_cast<void*>(rv + engine::offsets::kRvInfiniteFarPlane), &zero, sizeof(zero));
    std::memcpy(reinterpret_cast<void*>(rv + engine::offsets::kRvReversedZ), &one, sizeof(one));
    orig_fn(rv, 0x8u);
    std::memcpy(reinterpret_cast<void*>(rv + engine::offsets::kRvInfiniteFarPlane), &inf_far, sizeof(inf_far));
    std::memcpy(reinterpret_cast<void*>(rv + engine::offsets::kRvReversedZ), &rev_z, sizeof(rev_z));

    g_asym_frustum_fixes.fetch_add(1, std::memory_order_relaxed);
    if (!g_logged_asym_frustum.exchange(true, std::memory_order_relaxed)) {
        log::write("camera_hook: asymmetric frustum fix active (inf_far=%u rev_z=%u near=%.3f far=%.1f off=(%.4f,%.4f))",
                   static_cast<unsigned>(inf_far), static_cast<unsigned>(rev_z),
                   near_p, far_p, vp_off[0], vp_off[1]);
    }
}

void detour_rv_update(uintptr_t rv, uint32_t mask) {
    g_total_calls.fetch_add(1, std::memory_order_relaxed);
    record_rv(rv);

    if (!g_override_active.load(std::memory_order_relaxed) || rv == 0) {
        g_orig_rv_update(rv, mask);
        return;
    }

    const uintptr_t main_rv = engine::get_render_view_fast();
    if (main_rv == 0 || rv != main_rv) {
        invoke_rv_update_with_asym_frustum(rv, mask);
        return;
    }

    crash::Scope crash_scope(crash::Step::RvUpdateMain);
    float cur_tf[16]{};
    if (!mem::safe_read(rv + engine::offsets::kRvTransform, cur_tf, sizeof(cur_tf))) {
        g_orig_rv_update(rv, mask);
        return;
    }

    float game_transform[16]{};
    bool is_repeat = false;
    {
        std::lock_guard<std::mutex> lock(g_patch_mutex);
        is_repeat = (g_has_patched && g_last_patched_rv == rv &&
                     std::memcmp(cur_tf, g_last_patched_out, sizeof(cur_tf)) == 0);
        if (is_repeat) {
            std::memcpy(game_transform, g_base_game_transform, sizeof(game_transform));
        } else {
            std::memcpy(game_transform, cur_tf, sizeof(game_transform));
        }
    }

    xr::EyeRenderTargetPose eye{};
    xr::HeadAimTracking aim_at_patch{};
    float world_scale = 1.0f;
    int eye_idx = 0;
    bool have_pose = false;
    {
        std::lock_guard<std::mutex> lock(g_provider_mutex);
        if (g_provider) {
            CameraAimScope aim_scope(game_transform);
            have_pose = g_provider(!is_repeat, eye_idx, eye, world_scale, aim_at_patch);
        }
    }
    if (!have_pose || !eye.valid) {
        g_orig_rv_update(rv, mask);
        return;
    }

    const uint64_t hit_count = g_main_hits.fetch_add(1, std::memory_order_relaxed) + 1;
    if (eye_idx == 0) {
        g_eye0_hits.fetch_add(1, std::memory_order_relaxed);
    } else {
        g_eye1_hits.fetch_add(1, std::memory_order_relaxed);
    }

    const AimTrail trail = latest_aim_trail();
    float patched[16]{};
    math::compose_vr_camera_transform(game_transform, eye.rel_pos, eye.rel_orient, world_scale, patched);
    {
        std::lock_guard<std::mutex> lock(g_patch_mutex);
        g_last_patched_rv = rv;
        push_patch_ring_locked(game_transform, patched, aim_at_patch, trail, GetTickCount64(), is_repeat);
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

    invoke_rv_update_with_asym_frustum(rv, mask | 0xFu);

    math::Mat4 actual_proj{};
    const bool have_proj = mem::safe_read(
        rv + engine::offsets::kRvProjectionMatrix, actual_proj.m.data(), sizeof(actual_proj.m));

    if (hit_count > 0) {
        std::lock_guard<std::mutex> lock(g_trace_mutex);
        g_last_eye = eye_idx;
        g_last_pos[0] = patched[12];
        g_last_pos[1] = patched[13];
        g_last_pos[2] = patched[14];
        if (have_proj) {
            g_last_sx = actual_proj.m[0];
            g_last_sy = actual_proj.m[5];
            g_last_ox = actual_proj.m[8];
            g_last_oy = actual_proj.m[9];
        }
    }
}

}  // namespace

bool install_camera_hook(CameraPoseProvider provider) {
    if (g_installed) {
        return true;
    }

    {
        std::lock_guard<std::mutex> lock(g_provider_mutex);
        g_provider = std::move(provider);
    }

    const auto mod = mem::get_main_module_info();
    if (!engine::is_supported_build()) {
        log::write("camera_hook: skipped (unsupported build ts=0x%08X)", mod.timestamp);
        return false;
    }

    constexpr uint8_t kExpectedPrologue[17] = {
        0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20,
        0x89, 0xD0, 0x89, 0xD7, 0x48, 0x89, 0xCB
    };
    if (!engine::code_matches(engine::offsets::kRenderViewUpdateFn, kExpectedPrologue, sizeof(kExpectedPrologue),
                              "48 89 5C 24 08 57 48 83 EC 20 8B C2 8B FA 48 8B D9 23 81 30 01 00 00")) {
        log::write("camera_hook: prologue mismatch at 0x%llX",
                   static_cast<unsigned long long>(engine::offsets::kRenderViewUpdateFn));
        return false;
    }

    g_rv_target = reinterpret_cast<void*>(engine::offsets::kRenderViewUpdateFn);
    if (MH_CreateHook(g_rv_target, reinterpret_cast<void*>(&detour_rv_update),
                      reinterpret_cast<void**>(&g_orig_rv_update)) != MH_OK ||
        MH_EnableHook(g_rv_target) != MH_OK) {
        log::write("camera_hook: MinHook failed at %p", g_rv_target);
        return false;
    }

    g_installed = true;
    log::write("camera_hook: installed RenderView::update hook at %p", g_rv_target);
    return true;
}

void remove_camera_hook() {
    if (!g_installed) return;
    if (g_rv_target) {
        MH_DisableHook(g_rv_target);
        MH_RemoveHook(g_rv_target);
    }
    g_installed = false;
}

void set_camera_override_active(bool active) {
    g_override_active.store(active, std::memory_order_relaxed);
    if (!active) {
        reset_camera_patch_history();
    }
}

void call_original_rv_update(uintptr_t rv, uint32_t mask) {
    invoke_rv_update_with_asym_frustum(rv, mask);
}

void record_camera_patch(const float base_tf[16],
                         const float patched_tf[16],
                         const xr::HeadAimTracking& aim,
                         uint64_t now_ms) {
    if (!base_tf || !patched_tf) return;
    const uint64_t ts = (now_ms != 0) ? now_ms : GetTickCount64();
    std::lock_guard<std::mutex> lock(g_patch_mutex);
    push_patch_ring_locked(base_tf, patched_tf, aim, AimTrail{}, ts, false);
}

void reset_camera_patch_history() {
    std::lock_guard<std::mutex> lock(g_patch_mutex);
    g_has_patched = false;
    g_last_patched_rv = 0;
    g_patch_ring_head = 0;
    g_patch_ring_count = 0;
    for (auto& e : g_patch_ring) {
        e = CameraPatchEntry{};
    }
    g_match_hits.store(0, std::memory_order_relaxed);
    g_match_aged_hits.store(0, std::memory_order_relaxed);
    g_match_misses.store(0, std::memory_order_relaxed);
}

bool get_base_game_transform(float out_tf[16]) {
    if (!out_tf) return false;
    std::lock_guard<std::mutex> lock(g_patch_mutex);
    if (!g_has_patched) return false;
    std::memcpy(out_tf, g_base_game_transform, sizeof(g_base_game_transform));
    return true;
}

bool match_camera_patch(const float cur_tf[16],
                        CameraPatchMatch& out_match,
                        uint64_t now_ms) {
    if (!cur_tf) return false;
    const uint64_t now = (now_ms != 0) ? now_ms : GetTickCount64();

    std::lock_guard<std::mutex> lock(g_patch_mutex);
    if (g_patch_ring_count == 0) {
        g_match_misses.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    bool found = false;
    size_t best_slot = 0;
    uint32_t best_age = 0;
    float best_diff = 1e9f;

    for (size_t age = 0; age < g_patch_ring_count; ++age) {
        const size_t slot = (g_patch_ring_head + kPatchRingSize - age) % kPatchRingSize;
        const auto& entry = g_patch_ring[slot];
        if (!entry.valid || now < entry.timestamp_ms || (now - entry.timestamp_ms) > 500ull) {
            continue;
        }
        float max_diff = 0.0f;
        for (int i = 0; i < 16; ++i) {
            const float d = std::fabs(cur_tf[i] - entry.patched_out[i]);
            if (d > max_diff) {
                max_diff = d;
            }
        }
        if (max_diff == 0.0f) {
            found = true;
            best_slot = slot;
            best_age = static_cast<uint32_t>(age);
            best_diff = 0.0f;
            break;
        }
        if (max_diff < best_diff) {
            found = true;
            best_slot = slot;
            best_age = static_cast<uint32_t>(age);
            best_diff = max_diff;
        }
    }

    if (!found || best_diff > 1e-2f) {
        g_match_misses.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    const auto& winner = g_patch_ring[best_slot];
    std::memcpy(out_match.base_transform, winner.base_game_tf, sizeof(out_match.base_transform));
    std::memcpy(out_match.previous_transform, winner.previous_tf, sizeof(out_match.previous_transform));
    out_match.trail = winner.trail;
    out_match.aim = winner.aim;
    out_match.age = best_age;
    g_match_hits.fetch_add(1, std::memory_order_relaxed);
    if (best_age > 0) {
        g_match_aged_hits.fetch_add(1, std::memory_order_relaxed);
    }
    return true;
}

bool get_base_game_transform_if_matching(const float cur_tf[16], float out_tf[16]) {
    if (!cur_tf || !out_tf) return false;
    CameraPatchMatch m{};
    if (!match_camera_patch(cur_tf, m)) {
        return false;
    }
    std::memcpy(out_tf, m.base_transform, sizeof(m.base_transform));
    return true;
}

CameraMatchStats get_camera_match_stats() {
    CameraMatchStats s{};
    s.hits = g_match_hits.load(std::memory_order_relaxed);
    s.aged_hits = g_match_aged_hits.load(std::memory_order_relaxed);
    s.misses = g_match_misses.load(std::memory_order_relaxed);
    return s;
}

uint64_t get_camera_hook_hits() {
    return g_main_hits.load(std::memory_order_relaxed);
}

std::string format_rv_trace() {
    std::lock_guard<std::mutex> lock(g_trace_mutex);
    const uint64_t hits = g_main_hits.load(std::memory_order_relaxed);
    std::ostringstream o;
    o << "rv_calls=" << g_total_calls.load(std::memory_order_relaxed)
      << " main_hits=" << hits
      << " eye0=" << g_eye0_hits.load(std::memory_order_relaxed)
      << " eye1=" << g_eye1_hits.load(std::memory_order_relaxed)
      << " asym_frust=" << g_asym_frustum_fixes.load(std::memory_order_relaxed)
      << " override=" << (g_override_active.load(std::memory_order_relaxed) ? 1 : 0)
      << " main_rv=0x" << std::hex << engine::get_render_view_fast()
      << " seen(" << std::dec << g_recent_count << ")=[";
    for (size_t i = 0; i < g_recent_count; ++i) {
        if (i > 0) o << ",";
        o << "0x" << std::hex << g_recent_rvs[i];
    }
    o << "]" << std::dec;
    if (hits > 0) {
        char buf[160]{};
        std::snprintf(buf, sizeof(buf),
                      " last=(eye=%d pos=%.2f,%.2f,%.2f sx=%.3f sy=%.3f ox=%.3f oy=%.3f)",
                      g_last_eye, g_last_pos[0], g_last_pos[1], g_last_pos[2],
                      g_last_sx, g_last_sy, g_last_ox, g_last_oy);
        o << buf;
    }
    return o.str();
}

}  // namespace swbfvr::hooks
