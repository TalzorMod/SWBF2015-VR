#include "hooks/sky_hook.hpp"

#include "common/crash.hpp"
#include "common/log.hpp"
#include "common/math.hpp"
#include "common/mem.hpp"
#include "engine/frostbite.hpp"

#include <MinHook.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace swbfvr::hooks {

namespace {

using BuildSkyQuadFn = void (*)(uintptr_t a1, uintptr_t frustum, uintptr_t a3, uintptr_t rv, float* out_verts);
using AerialPerspFn = void (*)(uintptr_t self, uintptr_t ctx, uintptr_t a3, uintptr_t a4, uintptr_t a5, float a6, uintptr_t frustum);
using ScreenQuadEyeVecFn = void (*)(uintptr_t screen_renderer, uintptr_t frustum);
using SetComputeShaderFn = void (*)(uintptr_t ctx, uint32_t shader_hash, uint32_t variant);
using DrawImmediateQuadFn = void (*)(uintptr_t ctx, uintptr_t draw_desc);

BuildSkyQuadFn g_orig_build_sky_quad = nullptr;
AerialPerspFn g_orig_aerial_persp = nullptr;
ScreenQuadEyeVecFn g_orig_screen_quad_eye_vec = nullptr;
SetComputeShaderFn g_orig_set_compute_shader = nullptr;
DrawImmediateQuadFn g_orig_draw_immediate_quad = nullptr;

void* g_sky_quad_target = nullptr;
void* g_aerial_target = nullptr;
void* g_eyevec_target = nullptr;
void* g_cs_target = nullptr;
void* g_draw_quad_target = nullptr;

bool g_sky_quad_installed = false;
bool g_aerial_installed = false;
bool g_eyevec_installed = false;
std::atomic<bool> g_cs_hook_attempted{false};
std::atomic<bool> g_cs_hook_installed{false};
std::atomic<bool> g_draw_quad_hook_attempted{false};
std::atomic<bool> g_draw_quad_hook_installed{false};
std::mutex g_vtable_hook_mutex;

uintptr_t g_mod_base = 0;
uintptr_t g_mod_end = 0;

std::atomic<bool> g_active{false};

std::atomic<uint64_t> g_sky_quad_calls{0};
std::atomic<uint64_t> g_sky_quad_fixes{0};
std::atomic<uint64_t> g_aerial_calls{0};
std::atomic<uint64_t> g_aerial_fixes{0};
std::atomic<uint64_t> g_eyevec_calls{0};
std::atomic<uint64_t> g_eyevec_fixes{0};

std::atomic<bool> g_logged_sky_quad{false};
std::atomic<bool> g_logged_aerial{false};
std::atomic<bool> g_logged_eyevec{false};

struct AerialFixScope {
    uintptr_t self = 0;
    uintptr_t ctx = 0;
    uintptr_t frustum = 0;
    bool active = false;
};

struct EyeVecScope {
    uintptr_t ctx = 0;
    uintptr_t frustum = 0;
    bool active = false;
};

thread_local AerialFixScope tl_aerial_ctx{};
thread_local EyeVecScope tl_eyevec_ctx{};

template <typename T>
struct ScopeActiveReset {
    T& scope;
    ~ScopeActiveReset() { scope.active = false; }
};

void write_vec3(void* dst, const math::Vec3& v) {
    const float xyz[3] = {v.x, v.y, v.z};
    std::memcpy(dst, xyz, sizeof(xyz));
}

bool read_asymmetric_projective_rays(uintptr_t frustum,
                                     math::Vec3& out_bl,
                                     math::Vec3& out_br,
                                     math::Vec3& out_tr,
                                     math::Vec3& out_tl,
                                     float& out_ratio) {
    if (frustum == 0) {
        return false;
    }
    float corners[32]{};
    if (!mem::safe_read(frustum + engine::offsets::kFrustumCornersOffset, corners, sizeof(corners))) {
        return false;
    }
    if (!math::compute_projective_frustum_corner_rays(
            corners, out_bl, out_br, out_tr, out_tl, &out_ratio)) {
        return false;
    }
    return out_ratio > 1.001f;
}

template <typename FnPtr>
bool ensure_ctx_vtable_hook(uintptr_t ctx,
                            size_t vtable_offset,
                            std::atomic<bool>& attempted_flag,
                            std::atomic<bool>& installed_flag,
                            void*& out_target,
                            void* detour_fn,
                            FnPtr& out_orig,
                            const char* label) {
    if (installed_flag.load(std::memory_order_acquire)) {
        return true;
    }
    if (attempted_flag.load(std::memory_order_acquire)) {
        return false;
    }

    std::lock_guard<std::mutex> lock(g_vtable_hook_mutex);
    if (installed_flag.load(std::memory_order_relaxed)) {
        return true;
    }
    if (attempted_flag.exchange(true, std::memory_order_relaxed)) {
        return false;
    }

    uintptr_t vtable = 0;
    uintptr_t fn_addr = 0;
    if (!mem::safe_read(ctx, &vtable, sizeof(vtable)) || vtable == 0 ||
        !mem::safe_read(vtable + vtable_offset, &fn_addr, sizeof(fn_addr)) ||
        fn_addr < g_mod_base || fn_addr >= g_mod_end) {
        log::write("sky_hook: %s vtable resolve failed (ctx=0x%llX vtbl=0x%llX fn=0x%llX)",
                   label,
                   static_cast<unsigned long long>(ctx),
                   static_cast<unsigned long long>(vtable),
                   static_cast<unsigned long long>(fn_addr));
        return false;
    }

    crash::Scope crash_scope(crash::Step::VtableHook);
    {
        std::string bytes = mem::hex_peek(fn_addr, 32);
        for (char& ch : bytes) if (ch == '\n') ch = ' ';
        log::write("sky_hook: hooking %s at 0x%llX: %s", label, static_cast<unsigned long long>(fn_addr), bytes.c_str());
    }
    void* target = reinterpret_cast<void*>(fn_addr);
    if (MH_CreateHook(target, detour_fn, reinterpret_cast<void**>(&out_orig)) != MH_OK ||
        MH_EnableHook(target) != MH_OK) {
        log::write("sky_hook: MinHook failed for %s at %p", label, target);
        return false;
    }

    out_target = target;
    installed_flag.store(true, std::memory_order_release);
    log::write("sky_hook: hooked %s at %p", label, target);
    return true;
}

template <size_t N>
bool install_static_hook(uintptr_t addr,
                         const uint8_t (&expected_prologue)[N],
                         const char* expected_dec2026,
                         void* detour_fn,
                         void*& out_target,
                         void** out_orig,
                         bool& out_installed,
                         const char* label) {
    if (!engine::code_matches(addr, expected_prologue, N, expected_dec2026)) {
        log::write("sky_hook: prologue mismatch for %s at 0x%llX",
                   label, static_cast<unsigned long long>(addr));
        return false;
    }

    void* target = reinterpret_cast<void*>(addr);
    if (MH_CreateHook(target, detour_fn, out_orig) != MH_OK ||
        MH_EnableHook(target) != MH_OK) {
        log::write("sky_hook: MinHook failed for %s at %p", label, target);
        return false;
    }

    out_target = target;
    out_installed = true;
    log::write("sky_hook: installed %s hook at %p", label, target);
    return true;
}

void remove_one_hook(void*& target, bool& installed) {
    if (!installed || !target) {
        return;
    }
    MH_DisableHook(target);
    MH_RemoveHook(target);
    target = nullptr;
    installed = false;
}

void detour_build_sky_quad(uintptr_t a1, uintptr_t frustum, uintptr_t a3, uintptr_t rv, float* out_verts) {
    crash::Scope crash_scope(crash::Step::SkyQuad);
    g_orig_build_sky_quad(a1, frustum, a3, rv, out_verts);
    g_sky_quad_calls.fetch_add(1, std::memory_order_relaxed);

    if (!g_active.load(std::memory_order_relaxed) || frustum == 0 || out_verts == nullptr) {
        return;
    }

    math::Vec3 bl{}, br{}, tr{}, tl{};
    float ratio = 1.0f;
    if (!read_asymmetric_projective_rays(frustum, bl, br, tr, tl, ratio)) {
        return;
    }

    // 6-float vertex stride [x, y, z, rx, ry, rz] for vertices BL, BR, TR, TL, BL, TR.
    write_vec3(out_verts + 0 * 6 + 3, bl);
    write_vec3(out_verts + 1 * 6 + 3, br);
    write_vec3(out_verts + 2 * 6 + 3, tr);
    write_vec3(out_verts + 3 * 6 + 3, tl);
    write_vec3(out_verts + 4 * 6 + 3, bl);
    write_vec3(out_verts + 5 * 6 + 3, tr);

    g_sky_quad_fixes.fetch_add(1, std::memory_order_relaxed);
    if (!g_logged_sky_quad.exchange(true, std::memory_order_relaxed)) {
        log::write("sky_hook: projective SkyQuad active (ratio=%.3f)", ratio);
    }
}

void detour_set_compute_shader(uintptr_t ctx, uint32_t shader_hash, uint32_t variant) {
    if (tl_aerial_ctx.active &&
        tl_aerial_ctx.ctx == ctx &&
        shader_hash == engine::offsets::kAerialPerspShaderHash) {
        crash::Scope crash_scope(crash::Step::SetComputeShader);
        tl_aerial_ctx.active = false;
        const uintptr_t self = tl_aerial_ctx.self;
        math::Vec3 bl{}, br{}, tr{}, tl{};
        float ratio = 1.0f;
        if (self != 0 && read_asymmetric_projective_rays(tl_aerial_ctx.frustum, bl, br, tr, tl, ratio)) {
            // Write 12 bytes per vec4 to preserve packed .w scalars at +0x0C.
            write_vec3(reinterpret_cast<void*>(self + engine::offsets::kPhysSkyCbRayTL), tl);
            write_vec3(reinterpret_cast<void*>(self + engine::offsets::kPhysSkyCbRayTR), tr);
            write_vec3(reinterpret_cast<void*>(self + engine::offsets::kPhysSkyCbRayBL), bl);
            write_vec3(reinterpret_cast<void*>(self + engine::offsets::kPhysSkyCbRayBR), br);

            g_aerial_fixes.fetch_add(1, std::memory_order_relaxed);
            if (!g_logged_aerial.exchange(true, std::memory_order_relaxed)) {
                log::write("sky_hook: projective AerialPerspectiveCS active (ratio=%.3f)", ratio);
            }
        }
    }
    g_orig_set_compute_shader(ctx, shader_hash, variant);
}

void detour_aerial_persp(uintptr_t self,
                         uintptr_t ctx,
                         uintptr_t a3,
                         uintptr_t a4,
                         uintptr_t a5,
                         float a6,
                         uintptr_t frustum) {
    crash::Scope crash_scope(crash::Step::AerialPersp);
    g_aerial_calls.fetch_add(1, std::memory_order_relaxed);

    ScopeActiveReset<AerialFixScope> guard{tl_aerial_ctx};
    if (g_active.load(std::memory_order_relaxed) && self != 0 && ctx != 0 && frustum != 0) {
        if (ensure_ctx_vtable_hook(
                ctx,
                engine::offsets::kRenderCtxVtblSetComputeShader,
                g_cs_hook_attempted,
                g_cs_hook_installed,
                g_cs_target,
                reinterpret_cast<void*>(&detour_set_compute_shader),
                g_orig_set_compute_shader,
                "RenderContext::setComputeShader")) {
            tl_aerial_ctx = {self, ctx, frustum, true};
        }
    }
    g_orig_aerial_persp(self, ctx, a3, a4, a5, a6, frustum);
}

void detour_draw_immediate_quad(uintptr_t ctx, uintptr_t draw_desc) {
    if (tl_eyevec_ctx.active && tl_eyevec_ctx.ctx == ctx && draw_desc != 0) {
        uintptr_t name_ptr = 0;
        uint32_t prim_type = 0;
        uint32_t vcount = 0;
        uintptr_t vdata = 0;
        if (mem::safe_read(draw_desc + 0x00, &name_ptr, sizeof(name_ptr)) &&
            mem::safe_read(draw_desc + 0x10, &prim_type, sizeof(prim_type)) &&
            mem::safe_read(draw_desc + 0x18, &vcount, sizeof(vcount)) &&
            mem::safe_read(draw_desc + 0x20, &vdata, sizeof(vdata)) &&
            name_ptr == engine::offsets::kScreenQuadEyeVecNameAddr &&
            prim_type == 3u &&
            vcount == 6u &&
            vdata != 0) {
            crash::Scope crash_scope(crash::Step::DrawQuad);
            tl_eyevec_ctx.active = false;
            math::Vec3 bl{}, br{}, tr{}, tl{};
            float ratio = 1.0f;
            if (read_asymmetric_projective_rays(tl_eyevec_ctx.frustum, bl, br, tr, tl, ratio)) {
                // 32-byte stride, ray at byte offset +0x10; vertex order TL, TR, BR, BL, TL, BR.
                write_vec3(reinterpret_cast<void*>(vdata + 0 * 0x20 + 0x10), tl);
                write_vec3(reinterpret_cast<void*>(vdata + 1 * 0x20 + 0x10), tr);
                write_vec3(reinterpret_cast<void*>(vdata + 2 * 0x20 + 0x10), br);
                write_vec3(reinterpret_cast<void*>(vdata + 3 * 0x20 + 0x10), bl);
                write_vec3(reinterpret_cast<void*>(vdata + 4 * 0x20 + 0x10), tl);
                write_vec3(reinterpret_cast<void*>(vdata + 5 * 0x20 + 0x10), br);

                g_eyevec_fixes.fetch_add(1, std::memory_order_relaxed);
                if (!g_logged_eyevec.exchange(true, std::memory_order_relaxed)) {
                    log::write("sky_hook: projective ScreenQuadEyeVec active (ratio=%.3f)", ratio);
                }
            }
        }
    }
    g_orig_draw_immediate_quad(ctx, draw_desc);
}

void detour_screen_quad_eye_vec(uintptr_t screen_renderer, uintptr_t frustum) {
    crash::Scope crash_scope(crash::Step::EyeVec);
    g_eyevec_calls.fetch_add(1, std::memory_order_relaxed);

    ScopeActiveReset<EyeVecScope> guard{tl_eyevec_ctx};
    if (g_active.load(std::memory_order_relaxed) && screen_renderer != 0 && frustum != 0) {
        uintptr_t ctx = 0;
        if (mem::safe_read(screen_renderer + 0x30, &ctx, sizeof(ctx)) && ctx != 0) {
            if (ensure_ctx_vtable_hook(
                    ctx,
                    engine::offsets::kRenderCtxVtblDrawImmediateQuad,
                    g_draw_quad_hook_attempted,
                    g_draw_quad_hook_installed,
                    g_draw_quad_target,
                    reinterpret_cast<void*>(&detour_draw_immediate_quad),
                    g_orig_draw_immediate_quad,
                    "RenderContext::drawImmediateQuad")) {
                tl_eyevec_ctx = {ctx, frustum, true};
            }
        }
    }
    g_orig_screen_quad_eye_vec(screen_renderer, frustum);
}

}  // namespace

bool install_sky_hook() {
    const auto mod = mem::get_main_module_info();
    if (!engine::is_supported_build()) {
        log::write("sky_hook: skipped (unsupported build ts=0x%08X)", mod.timestamp);
        return false;
    }

    g_mod_base = mod.base;
    g_mod_end = mod.base + static_cast<uintptr_t>(mod.size_of_image);

    if (!g_sky_quad_installed) {
        constexpr uint8_t kSkyQuadPrologue[21] = {
            0x48, 0x89, 0x5C, 0x24, 0x08, 0x55, 0x48, 0x89, 0xE5, 0x48, 0x83,
            0xEC, 0x40, 0x41, 0x80, 0xB9, 0x20, 0x01, 0x00, 0x00, 0x00
        };
        install_static_hook(
            engine::offsets::kBuildSkyQuadFn,
            kSkyQuadPrologue,
            "48 89 5C 24 08 55 48 8B EC 48 83 EC 40 41 80 B9 20 01 00 00 00",
            reinterpret_cast<void*>(&detour_build_sky_quad),
            g_sky_quad_target,
            reinterpret_cast<void**>(&g_orig_build_sky_quad),
            g_sky_quad_installed,
            "BuildSkyQuad");
    }

    if (!g_aerial_installed) {
        constexpr uint8_t kAerialPrologue[16] = {
            0x48, 0x89, 0xE0, 0x55, 0x56, 0x48, 0x8D, 0x68,
            0xD8, 0x48, 0x81, 0xEC, 0x18, 0x01, 0x00, 0x00
        };
        install_static_hook(
            engine::offsets::kPhysicalSkyAerialPerspFn,
            kAerialPrologue,
            "48 8B C4 55 56 48 8D 68 D8 48 81 EC 18 01 00 00 48 89 58 08",
            reinterpret_cast<void*>(&detour_aerial_persp),
            g_aerial_target,
            reinterpret_cast<void**>(&g_orig_aerial_persp),
            g_aerial_installed,
            "PhysicalSky::AerialPersp");
    }

    if (!g_eyevec_installed) {
        constexpr uint8_t kEyeVecPrologue[17] = {
            0x48, 0x89, 0xE0, 0x48, 0x89, 0x58, 0x10, 0x48, 0x89,
            0x78, 0x18, 0x55, 0x48, 0x8D, 0x6C, 0x24, 0x80
        };
        install_static_hook(
            engine::offsets::kScreenQuadEyeVecFn,
            kEyeVecPrologue,
            "48 8B C4 48 89 58 10 48 89 78 18 55 48 8D 6C 24 80 48 81 EC 80 01 00 00",
            reinterpret_cast<void*>(&detour_screen_quad_eye_vec),
            g_eyevec_target,
            reinterpret_cast<void**>(&g_orig_screen_quad_eye_vec),
            g_eyevec_installed,
            "ScreenQuadEyeVec");
    }

    return g_sky_quad_installed;
}

void remove_sky_hook() {
    g_active.store(false, std::memory_order_relaxed);
    remove_one_hook(g_sky_quad_target, g_sky_quad_installed);
    remove_one_hook(g_aerial_target, g_aerial_installed);
    remove_one_hook(g_eyevec_target, g_eyevec_installed);

    std::lock_guard<std::mutex> lock(g_vtable_hook_mutex);
    bool cs_inst = g_cs_hook_installed.exchange(false, std::memory_order_relaxed);
    remove_one_hook(g_cs_target, cs_inst);
    g_cs_hook_attempted.store(false, std::memory_order_relaxed);
    bool dq_inst = g_draw_quad_hook_installed.exchange(false, std::memory_order_relaxed);
    remove_one_hook(g_draw_quad_target, dq_inst);
    g_draw_quad_hook_attempted.store(false, std::memory_order_relaxed);
}

void set_sky_projective_fix_active(bool active) {
    g_active.store(active, std::memory_order_relaxed);
}

std::string format_sky_status() {
    char buf[160]{};
    std::snprintf(buf, sizeof(buf),
                  "sky_quad=%llu/%llu aerial_cs=%llu/%llu eyevec=%llu/%llu",
                  static_cast<unsigned long long>(g_sky_quad_fixes.load(std::memory_order_relaxed)),
                  static_cast<unsigned long long>(g_sky_quad_calls.load(std::memory_order_relaxed)),
                  static_cast<unsigned long long>(g_aerial_fixes.load(std::memory_order_relaxed)),
                  static_cast<unsigned long long>(g_aerial_calls.load(std::memory_order_relaxed)),
                  static_cast<unsigned long long>(g_eyevec_fixes.load(std::memory_order_relaxed)),
                  static_cast<unsigned long long>(g_eyevec_calls.load(std::memory_order_relaxed)));
    return buf;
}

}  // namespace swbfvr::hooks
