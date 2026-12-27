#include "engine/frostbite.hpp"

#include "common/crash.hpp"
#include "common/log.hpp"
#include "common/math.hpp"
#include "common/mem.hpp"

#include <windows.h>
#include <d3d11.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <sstream>
#include <vector>

namespace swbfvr::engine {

namespace {

bool is_valid_user_ptr(uintptr_t p) {
    return p >= 0x10000ull && p < 0x000F000000000000ull;
}

bool read_ptr(uintptr_t addr, uintptr_t& out) {
    uintptr_t val = 0;
    if (!mem::safe_read(addr, &val, sizeof(val))) {
        return false;
    }
    out = val;
    return true;
}

template <typename T>
bool read_val(uintptr_t base, size_t offset, T& out) {
    if (!is_valid_user_ptr(base)) {
        return false;
    }
    return mem::safe_read(base + offset, &out, sizeof(T));
}

template <typename T>
bool write_val(uintptr_t base, size_t offset, const T& val) {
    if (!is_valid_user_ptr(base)) {
        return false;
    }
    SIZE_T written = 0;
    return WriteProcessMemory(GetCurrentProcess(),
                              reinterpret_cast<LPVOID>(base + offset),
                              &val,
                              sizeof(T),
                              &written) != FALSE &&
           written == sizeof(T);
}

template <typename T>
bool ensure_val(uintptr_t base, size_t offset, T desired) {
    T cur{};
    if (read_val(base, offset, cur) && cur != desired) {
        return write_val(base, offset, desired);
    }
    return false;
}

bool ensure_float(uintptr_t base, size_t offset, float desired) {
    float cur = 0.0f;
    if (read_val(base, offset, cur) && std::fabs(cur - desired) > 1e-4f) {
        return write_val(base, offset, desired);
    }
    return false;
}

std::mutex g_vr_clean_mutex;
bool g_have_saved_resample = false;
uint32_t g_saved_resample_mode = 1;
uint8_t g_saved_taa_hist_sharp = 0;
float g_saved_taa_sharpness = 0.0f;

bool g_have_saved_aa_ao = false;
uint32_t g_saved_aa_mode = 8;
uint8_t g_saved_smaa_pred = 0;
uint8_t g_saved_vol_taa = 1;
uint8_t g_saved_dyn_ao = 1;
uint32_t g_saved_dyn_ao_method = 1;
uint8_t g_saved_dyn_ao_taa = 1;
uint8_t g_saved_resample_en = 1;
uint8_t g_saved_fp_tf_en = 1;

bool g_have_saved_mesh = false;
float g_saved_lod_scale = 1.0f;

bool g_have_saved_shader = false;
float g_saved_mip_bias = 0.0f;
int32_t g_saved_force_aniso = -1;

std::string to_lower_copy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

enum class GameBuild { Unknown, Jan2017, Dec2026 };
std::atomic<GameBuild> g_build{GameBuild::Unknown};
std::atomic<bool> g_code_verified{false};

bool is_exact_build() {
    return g_code_verified.load(std::memory_order_acquire);
}

void use_dec2026_addresses() {
    using namespace offsets;
    // Data: same layout as Jan 2017, moved down by one page.
    for (uintptr_t* p : {&kSettingsManagerPtr, &kGameRendererPtr, &kDxRendererPtr, &kDx11RendererPtr,
                         &kDx11DepthFormatFlagAddr, &kGameRenderSettingsPtr, &kWorldRenderSettingsPtr,
                         &kUISettingsPtr, &kCiGameRenderSettings, &kCiWorldRenderSettings,
                         &kCiGlobalPostProcessSettings, &kCiMeshSettings, &kCiShaderSystemSettings,
                         &kCiUISettings, &kCiVRSettings}) {
        *p -= 0x1000;
    }
    // "screenRenderQuadPlusEyeVecTex2d"
    kScreenQuadEyeVecNameAddr = 0x142138008ull;
    // Code
    kSettingsGetObjectFn = 0x1402025A0ull;
    kRenderViewUpdateFn = 0x140C30750ull;
    kAimAssistUpdateFn = 0x1410893D0ull;
    kBuildWorldViewsFn = 0x140984790ull;
    kWorldViewDescCopyFn = 0x140970F10ull;
    kCreateTextureFn = 0x140CBF370ull;
    kRenderTargetViewDescCtorFn = 0x140C23D30ull;
    kCreateRenderTargetViewFn = 0x140CDF0B0ull;
    kBuildSkyQuadFn = 0x140DE53B0ull;
    kPhysicalSkyAerialPerspFn = 0x140DE81D0ull;
    kScreenQuadEyeVecFn = 0x140C9BB10ull;
    kSetupFirstPersonRenderViewFn = 0x141074D00ull;
    kSetupFirstPersonRenderViewBaseFn = 0x140985430ull;
    kRvSetTransformFn = 0x140C2F150ull;
    kRvSetViewportOffsetFn = 0x140C2F200ull;
}

bool pattern_at(uintptr_t addr, const char* pattern) {
    for (const char* p = pattern; *p;) {
        if (*p == ' ') { ++p; continue; }
        if (*p == '?') { p += 2; ++addr; continue; }
        const char tmp[3] = {p[0], p[1], 0};
        uint8_t got = 0;
        if (!mem::safe_read(addr, &got, 1) ||
            got != static_cast<uint8_t>(std::strtoul(tmp, nullptr, 16))) {
            return false;
        }
        p += 2;
        ++addr;
    }
    return true;
}

// Target of a 5-byte E8 call / E9 jump, or 0.
uintptr_t branch_target(uintptr_t at, uint8_t opcode) {
    uint8_t b[5]{};
    if (!mem::safe_read(at, b, sizeof(b)) || b[0] != opcode) {
        return 0;
    }
    int32_t rel = 0;
    std::memcpy(&rel, b + 1, sizeof(rel));
    return at + 5 + static_cast<intptr_t>(rel);
}

bool verify_dec2026_code() {
    using namespace offsets;
    struct Check { const char* name; uintptr_t addr; const char* pattern; };
    const Check checks[] = {
        {"buildWorldViews", kBuildWorldViewsFn, "40 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 80 68 FF FF B8 80 98 00 00"},
        {"getSettingsObject", kSettingsGetObjectFn, "E9 3B FF FF FF"},
        {"RenderView::update", kRenderViewUpdateFn, "48 89 5C 24 08 57 48 83 EC 20 8B C2 8B FA 48 8B D9 23 81 30 01 00 00"},
        {"WorldViewDesc::copy", kWorldViewDescCopyFn, "48 89 5C 24 08 57 48 83 EC 20 48 8B 02 48 8B DA 48 8B F9 48 89 01"},
        {"RenderView::setTransform", kRvSetTransformFn, "0F 28 52 30 0F 28 42 20 0F 28 4A 10"},
        {"RenderView::setViewportOffset", kRvSetViewportOffsetFn, "F3 0F 10 02 0F 2E 81 90 00 00 00"},
    };
    for (const Check& c : checks) {
        if (!pattern_at(c.addr, c.pattern)) {
            return false;
        }
    }
    // buildWorldViews itself must call the helpers this mod calls, and setupFirstPerson must end in
    // a jump to its base implementation.
    return branch_target(kBuildWorldViewsFn + 0x9F, 0xE8) == kSettingsGetObjectFn &&
           branch_target(kBuildWorldViewsFn + 0x513, 0xE8) == kRenderViewUpdateFn &&
           branch_target(kBuildWorldViewsFn + 0x667, 0xE8) == kWorldViewDescCopyFn &&
           branch_target(kSetupFirstPersonRenderViewFn + 0x135, 0xE8) == kRvSetTransformFn &&
           branch_target(kSetupFirstPersonRenderViewFn + 0x15A, 0xE8) == kRvSetViewportOffsetFn &&
           branch_target(kSetupFirstPersonRenderViewFn + 0x1AB, 0xE9) == kSetupFirstPersonRenderViewBaseFn;
}

bool is_projection_like4x4(const float m[16]) {
    // Standard DX/Frostbite projection matrix: non-zero m[0], m[5], zero off-diagonals in row0/1,
    // and perspective row/col coupling |m[11]|==1 or |m[14]|==1.
    const float sx = std::fabs(m[0]);
    const float sy = std::fabs(m[5]);
    if (sx < 0.05f || sx > 20.0f || sy < 0.05f || sy > 20.0f) {
        return false;
    }
    if (std::fabs(m[1]) > 0.02f || std::fabs(m[2]) > 0.02f || std::fabs(m[3]) > 0.02f ||
        std::fabs(m[4]) > 0.02f || std::fabs(m[6]) > 0.02f || std::fabs(m[7]) > 0.02f) {
        return false;
    }
    const bool persp_col = std::fabs(std::fabs(m[11]) - 1.0f) < 0.01f && std::fabs(m[15]) < 0.01f;
    const bool persp_row = std::fabs(std::fabs(m[14]) - 1.0f) < 0.01f && std::fabs(m[15]) < 0.01f;
    return persp_col || persp_row;
}

}  // namespace

bool detect_build() {
    static const bool kKnown = []() {
        const auto mod = mem::get_main_module_info();
        if (mod.base != 0x140000000ull) {
            return false;
        }
        if (mod.timestamp == offsets::kBuildTimestamp) {
            g_build.store(GameBuild::Jan2017);
            return true;
        }
        if (mod.timestamp == offsets::kBuildTimestampDec2026) {
            use_dec2026_addresses();
            g_build.store(GameBuild::Dec2026);
            return true;
        }
        return false;
    }();
    return kKnown;
}

bool wait_for_game_code(uint32_t timeout_ms) {
    if (!detect_build()) {
        log::write("engine: unknown game build, engine hooks stay off");
        return false;
    }
    if (g_build.load() == GameBuild::Jan2017) {
        g_code_verified.store(true, std::memory_order_release);
        return true;
    }
    const uint64_t start = GetTickCount64();
    while (!verify_dec2026_code()) {
        if (GetTickCount64() - start >= timeout_ms) {
            log::write("engine: Dec 2026 build found but its code did not match, engine hooks stay off");
            return false;
        }
        Sleep(100);
    }
    g_code_verified.store(true, std::memory_order_release);
    log::write("engine: Dec 2026 build (ts=0x%08X) verified after %llums", offsets::kBuildTimestampDec2026,
               static_cast<unsigned long long>(GetTickCount64() - start));
    return true;
}

bool is_supported_build() { return is_exact_build(); }

bool is_dec2026_build() { return g_build.load() == GameBuild::Dec2026; }

bool code_matches(uintptr_t addr, const uint8_t* legacy, size_t legacy_len, const char* modern) {
    if (is_dec2026_build()) {
        return pattern_at(addr, modern);
    }
    uint8_t actual[64]{};
    return legacy_len <= sizeof(actual) && mem::safe_read(addr, actual, legacy_len) &&
           std::memcmp(actual, legacy, legacy_len) == 0;
}

uint32_t parse_aa_mode(const std::string& name) {
    const std::string low = to_lower_copy(name);
    if (low == "none" || low == "off" || low == "0") {
        return offsets::kAaModeNone;
    }
    if (low == "fxaa" || low == "fxaa_high" || low == "3") {
        return offsets::kAaModeFxaaHigh;
    }
    if (low == "taa" || low == "temporal" || low == "8") {
        return offsets::kAaModeTemporalAA;
    }
    return offsets::kAaModeSmaa1x;
}

const char* aa_mode_name(uint32_t mode) {
    switch (mode) {
        case offsets::kAaModeNone: return "none";
        case offsets::kAaModeFxaaHigh: return "fxaa";
        case offsets::kAaModeSmaa1x: return "smaa";
        case offsets::kAaModeTemporalAA: return "taa";
        default: return "other";
    }
}

uint32_t parse_resample_mode(const std::string& name) {
    const std::string low = to_lower_copy(name);
    if (low == "linear" || low == "1") {
        return offsets::kResampleLinear;
    }
    if (low == "bicubic" || low == "2") {
        return offsets::kResampleBicubic;
    }
    if (low == "lanczos_full" || low == "3") {
        return offsets::kResampleLanczos;
    }
    if (low == "bicubic_sharp" || low == "sharp" || low == "6") {
        return offsets::kResampleBicubicSharpSeparable;
    }
    return offsets::kResampleLanczosSeparable;
}

const char* resample_mode_name(uint32_t mode) {
    switch (mode) {
        case offsets::kResampleLinear: return "linear";
        case offsets::kResampleBicubic: return "bicubic";
        case offsets::kResampleLanczos: return "lanczos_full";
        case offsets::kResampleLanczosSeparable: return "lanczos";
        case offsets::kResampleBicubicSharp: return "bicubic_sharp_full";
        case offsets::kResampleBicubicSharpSeparable: return "bicubic_sharp";
        default: return "other";
    }
}

void compute_sbs_internal_size(uint32_t eye_vp_w,
                               uint32_t eye_vp_h,
                               float requested_scale,
                               bool use_native_rt,
                               uint32_t& out_w,
                               uint32_t& out_h) {
    const float w_f = static_cast<float>(std::max(1u, eye_vp_w));
    const float h_f = static_cast<float>(std::max(1u, eye_vp_h));
    float eff_scale = std::clamp(requested_scale, 0.5f, use_native_rt ? 1.5f : 2.0f);

    if (eff_scale > 1.0f) {
        // Unlocked DX11 ceiling for Apple Vision Pro M5 SSAA (up to 4608x3840, <= 16.5 MP/eye).
        constexpr float kMaxInternalW = 4608.0f;
        constexpr float kMaxInternalH = 3840.0f;
        constexpr float kMaxInternalPixels = 16500000.0f;
        const float max_w_s = kMaxInternalW / w_f;
        const float max_h_s = kMaxInternalH / h_f;
        const float max_px_s = std::sqrt(kMaxInternalPixels / (w_f * h_f));
        const float max_s = std::min(std::min(max_w_s, max_h_s), max_px_s);
        if (max_s >= 1.0f && eff_scale > max_s) {
            eff_scale = max_s;
        } else if (max_s < 1.0f) {
            eff_scale = 1.0f;
        }
    }

    if (use_native_rt && std::fabs(eff_scale - 1.0f) < 1e-3f) {
        out_w = eye_vp_w;
        out_h = eye_vp_h;
        return;
    }
    out_w = std::max(256u, (static_cast<uint32_t>(std::lround(w_f * eff_scale)) + 3u) & ~3u);
    out_h = std::max(256u, (static_cast<uint32_t>(std::lround(h_f * eff_scale)) + 3u) & ~3u);
}

bool is_orthonormal_transform4x4(const float m[16]) {
    for (int i = 0; i < 16; ++i) {
        if (!std::isfinite(m[i])) {
            return false;
        }
    }
    // Check 3x3 rows (Frostbite Matrix4 uses row vectors: right, up, forward, pos)
    auto dot3 = [](const float* a, const float* b) {
        return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    };
    const float* r0 = &m[0];
    const float* r1 = &m[4];
    const float* r2 = &m[8];
    const float l0 = dot3(r0, r0);
    const float l1 = dot3(r1, r1);
    const float l2 = dot3(r2, r2);
    if (l0 < 0.90f || l0 > 1.10f || l1 < 0.90f || l1 > 1.10f || l2 < 0.90f || l2 > 1.10f) {
        return false;
    }
    if (std::fabs(dot3(r0, r1)) > 0.05f ||
        std::fabs(dot3(r0, r2)) > 0.05f ||
        std::fabs(dot3(r1, r2)) > 0.05f) {
        return false;
    }
    // Column 3 should be [0, 0, 0, 1] or Frostbite LinearTransform [0, 0, 0, 0]
    return std::fabs(m[3]) < 0.01f && std::fabs(m[7]) < 0.01f &&
           std::fabs(m[11]) < 0.01f &&
           (std::fabs(m[15] - 1.0f) < 0.05f || std::fabs(m[15]) < 0.05f);
}

uintptr_t get_game_renderer() {
    uintptr_t p = 0;
    return (is_exact_build() && read_ptr(offsets::kGameRendererPtr, p) && is_valid_user_ptr(p)) ? p : 0;
}

uintptr_t get_dx_renderer() {
    uintptr_t p = 0;
    return (is_exact_build() && read_ptr(offsets::kDxRendererPtr, p) && is_valid_user_ptr(p)) ? p : 0;
}

uintptr_t get_settings_manager() {
    uintptr_t p = 0;
    return (is_exact_build() && read_ptr(offsets::kSettingsManagerPtr, p) && is_valid_user_ptr(p)) ? p : 0;
}

uintptr_t get_game_render_settings() {
    uintptr_t p = 0;
    if (is_exact_build() && read_ptr(offsets::kGameRenderSettingsPtr, p) && is_valid_user_ptr(p)) {
        return p;
    }
    return get_settings_by_class_info(offsets::kCiGameRenderSettings);
}

uintptr_t get_world_render_settings() {
    uintptr_t p = 0;
    if (is_exact_build() && read_ptr(offsets::kWorldRenderSettingsPtr, p) && is_valid_user_ptr(p)) {
        return p;
    }
    return get_settings_by_class_info(offsets::kCiWorldRenderSettings);
}

uintptr_t get_ui_settings() {
    uintptr_t p = 0;
    if (is_exact_build() && read_ptr(offsets::kUISettingsPtr, p) && is_valid_user_ptr(p)) {
        return p;
    }
    return get_settings_by_class_info(offsets::kCiUISettings);
}

uintptr_t get_settings_by_class_info(uintptr_t class_info_va) {
    if (!is_exact_build()) {
        return 0;
    }
    const uintptr_t mgr = get_settings_manager();
    if (!mgr) {
        return 0;
    }
    using GetSettingsFn = uintptr_t (*)(uintptr_t, uintptr_t);
    auto fn = reinterpret_cast<GetSettingsFn>(offsets::kSettingsGetObjectFn);
    const uintptr_t obj = fn(mgr, class_info_va);
    return is_valid_user_ptr(obj) ? obj : 0;
}

uintptr_t get_render_view() {
    const uintptr_t gr = get_game_renderer();
    if (!gr) {
        return 0;
    }
    uintptr_t vtable = 0;
    if (!read_ptr(gr, vtable) || !is_valid_user_ptr(vtable)) {
        return 0;
    }
    uintptr_t fn_addr = 0;
    if (!read_ptr(vtable + 0x90, fn_addr) || fn_addr < 0x140000000ull || fn_addr > 0x149100000ull) {
        return 0;
    }
    using GetRenderViewFn = uintptr_t (*)(uintptr_t);
    const uintptr_t rv = reinterpret_cast<GetRenderViewFn>(fn_addr)(gr);
    return is_valid_user_ptr(rv) ? rv : 0;
}

uintptr_t get_render_view_fast() {
    uintptr_t gr = 0;
    if (!read_ptr(offsets::kGameRendererPtr, gr) || !is_valid_user_ptr(gr)) {
        return 0;
    }
    uint32_t count = 0;
    if (!read_val(gr, offsets::kGrViewParamsCount, count) || count == 0) {
        return 0;
    }
    uintptr_t rv = 0;
    if (!read_ptr(gr + offsets::kGrViewParams, rv) || !is_valid_user_ptr(rv)) {
        return 0;
    }
    return rv;
}

std::string format_status() {
    if (!is_exact_build()) {
        return "ERROR: unsupported or unverified game build";
    }
    const uintptr_t gr = get_game_renderer();
    const uintptr_t dx = get_dx_renderer();
    const uintptr_t grs = get_game_render_settings();
    const uintptr_t wrs = get_world_render_settings();
    const uintptr_t uis = get_ui_settings();
    const uintptr_t pps = get_settings_by_class_info(offsets::kCiGlobalPostProcessSettings);
    const uintptr_t ms = get_settings_by_class_info(offsets::kCiMeshSettings);
    const uintptr_t sss = get_settings_by_class_info(offsets::kCiShaderSystemSettings);

    uintptr_t gr_vt = 0;
    if (gr) read_ptr(gr, gr_vt);

    float res_scale = 0.0f, force_fov = 0.0f, fov_mul = 0.0f;
    read_val(grs, offsets::kGrsResolutionScale, res_scale);
    read_val(grs, offsets::kGrsForceFov, force_fov);
    read_val(grs, offsets::kGrsFovMultiplier, fov_mul);

    uint8_t taa_off = 0, mblur = 0, lrefl = 0, sh_st = 0, dl_st = 0, hmd_dist = 0, fp_tf_en = 0;
    uint32_t aa_mode = 0, msaa = 0, resample_mode = 0;
    uint8_t dyn_ao = 0, dyn_ao_taa = 0;
    uint32_t dyn_ao_method = 0;
    float lod_scale = 1.0f, mip_bias = 0.0f;
    int32_t force_aniso = -1;
    read_val(wrs, offsets::kWrsForceTemporalAAOff, taa_off);
    read_val(wrs, offsets::kWrsPostProcessAntialiasingMode, aa_mode);
    read_val(wrs, offsets::kWrsMultisampleCount, msaa);
    read_val(wrs, offsets::kWrsRenderScaleResampleMode, resample_mode);
    read_val(wrs, offsets::kWrsMotionBlurEnable, mblur);
    read_val(wrs, offsets::kWrsLocalReflectionEnable, lrefl);
    read_val(wrs, offsets::kWrsShadowmapStereoShared, sh_st);
    read_val(wrs, offsets::kWrsDrawListStereoShared, dl_st);
    read_val(wrs, offsets::kWrsVrHmdLensDistortionEnable, hmd_dist);
    read_val(wrs, offsets::kWrsSoldierRenderFirstPersonTransformEnable, fp_tf_en);
    read_val(pps, offsets::kPpsDynamicAOEnable, dyn_ao);
    read_val(pps, offsets::kPpsDynamicAOMethod, dyn_ao_method);
    read_val(pps, offsets::kPpsDynamicAOTemporalFilterEnable, dyn_ao_taa);
    if (ms) read_val(ms, offsets::kMsGlobalLodScale, lod_scale);
    if (sss) {
        read_val(sss, offsets::kSssMipmapBias, mip_bias);
        read_val(sss, offsets::kSssForceMaxAnisotropy, force_aniso);
    }

    uint8_t ui_draw = 0;
    read_val(uis, offsets::kUisDrawEnable, ui_draw);

    std::ostringstream o;
    o << std::hex
      << "GR=0x" << gr << " (vt=0x" << gr_vt << ")"
      << " DxR=0x" << dx
      << " GRS=0x" << grs
      << " WRS=0x" << wrs
      << " PPS=0x" << pps
      << " UIS=0x" << uis
      << std::dec
      << " | resScale=" << res_scale
      << " forceFov=" << force_fov
      << " fovMul=" << fov_mul
      << " | forceTAAOff=" << static_cast<int>(taa_off)
      << " aaMode=" << aa_mode << "(" << aa_mode_name(aa_mode) << ")"
      << " resample=" << resample_mode << "(" << resample_mode_name(resample_mode) << ")"
      << " msaa=" << msaa
      << " dynAO=" << static_cast<int>(dyn_ao)
      << "(m=" << dyn_ao_method << ",taa=" << static_cast<int>(dyn_ao_taa) << ")"
      << " lod=" << lod_scale
      << " mipBias=" << mip_bias
      << " aniso=" << force_aniso
      << " mblur=" << static_cast<int>(mblur)
      << " localRefl=" << static_cast<int>(lrefl)
      << " uiDraw=" << static_cast<int>(ui_draw)
      << " | stereoFlags(sh=" << static_cast<int>(sh_st)
      << ",dl=" << static_cast<int>(dl_st)
      << ",hmdDist=" << static_cast<int>(hmd_dist)
      << ",fpTf=" << static_cast<int>(fp_tf_en) << ")";
    return o.str();
}

std::string dump_game_renderer_vtable(size_t count) {
    const uintptr_t gr = get_game_renderer();
    if (!gr) {
        return "ERROR: GameRenderer* is null";
    }
    uintptr_t vt = 0;
    if (!read_ptr(gr, vt) || !is_valid_user_ptr(vt)) {
        return "ERROR: invalid GameRenderer vtable";
    }
    std::ostringstream o;
    o << "GameRenderer=0x" << std::hex << gr << " vtable=0x" << vt << std::dec << ": ";
    for (size_t i = 0; i < count; ++i) {
        uintptr_t fn = 0;
        if (!read_ptr(vt + i * sizeof(uintptr_t), fn)) {
            break;
        }
        uint8_t pro[12]{};
        mem::safe_read(fn, pro, sizeof(pro));
        char buf[64]{};
        std::snprintf(buf, sizeof(buf), "[%zu +0x%02zX]=0x%llX(",
                      i, i * sizeof(uintptr_t), static_cast<unsigned long long>(fn));
        o << buf;
        for (int b = 0; b < 8; ++b) {
            char hb[4]{};
            std::snprintf(hb, sizeof(hb), "%02X", pro[b]);
            o << hb << (b < 7 ? " " : "");
        }
        o << ") ";
    }
    return o.str();
}

std::string scan_render_view() {
    const uintptr_t active_rv = get_render_view_fast();
    const uintptr_t prev_rv = get_render_view();
    const uintptr_t rv = active_rv ? active_rv : prev_rv;
    if (!rv) {
        return "ERROR: RenderView* is null (not in-game or build mismatch)";
    }

    constexpr size_t kScanBytes = 0x540;
    std::vector<uint8_t> buf(kScanBytes, 0);
    if (!mem::safe_read(rv, buf.data(), buf.size())) {
        return "ERROR: failed to read RenderView";
    }

    std::ostringstream o;
    o << "ActiveRV=0x" << std::hex << active_rv
      << " PrevRV=0x" << prev_rv
      << " Scanned=0x" << rv << std::dec << " | ";

    int ortho_hits = 0;
    o << "OrthonormalMat4:";
    for (size_t off = 0; off + 64 <= kScanBytes; off += 16) {
        const float* m = reinterpret_cast<const float*>(buf.data() + off);
        if (is_orthonormal_transform4x4(m)) {
            ++ortho_hits;
            char tmp[96]{};
            std::snprintf(tmp, sizeof(tmp), " +0x%03zX(pos=%.2f,%.2f,%.2f)",
                          off, m[12], m[13], m[14]);
            o << tmp;
        }
    }
    if (ortho_hits == 0) o << " none";

    int proj_hits = 0;
    o << " | ProjMat4:";
    for (size_t off = 0; off + 64 <= kScanBytes; off += 16) {
        const float* m = reinterpret_cast<const float*>(buf.data() + off);
        if (is_projection_like4x4(m)) {
            ++proj_hits;
            char tmp[96]{};
            std::snprintf(tmp, sizeof(tmp), " +0x%03zX(sx=%.3f,sy=%.3f)",
                          off, m[0], m[5]);
            o << tmp;
        }
    }
    if (proj_hits == 0) o << " none";

    o << " | Scalars(0x80..0x120):";
    for (size_t off = 0x80; off < 0x120; off += 4) {
        float v = 0.0f;
        std::memcpy(&v, buf.data() + off, sizeof(float));
        if (std::isfinite(v) && ((v >= 0.005f && v <= 4.0f) || (v >= 25.0f && v <= 140.0f))) {
            char tmp[32]{};
            std::snprintf(tmp, sizeof(tmp), " +0x%02zX=%.3f", off, v);
            o << tmp;
        }
    }
    return o.str();
}

std::string set_vr_clean(bool enable, const VrQualityConfig& quality) {
    if (!is_exact_build()) {
        return "ERROR: build timestamp mismatch";
    }
    const uintptr_t wrs = get_world_render_settings();
    const uintptr_t pps = get_settings_by_class_info(offsets::kCiGlobalPostProcessSettings);
    const uintptr_t ms = get_settings_by_class_info(offsets::kCiMeshSettings);
    const uintptr_t sss = get_settings_by_class_info(offsets::kCiShaderSystemSettings);

    const uint8_t off_val = enable ? 0 : 1;
    const bool want_taa = (quality.aa_mode == offsets::kAaModeTemporalAA);
    const uint8_t taa_off = (enable && !want_taa) ? 1 : 0;
    const uint32_t eff_resample = (quality.resample_mode <= offsets::kResampleBicubicSharpSeparable)
        ? quality.resample_mode
        : offsets::kResampleLanczosSeparable;
    const float eff_lod = std::clamp(quality.lod_scale, 0.5f, 4.0f);
    const float eff_mip = std::clamp(quality.mip_bias, -1.5f, 1.0f);
    const int32_t eff_aniso = (quality.force_anisotropy < 0) ? -1 : std::clamp(quality.force_anisotropy, 0, 16);

    int ok_writes = 0;
    {
        std::lock_guard<std::mutex> vlock(g_vr_clean_mutex);
        if (enable && !g_have_saved_aa_ao) {
            if (wrs) {
                read_val<uint32_t>(wrs, offsets::kWrsPostProcessAntialiasingMode, g_saved_aa_mode);
                read_val<uint8_t>(wrs, offsets::kWrsSmaaPredicatedThresholdingEnable, g_saved_smaa_pred);
                read_val<uint8_t>(wrs, offsets::kWrsVolumetricLightingTemporalAAEnable, g_saved_vol_taa);
                read_val<uint8_t>(wrs, offsets::kWrsRenderScaleResampleEnable, g_saved_resample_en);
                read_val<uint8_t>(wrs, offsets::kWrsSoldierRenderFirstPersonTransformEnable, g_saved_fp_tf_en);
            }
            if (pps) {
                read_val<uint8_t>(pps, offsets::kPpsDynamicAOEnable, g_saved_dyn_ao);
                read_val<uint32_t>(pps, offsets::kPpsDynamicAOMethod, g_saved_dyn_ao_method);
                read_val<uint8_t>(pps, offsets::kPpsDynamicAOTemporalFilterEnable, g_saved_dyn_ao_taa);
            }
            g_have_saved_aa_ao = true;
        }
        if (enable && ms && !g_have_saved_mesh) {
            read_val<float>(ms, offsets::kMsGlobalLodScale, g_saved_lod_scale);
            g_have_saved_mesh = true;
        }
        if (enable && sss && !g_have_saved_shader) {
            read_val<float>(sss, offsets::kSssMipmapBias, g_saved_mip_bias);
            read_val<int32_t>(sss, offsets::kSssForceMaxAnisotropy, g_saved_force_aniso);
            g_have_saved_shader = true;
        }

        if (wrs) {
            ok_writes += write_val(wrs, offsets::kWrsForceTemporalAAOff, taa_off) ? 1 : 0;
            ok_writes += write_val(wrs, offsets::kWrsMotionBlurEnable, off_val) ? 1 : 0;
            ok_writes += write_val(wrs, offsets::kWrsLocalReflectionEnable, off_val) ? 1 : 0;
            if (enable) {
                if (!g_have_saved_resample) {
                    read_val<uint32_t>(wrs, offsets::kWrsRenderScaleResampleMode, g_saved_resample_mode);
                    read_val<uint8_t>(wrs, offsets::kWrsTemporalAAHistorySharpeningEnable, g_saved_taa_hist_sharp);
                    read_val<float>(wrs, offsets::kWrsTemporalAASharpness, g_saved_taa_sharpness);
                    g_have_saved_resample = true;
                }
                ok_writes += write_val<uint8_t>(wrs, offsets::kWrsRenderScaleResampleEnable, 1u) ? 1 : 0;
                ok_writes += write_val<uint32_t>(wrs, offsets::kWrsRenderScaleResampleMode, eff_resample) ? 1 : 0;
                ok_writes += write_val<uint8_t>(wrs, offsets::kWrsTemporalAAHistorySharpeningEnable, 1u) ? 1 : 0;
                ok_writes += write_val<uint32_t>(wrs, offsets::kWrsPostProcessAntialiasingMode, quality.aa_mode) ? 1 : 0;
                if (quality.aa_mode == offsets::kAaModeSmaa1x) {
                    ok_writes += write_val<uint8_t>(wrs, offsets::kWrsSmaaPredicatedThresholdingEnable, 1u) ? 1 : 0;
                } else if (want_taa) {
                    const float eff_taa_sharp = std::clamp(quality.taa_sharpness, 0.0f, 2.0f);
                    ok_writes += write_val<float>(wrs, offsets::kWrsTemporalAASharpness, eff_taa_sharp) ? 1 : 0;
                }
                // Keep volumetric cascade TAA off in stereo to prevent shared-buffer ghosting.
                ok_writes += write_val<uint8_t>(wrs, offsets::kWrsVolumetricLightingTemporalAAEnable,
                                                quality.allow_temporal_ao ? g_saved_vol_taa : 0u) ? 1 : 0;
                ok_writes += write_val<uint8_t>(wrs, offsets::kWrsShadowmapsEnable, 1) ? 1 : 0;
                ok_writes += write_val<uint8_t>(wrs, offsets::kWrsGenerateShadowmapsEnable, 1) ? 1 : 0;
                ok_writes += write_val<uint8_t>(wrs, offsets::kWrsApplyShadowmapsEnable, 1) ? 1 : 0;
                ok_writes += write_val<uint8_t>(wrs, offsets::kWrsCloudShadowEnable, 1) ? 1 : 0;
                ok_writes += write_val<uint8_t>(wrs, offsets::kWrsShadowmapAccumReuseEnable, 0) ? 1 : 0;
                ok_writes += write_val<uint8_t>(wrs, offsets::kWrsShadowmapCullVolumeEnable, 0) ? 1 : 0;
                ok_writes += write_val<uint8_t>(wrs, offsets::kWrsShadowOcclusionCullingEnable, 0) ? 1 : 0;
                ok_writes += write_val<uint8_t>(wrs, offsets::kWrsSoldierRenderFirstPersonTransformEnable, 1) ? 1 : 0;
            } else {
                if (g_have_saved_resample) {
                    ok_writes += write_val<uint32_t>(wrs, offsets::kWrsRenderScaleResampleMode, g_saved_resample_mode) ? 1 : 0;
                    ok_writes += write_val<uint8_t>(wrs, offsets::kWrsTemporalAAHistorySharpeningEnable, g_saved_taa_hist_sharp) ? 1 : 0;
                    ok_writes += write_val<float>(wrs, offsets::kWrsTemporalAASharpness, g_saved_taa_sharpness) ? 1 : 0;
                    g_have_saved_resample = false;
                }
                if (g_have_saved_aa_ao) {
                    ok_writes += write_val<uint8_t>(wrs, offsets::kWrsRenderScaleResampleEnable, g_saved_resample_en) ? 1 : 0;
                    ok_writes += write_val<uint32_t>(wrs, offsets::kWrsPostProcessAntialiasingMode, g_saved_aa_mode) ? 1 : 0;
                    ok_writes += write_val<uint8_t>(wrs, offsets::kWrsSmaaPredicatedThresholdingEnable, g_saved_smaa_pred) ? 1 : 0;
                    ok_writes += write_val<uint8_t>(wrs, offsets::kWrsVolumetricLightingTemporalAAEnable, g_saved_vol_taa) ? 1 : 0;
                    ok_writes += write_val<uint8_t>(wrs, offsets::kWrsSoldierRenderFirstPersonTransformEnable, g_saved_fp_tf_en) ? 1 : 0;
                }
                ok_writes += write_val<uint8_t>(wrs, offsets::kWrsShadowmapAccumReuseEnable, 1) ? 1 : 0;
                ok_writes += write_val<uint8_t>(wrs, offsets::kWrsShadowmapCullVolumeEnable, 1) ? 1 : 0;
                ok_writes += write_val<uint8_t>(wrs, offsets::kWrsShadowOcclusionCullingEnable, 1) ? 1 : 0;
            }
        }
        if (pps) {
            const int32_t force_dof = enable ? 0 : -1;
            const float dof_blur = enable ? 0.0f : -1.0f;
            ok_writes += write_val(pps, offsets::kPpsForceDofEnable, force_dof) ? 1 : 0;
            ok_writes += write_val(pps, offsets::kPpsForceDofBlurFactor, dof_blur) ? 1 : 0;
            ok_writes += write_val(pps, offsets::kPpsForceDofBlurAdd, dof_blur) ? 1 : 0;
            ok_writes += write_val(pps, offsets::kPpsForceSimpleDofBlurMax, dof_blur) ? 1 : 0;
            ok_writes += write_val(pps, offsets::kPpsForceSpriteDofBlurMax, dof_blur) ? 1 : 0;
            ok_writes += write_val(pps, offsets::kPpsBlurEnable, off_val) ? 1 : 0;
            ok_writes += write_val(pps, offsets::kPpsVignetteEnable, off_val) ? 1 : 0;
            ok_writes += write_val(pps, offsets::kPpsFilmGrainEnable, off_val) ? 1 : 0;
            ok_writes += write_val(pps, offsets::kPpsSpriteDofEnable, off_val) ? 1 : 0;
            ok_writes += write_val(pps, offsets::kPpsIronsightsDofEnable, off_val) ? 1 : 0;
            if (enable) {
                if (quality.enable_hbao) {
                    ok_writes += write_val<uint8_t>(pps, offsets::kPpsDynamicAOEnable, 1u) ? 1 : 0;
                    ok_writes += write_val<uint32_t>(pps, offsets::kPpsDynamicAOMethod, offsets::kDynamicAoHbao) ? 1 : 0;
                    // Single-frame HBAO (DynamicAOTemporalFilterEnable = 0) is 100% stereo-safe.
                    ok_writes += write_val<uint8_t>(pps, offsets::kPpsDynamicAOTemporalFilterEnable,
                                                    quality.allow_temporal_ao ? g_saved_dyn_ao_taa : 0u) ? 1 : 0;
                } else {
                    ok_writes += write_val<uint8_t>(pps, offsets::kPpsDynamicAOEnable, 0u) ? 1 : 0;
                    ok_writes += write_val<uint8_t>(pps, offsets::kPpsDynamicAOTemporalFilterEnable, 0u) ? 1 : 0;
                }
            } else if (g_have_saved_aa_ao) {
                ok_writes += write_val<uint8_t>(pps, offsets::kPpsDynamicAOEnable, g_saved_dyn_ao) ? 1 : 0;
                ok_writes += write_val<uint32_t>(pps, offsets::kPpsDynamicAOMethod, g_saved_dyn_ao_method) ? 1 : 0;
                ok_writes += write_val<uint8_t>(pps, offsets::kPpsDynamicAOTemporalFilterEnable, g_saved_dyn_ao_taa) ? 1 : 0;
            }
        }
        if (ms) {
            if (enable) {
                ok_writes += write_val<float>(ms, offsets::kMsGlobalLodScale, eff_lod) ? 1 : 0;
            } else if (g_have_saved_mesh) {
                ok_writes += write_val<float>(ms, offsets::kMsGlobalLodScale, g_saved_lod_scale) ? 1 : 0;
                g_have_saved_mesh = false;
            }
        }
        if (sss) {
            if (enable) {
                ok_writes += write_val<float>(sss, offsets::kSssMipmapBias, eff_mip) ? 1 : 0;
                if (eff_aniso >= 0) {
                    ok_writes += write_val<int32_t>(sss, offsets::kSssForceMaxAnisotropy, eff_aniso) ? 1 : 0;
                } else if (g_have_saved_shader) {
                    ok_writes += write_val<int32_t>(sss, offsets::kSssForceMaxAnisotropy, g_saved_force_aniso) ? 1 : 0;
                }
            } else if (g_have_saved_shader) {
                ok_writes += write_val<float>(sss, offsets::kSssMipmapBias, g_saved_mip_bias) ? 1 : 0;
                ok_writes += write_val<int32_t>(sss, offsets::kSssForceMaxAnisotropy, g_saved_force_aniso) ? 1 : 0;
                g_have_saved_shader = false;
            }
        }
        if (!enable) {
            g_have_saved_aa_ao = false;
        }
    }

    std::ostringstream o;
    o << "OK fb_vr_clean=" << (enable ? 1 : 0)
      << " aa=" << aa_mode_name(quality.aa_mode)
      << " hbao=" << (quality.enable_hbao ? 1 : 0)
      << " resample=" << resample_mode_name(eff_resample)
      << " lod=" << eff_lod
      << " mip=" << eff_mip
      << " aniso=" << eff_aniso
      << " writes=" << ok_writes
      << " | " << format_status();
    return o.str();
}

void enforce_vr_clean(const VrQualityConfig& quality) {
    if (!is_exact_build()) {
        return;
    }
    const uintptr_t wrs = get_world_render_settings();
    const uintptr_t pps = get_settings_by_class_info(offsets::kCiGlobalPostProcessSettings);
    const uintptr_t ms = get_settings_by_class_info(offsets::kCiMeshSettings);
    const uintptr_t sss = get_settings_by_class_info(offsets::kCiShaderSystemSettings);
    const bool want_taa = (quality.aa_mode == offsets::kAaModeTemporalAA);
    const uint32_t eff_resample = (quality.resample_mode <= offsets::kResampleBicubicSharpSeparable)
        ? quality.resample_mode
        : offsets::kResampleLanczosSeparable;
    const float eff_lod = std::clamp(quality.lod_scale, 0.5f, 4.0f);
    const float eff_mip = std::clamp(quality.mip_bias, -1.5f, 1.0f);
    const int32_t eff_aniso = (quality.force_anisotropy < 0) ? -1 : std::clamp(quality.force_anisotropy, 0, 16);

    std::lock_guard<std::mutex> vlock(g_vr_clean_mutex);
    if (!g_have_saved_aa_ao && (wrs || pps)) {
        if (wrs) {
            read_val<uint32_t>(wrs, offsets::kWrsPostProcessAntialiasingMode, g_saved_aa_mode);
            read_val<uint8_t>(wrs, offsets::kWrsSmaaPredicatedThresholdingEnable, g_saved_smaa_pred);
            read_val<uint8_t>(wrs, offsets::kWrsVolumetricLightingTemporalAAEnable, g_saved_vol_taa);
            read_val<uint8_t>(wrs, offsets::kWrsRenderScaleResampleEnable, g_saved_resample_en);
            read_val<uint8_t>(wrs, offsets::kWrsSoldierRenderFirstPersonTransformEnable, g_saved_fp_tf_en);
        }
        if (pps) {
            read_val<uint8_t>(pps, offsets::kPpsDynamicAOEnable, g_saved_dyn_ao);
            read_val<uint32_t>(pps, offsets::kPpsDynamicAOMethod, g_saved_dyn_ao_method);
            read_val<uint8_t>(pps, offsets::kPpsDynamicAOTemporalFilterEnable, g_saved_dyn_ao_taa);
        }
        g_have_saved_aa_ao = true;
    }
    if (!g_have_saved_mesh && ms) {
        read_val<float>(ms, offsets::kMsGlobalLodScale, g_saved_lod_scale);
        g_have_saved_mesh = true;
    }
    if (!g_have_saved_shader && sss) {
        read_val<float>(sss, offsets::kSssMipmapBias, g_saved_mip_bias);
        read_val<int32_t>(sss, offsets::kSssForceMaxAnisotropy, g_saved_force_aniso);
        g_have_saved_shader = true;
    }
    int drift_writes = 0;
    if (wrs) {
        drift_writes += ensure_val<uint8_t>(wrs, offsets::kWrsForceTemporalAAOff, want_taa ? 0u : 1u) ? 1 : 0;
        drift_writes += ensure_val<uint32_t>(wrs, offsets::kWrsPostProcessAntialiasingMode, quality.aa_mode) ? 1 : 0;
        if (quality.aa_mode == offsets::kAaModeSmaa1x) {
            drift_writes += ensure_val<uint8_t>(wrs, offsets::kWrsSmaaPredicatedThresholdingEnable, 1u) ? 1 : 0;
        } else if (want_taa) {
            drift_writes += ensure_float(wrs, offsets::kWrsTemporalAASharpness, std::clamp(quality.taa_sharpness, 0.0f, 2.0f)) ? 1 : 0;
        }
        drift_writes += ensure_val<uint8_t>(wrs, offsets::kWrsVolumetricLightingTemporalAAEnable,
                            quality.allow_temporal_ao ? g_saved_vol_taa : 0u) ? 1 : 0;
        drift_writes += ensure_val<uint8_t>(wrs, offsets::kWrsMotionBlurEnable, 0) ? 1 : 0;
        drift_writes += ensure_val<uint8_t>(wrs, offsets::kWrsLocalReflectionEnable, 0) ? 1 : 0;
        drift_writes += ensure_val<uint8_t>(wrs, offsets::kWrsRenderScaleResampleEnable, 1u) ? 1 : 0;
        drift_writes += ensure_val<uint32_t>(wrs, offsets::kWrsRenderScaleResampleMode, eff_resample) ? 1 : 0;
        drift_writes += ensure_val<uint8_t>(wrs, offsets::kWrsTemporalAAHistorySharpeningEnable, 1u) ? 1 : 0;
        drift_writes += ensure_val<uint8_t>(wrs, offsets::kWrsShadowmapsEnable, 1) ? 1 : 0;
        drift_writes += ensure_val<uint8_t>(wrs, offsets::kWrsGenerateShadowmapsEnable, 1) ? 1 : 0;
        drift_writes += ensure_val<uint8_t>(wrs, offsets::kWrsApplyShadowmapsEnable, 1) ? 1 : 0;
        drift_writes += ensure_val<uint8_t>(wrs, offsets::kWrsCloudShadowEnable, 1) ? 1 : 0;
        drift_writes += ensure_val<uint8_t>(wrs, offsets::kWrsShadowmapAccumReuseEnable, 0) ? 1 : 0;
        drift_writes += ensure_val<uint8_t>(wrs, offsets::kWrsShadowmapCullVolumeEnable, 0) ? 1 : 0;
        drift_writes += ensure_val<uint8_t>(wrs, offsets::kWrsShadowOcclusionCullingEnable, 0) ? 1 : 0;
        drift_writes += ensure_val<uint8_t>(wrs, offsets::kWrsSoldierRenderFirstPersonTransformEnable, 1) ? 1 : 0;
    }
    if (pps) {
        drift_writes += ensure_val<int32_t>(pps, offsets::kPpsForceDofEnable, 0) ? 1 : 0;
        drift_writes += ensure_val<float>(pps, offsets::kPpsForceDofBlurFactor, 0.0f) ? 1 : 0;
        drift_writes += ensure_val<float>(pps, offsets::kPpsForceDofBlurAdd, 0.0f) ? 1 : 0;
        drift_writes += ensure_val<float>(pps, offsets::kPpsForceSimpleDofBlurMax, 0.0f) ? 1 : 0;
        drift_writes += ensure_val<float>(pps, offsets::kPpsForceSpriteDofBlurMax, 0.0f) ? 1 : 0;
        drift_writes += ensure_val<uint8_t>(pps, offsets::kPpsBlurEnable, 0) ? 1 : 0;
        drift_writes += ensure_val<uint8_t>(pps, offsets::kPpsVignetteEnable, 0) ? 1 : 0;
        drift_writes += ensure_val<uint8_t>(pps, offsets::kPpsFilmGrainEnable, 0) ? 1 : 0;
        drift_writes += ensure_val<uint8_t>(pps, offsets::kPpsSpriteDofEnable, 0) ? 1 : 0;
        drift_writes += ensure_val<uint8_t>(pps, offsets::kPpsIronsightsDofEnable, 0) ? 1 : 0;
        if (quality.enable_hbao) {
            drift_writes += ensure_val<uint8_t>(pps, offsets::kPpsDynamicAOEnable, 1u) ? 1 : 0;
            drift_writes += ensure_val<uint32_t>(pps, offsets::kPpsDynamicAOMethod, offsets::kDynamicAoHbao) ? 1 : 0;
            drift_writes += ensure_val<uint8_t>(pps, offsets::kPpsDynamicAOTemporalFilterEnable,
                                quality.allow_temporal_ao ? g_saved_dyn_ao_taa : 0u) ? 1 : 0;
        } else {
            drift_writes += ensure_val<uint8_t>(pps, offsets::kPpsDynamicAOEnable, 0u) ? 1 : 0;
            drift_writes += ensure_val<uint8_t>(pps, offsets::kPpsDynamicAOTemporalFilterEnable, 0u) ? 1 : 0;
        }
    }
    if (ms) {
        drift_writes += ensure_float(ms, offsets::kMsGlobalLodScale, eff_lod) ? 1 : 0;
    }
    if (sss) {
        drift_writes += ensure_float(sss, offsets::kSssMipmapBias, eff_mip) ? 1 : 0;
        if (eff_aniso >= 0) {
            drift_writes += ensure_val<int32_t>(sss, offsets::kSssForceMaxAnisotropy, eff_aniso) ? 1 : 0;
        } else if (g_have_saved_shader) {
            drift_writes += ensure_val<int32_t>(sss, offsets::kSssForceMaxAnisotropy, g_saved_force_aniso) ? 1 : 0;
        }
    }
    if (drift_writes > 0) {
        static uint32_t s_drift_logs = 0;
        if (s_drift_logs < 8u) {
            ++s_drift_logs;
            log::write("fb: enforce_vr_clean re-applied %d drifted setting(s) (aa=%s hbao=%d resample=%s)",
                       drift_writes, aa_mode_name(quality.aa_mode),
                       quality.enable_hbao ? 1 : 0, resample_mode_name(eff_resample));
        }
    }
}

std::string set_force_fov(float fov_deg) {
    const uintptr_t grs = get_game_render_settings();
    if (!grs) {
        return "ERROR: GameRenderSettings* is null";
    }
    float before = 0.0f;
    read_val(grs, offsets::kGrsForceFov, before);
    if (!write_val(grs, offsets::kGrsForceFov, fov_deg)) {
        return "ERROR: write ForceFov failed";
    }
    float after = 0.0f;
    read_val(grs, offsets::kGrsForceFov, after);
    std::ostringstream o;
    o << "OK ForceFov " << before << " -> " << after;
    return o.str();
}

bool get_resolution_scale(float& out_scale) {
    const uintptr_t grs = get_game_render_settings();
    if (!grs) {
        return false;
    }
    return read_val(grs, offsets::kGrsResolutionScale, out_scale);
}

std::string set_resolution_scale(float scale) {
    const uintptr_t grs = get_game_render_settings();
    if (!grs) {
        return "ERROR: GameRenderSettings* is null";
    }
    const float clamped = (scale < 0.5f) ? 0.5f : ((scale > 2.0f) ? 2.0f : scale);
    float before = 1.0f;
    read_val(grs, offsets::kGrsResolutionScale, before);
    float max_scale = 1.0f;
    if (read_val(grs, offsets::kGrsResolutionScaleMax, max_scale) && max_scale < clamped) {
        write_val(grs, offsets::kGrsResolutionScaleMax, clamped);
    }
    if (!write_val(grs, offsets::kGrsResolutionScale, clamped)) {
        return "ERROR: write ResolutionScale failed";
    }
    float after = clamped;
    read_val(grs, offsets::kGrsResolutionScale, after);
    std::ostringstream o;
    o << "OK ResolutionScale " << before << " -> " << after;
    return o.str();
}

float compute_safe_resolution_scale(float requested_scale, uint32_t bb_w, uint32_t bb_h) {
    const float req = (requested_scale < 0.5f) ? 0.5f : ((requested_scale > 2.0f) ? 2.0f : requested_scale);
    if (bb_w == 0 || bb_h == 0 || req <= 1.0f) {
        return req;
    }
    constexpr float kMaxInternalW = 6400.0f;
    constexpr float kMaxInternalH = 2880.0f;
    const float cap_w = kMaxInternalW / static_cast<float>(bb_w);
    const float cap_h = kMaxInternalH / static_cast<float>(bb_h);
    const float raw_cap = (cap_w < cap_h) ? cap_w : cap_h;
    const float safe_cap = (raw_cap < 1.0f) ? 1.0f : raw_cap;
    if (req <= safe_cap) {
        return req;
    }
    const float rounded = std::floor(safe_cap * 100.0f) * 0.01f;
    return (rounded < 1.0f) ? 1.0f : rounded;
}

void enforce_resolution_scale(float scale) {
    if (!is_exact_build()) {
        return;
    }
    const uintptr_t grs = get_game_render_settings();
    if (!grs) {
        return;
    }
    const float clamped = (scale < 0.5f) ? 0.5f : ((scale > 2.0f) ? 2.0f : scale);
    float cur = 0.0f;
    if (read_val(grs, offsets::kGrsResolutionScale, cur) && std::fabs(cur - clamped) > 0.005f) {
        float max_scale = 1.0f;
        if (read_val(grs, offsets::kGrsResolutionScaleMax, max_scale) && max_scale < clamped) {
            write_val(grs, offsets::kGrsResolutionScaleMax, clamped);
        }
        if (write_val(grs, offsets::kGrsResolutionScale, clamped)) {
            log::write("fb: re-enforced ResolutionScale %.2f -> %.2f", cur, clamped);
        }
    }
}

std::string format_shadow_status() {
    if (!is_exact_build()) {
        return "ERROR: build timestamp mismatch";
    }
    const uintptr_t wrs = get_world_render_settings();
    if (!wrs) {
        return "ERROR: WorldRenderSettings* is null";
    }
    float min_fov = 0.0f, view_dist = 0.0f;
    uint32_t slices = 0;
    uint8_t en = 0, gen = 0, app = 0, accum = 0, reuse = 0, occ = 0, cullv = 0, simple = 0, cloud = 0, fg = 0;
    read_val(wrs, offsets::kWrsShadowmapMinFov, min_fov);
    read_val(wrs, offsets::kWrsShadowmapSliceCount, slices);
    read_val(wrs, offsets::kWrsShadowmapViewDistance, view_dist);
    read_val(wrs, offsets::kWrsShadowmapsEnable, en);
    read_val(wrs, offsets::kWrsGenerateShadowmapsEnable, gen);
    read_val(wrs, offsets::kWrsApplyShadowmapsEnable, app);
    read_val(wrs, offsets::kWrsShadowmapAccumEnable, accum);
    read_val(wrs, offsets::kWrsShadowmapAccumReuseEnable, reuse);
    read_val(wrs, offsets::kWrsShadowOcclusionCullingEnable, occ);
    read_val(wrs, offsets::kWrsShadowmapCullVolumeEnable, cullv);
    read_val(wrs, offsets::kWrsSimpleShadowmapsEnable, simple);
    read_val(wrs, offsets::kWrsCloudShadowEnable, cloud);
    read_val(wrs, offsets::kWrsShadowmapForegroundEnable, fg);

    std::ostringstream o;
    o << "shadows(en=" << static_cast<int>(en)
      << ",gen=" << static_cast<int>(gen)
      << ",apply=" << static_cast<int>(app)
      << ",accum=" << static_cast<int>(accum)
      << ",reuse=" << static_cast<int>(reuse)
      << ",occ=" << static_cast<int>(occ)
      << ",cullVol=" << static_cast<int>(cullv)
      << ",simple=" << static_cast<int>(simple)
      << ",cloud=" << static_cast<int>(cloud)
      << ",fg=" << static_cast<int>(fg)
      << ",slices=" << slices
      << ",viewDist=" << view_dist
      << ",minFov=" << min_fov << ")";
    return o.str();
}

std::string set_shadow_option(const std::string& opt, const std::string& val) {
    if (!is_exact_build()) {
        return "ERROR: build timestamp mismatch";
    }
    const uintptr_t wrs = get_world_render_settings();
    if (!wrs) {
        return "ERROR: WorldRenderSettings* is null";
    }
    auto parse_u8 = [&val]() -> uint8_t {
        return (val == "1" || val == "on" || val == "true") ? 1u : 0u;
    };
    if (opt == "accum") {
        write_val<uint8_t>(wrs, offsets::kWrsShadowmapAccumEnable, parse_u8());
    } else if (opt == "reuse") {
        write_val<uint8_t>(wrs, offsets::kWrsShadowmapAccumReuseEnable, parse_u8());
    } else if (opt == "occ") {
        write_val<uint8_t>(wrs, offsets::kWrsShadowOcclusionCullingEnable, parse_u8());
    } else if (opt == "cullvol") {
        write_val<uint8_t>(wrs, offsets::kWrsShadowmapCullVolumeEnable, parse_u8());
    } else if (opt == "simple") {
        write_val<uint8_t>(wrs, offsets::kWrsSimpleShadowmapsEnable, parse_u8());
    } else if (opt == "cloud") {
        write_val<uint8_t>(wrs, offsets::kWrsCloudShadowEnable, parse_u8());
    } else if (opt == "minfov") {
        char* end = nullptr;
        const float f = std::strtof(val.c_str(), &end);
        if (end == val.c_str() || !std::isfinite(f)) {
            return "ERROR invalid minfov value";
        }
        const float clamped = (f < 0.1f) ? 0.1f : ((f > 179.0f) ? 179.0f : f);
        write_val<float>(wrs, offsets::kWrsShadowmapMinFov, clamped);
    } else if (opt == "dist") {
        char* end = nullptr;
        const float f = std::strtof(val.c_str(), &end);
        if (end == val.c_str() || !std::isfinite(f)) {
            return "ERROR invalid dist value";
        }
        const float clamped = (f < 1.0f) ? 1.0f : ((f > 10000.0f) ? 10000.0f : f);
        write_val<float>(wrs, offsets::kWrsShadowmapViewDistance, clamped);
    } else {
        return "ERROR usage: fb_shadows [status | accum|reuse|occ|cullvol|simple|cloud 0|1 | minfov <deg> | dist <m>]";
    }
    return "OK " + format_shadow_status();
}

bool get_ui_draw(bool& out_enabled) {
    const uintptr_t uis = get_ui_settings();
    if (!uis) {
        return false;
    }
    uint8_t v = 0;
    if (!read_val(uis, offsets::kUisDrawEnable, v)) {
        return false;
    }
    out_enabled = (v != 0);
    return true;
}

std::string set_ui_draw(bool enable) {
    const uintptr_t uis = get_ui_settings();
    if (!uis) {
        return "ERROR: UISettings* is null";
    }
    uint8_t before = 0;
    read_val(uis, offsets::kUisDrawEnable, before);
    const uint8_t v = enable ? 1 : 0;
    if (!write_val(uis, offsets::kUisDrawEnable, v)) {
        return "ERROR: write UISettings::DrawEnable failed";
    }
    uint8_t after = 0;
    read_val(uis, offsets::kUisDrawEnable, after);
    std::ostringstream o;
    o << "OK UISettings.DrawEnable " << static_cast<int>(before) << " -> " << static_cast<int>(after);
    return o.str();
}

namespace {

using CreateTextureFn = uintptr_t (*)(uintptr_t arena, const void* desc);
using RtvDescCtorFn = uintptr_t (*)(void* rtv_desc);
using CreateRtvFn = uintptr_t (*)(uintptr_t dx11_renderer, uintptr_t arena, const void* rtv_desc);
using RefCountFn = uint32_t (*)(uintptr_t obj);

struct RetiredNativeRt {
    NativeEyeTargets rt{};
    uint32_t frames_left = 0;
};

std::mutex g_native_rt_mutex;
NativeEyeTargets g_active_rt{};
std::vector<RetiredNativeRt> g_retired_rts;
bool g_native_rt_failed_permanently = false;

bool fb_call_ref_fn(uintptr_t obj, size_t vtable_slot) {
    if (!is_valid_user_ptr(obj)) {
        return false;
    }
    uintptr_t vt = 0;
    uintptr_t fn = 0;
    if (!read_ptr(obj, vt) || !is_valid_user_ptr(vt) || !read_ptr(vt + vtable_slot, fn) ||
        fn < 0x140000000ull || fn > 0x149100000ull) {
        return false;
    }
    reinterpret_cast<RefCountFn>(fn)(obj);
    return true;
}

void fb_add_ref(uintptr_t obj) {
    fb_call_ref_fn(obj, 0x08);
}

void fb_release(uintptr_t obj) {
    fb_call_ref_fn(obj, 0x10);
}

void release_native_rt_objects(NativeEyeTargets& rt) {
    // Release RTVs before underlying textures.
    for (int i = 0; i < 2; ++i) {
        if (rt.rtv[i]) {
            fb_release(rt.rtv[i]);
            rt.rtv[i] = 0;
        }
    }
    for (int i = 0; i < 2; ++i) {
        if (rt.depth_tex[i]) {
            fb_release(rt.depth_tex[i]);
            rt.depth_tex[i] = 0;
        }
        if (rt.color_tex[i]) {
            fb_release(rt.color_tex[i]);
            rt.color_tex[i] = 0;
        }
        rt.d3d_color_tex[i] = nullptr;
    }
    rt.width = 0;
    rt.height = 0;
    rt.valid = false;
}

// Dec 2026: the function that reads the depth-format flag (at 0x140CDE8B1) builds render targets the
// same way this mod does. It calls createTexture directly, but createRenderTargetView was inlined into
// it, so that one is confirmed by its own code: allocate 0x98 bytes, then run the constructor which the
// flag reader also calls.
bool resolve_dec2026_native_rt() {
    constexpr uintptr_t kBegin = 0x140CDE580ull;
    constexpr uintptr_t kFlagRead = 0x140CDE8B1ull;
    constexpr uintptr_t kEnd = 0x140CDF0B0ull;
    constexpr uintptr_t kRtvObjectCtor = 0x140CB37E0ull;
    int32_t rel = 0;
    const bool flag_ok = pattern_at(kFlagRead, "0F B6 05") && mem::safe_read(kFlagRead + 3, &rel, sizeof(rel)) &&
        kFlagRead + 7 + static_cast<intptr_t>(rel) == offsets::kDx11DepthFormatFlagAddr;
    bool tex_called = false;
    bool ctor_called = false;
    for (uintptr_t at = kBegin; at + 5 <= kEnd; ++at) {
        const uintptr_t t = branch_target(at, 0xE8);
        tex_called |= (t == offsets::kCreateTextureFn);
        ctor_called |= (t == kRtvObjectCtor);
    }
    const bool tex_ok = tex_called && pattern_at(offsets::kCreateTextureFn,
        "40 55 56 57 41 54 41 55 41 56 41 57 48 8B EC 48 81 EC 80 00 00 00");
    const uintptr_t rtv = offsets::kCreateRenderTargetViewFn;
    const bool rtv_ok = ctor_called && branch_target(rtv + 0x3A, 0xE8) == kRtvObjectCtor && pattern_at(rtv,
        "48 89 54 24 10 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 40 48 89 74 24 50 "
        "49 8B F0 48 8B FA B9 98 00 00 00 E8");
    log::write("frostbite: native RT check flag=%d tex=%d rtv=%d", flag_ok ? 1 : 0, tex_ok ? 1 : 0, rtv_ok ? 1 : 0);
    return flag_ok && tex_ok && rtv_ok;
}

bool verify_native_rt_prologues() {
    if (is_dec2026_build()) {
        return pattern_at(offsets::kRenderTargetViewDescCtorFn,
                          "48 8D 81 80 00 00 00 48 8D 51 58 41 B8 08 00 00 00 45 33 C9") &&
               resolve_dec2026_native_rt();
    }
    constexpr uint8_t kExpectedCreateTex[16] = {
        0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41,
        0x56, 0x41, 0x57, 0x48, 0x89, 0xE5, 0x48, 0x81
    };
    constexpr uint8_t kExpectedRtvDescCtor[16] = {
        0x48, 0x8D, 0x81, 0x80, 0x00, 0x00, 0x00, 0x48,
        0x8D, 0x51, 0x58, 0x41, 0xB8, 0x0F, 0x0B, 0x46
    };
    constexpr uint8_t kExpectedCreateRtv[16] = {
        0x48, 0x89, 0x54, 0x24, 0x10, 0x57, 0x48, 0x83,
        0xEC, 0x30, 0x48, 0xC7, 0x44, 0x24, 0x20, 0xFE
    };
    auto check_bytes = [](uintptr_t va, const uint8_t expected[16], const char* name) {
        uint8_t actual[16]{};
        if (!mem::safe_read(va, actual, sizeof(actual)) ||
            std::memcmp(actual, expected, sizeof(actual)) != 0) {
            log::write("frostbite: %s prologue mismatch at 0x%llX",
                       name, static_cast<unsigned long long>(va));
            return false;
        }
        return true;
    };
    return check_bytes(offsets::kCreateTextureFn, kExpectedCreateTex, "createTexture") &&
           check_bytes(offsets::kRenderTargetViewDescCtorFn, kExpectedRtvDescCtor, "RtvDesc::ctor") &&
           check_bytes(offsets::kCreateRenderTargetViewFn, kExpectedCreateRtv, "createRTV");
}

void init_fb_tex2d_desc(uint8_t desc[0xB0],
                        uint32_t width,
                        uint32_t height,
                        uint32_t fb_format,
                        uint32_t bind_flags,
                        uint32_t extra_a4 = 0) {
    std::memset(desc, 0, 0xB0);
    auto set_u32 = [desc](size_t off, uint32_t val) {
        std::memcpy(desc + off, &val, sizeof(val));
    };
    set_u32(0x04, 1u);
    set_u32(0x18, 0u);  // TextureType_2d
    set_u32(0x1C, fb_format);
    set_u32(0x20, bind_flags);
    set_u32(0x24, width);
    set_u32(0x28, height);
    set_u32(0x34, 1u);
    set_u32(0x38, 1u);
    set_u32(0x3C, 1u);
    set_u32(0x40, 1u);
    set_u32(0x48, 1u);
    if (extra_a4 != 0) {
        set_u32(0xA4, extra_a4);
    }
}

bool create_eye_native_rt(int eye_idx,
                          uintptr_t dx11,
                          uintptr_t arena,
                          int32_t tier,
                          uint8_t depth_flag,
                          uint32_t width,
                          uint32_t height,
                          NativeEyeTargets& dst) {
    auto create_tex = reinterpret_cast<CreateTextureFn>(offsets::kCreateTextureFn);
    auto rtv_desc_ctor = reinterpret_cast<RtvDescCtorFn>(offsets::kRenderTargetViewDescCtorFn);
    auto create_rtv = reinterpret_cast<CreateRtvFn>(offsets::kCreateRenderTargetViewFn);

    alignas(16) uint8_t color_desc[0xB0]{};
    const uint32_t color_bind = (tier >= 4) ? 0xA8u : 0x28u;
    init_fb_tex2d_desc(color_desc, width, height, 0x12u, color_bind);

    const uintptr_t color_tex = create_tex(arena, color_desc);
    if (!is_valid_user_ptr(color_tex)) {
        log::write("frostbite: native RT eye%d createTexture(color %ux%u) returned null",
                   eye_idx, width, height);
        return false;
    }
    fb_add_ref(color_tex);
    dst.color_tex[eye_idx] = color_tex;

    uintptr_t d3d_ptr = 0;
    if (!read_val(color_tex, offsets::kDx11TextureD3D11ResourceOffset, d3d_ptr) ||
        !is_valid_user_ptr(d3d_ptr)) {
        log::write("frostbite: native RT eye%d invalid ID3D11Texture2D* at +0xA0", eye_idx);
        return false;
    }
    auto* d3d_tex = reinterpret_cast<ID3D11Texture2D*>(d3d_ptr);
    D3D11_TEXTURE2D_DESC td{};
    d3d_tex->GetDesc(&td);
    if (td.Width != width || td.Height != height) {
        log::write("frostbite: native RT eye%d D3D11 desc mismatch %ux%u != %ux%u",
                   eye_idx, td.Width, td.Height, width, height);
        return false;
    }
    dst.d3d_color_tex[eye_idx] = d3d_tex;

    alignas(16) uint8_t depth_desc[0xB0]{};
    const uint32_t depth_fmt = depth_flag ? 0x76u : 0x2Du;
    const uint32_t depth_extra = depth_flag ? 0x15u : 0x29u;
    init_fb_tex2d_desc(depth_desc, width, height, depth_fmt, 0x48u, depth_extra);

    const uintptr_t depth_tex = create_tex(arena, depth_desc);
    if (!is_valid_user_ptr(depth_tex)) {
        log::write("frostbite: native RT eye%d createTexture(depth %ux%u) returned null",
                   eye_idx, width, height);
        return false;
    }
    fb_add_ref(depth_tex);
    dst.depth_tex[eye_idx] = depth_tex;

    alignas(16) uint8_t rtv_desc[0xE0]{};
    rtv_desc_ctor(rtv_desc);
    std::memcpy(rtv_desc + 0x08, &color_tex, sizeof(color_tex));
    std::memcpy(rtv_desc + 0x48, &depth_tex, sizeof(depth_tex));

    const uintptr_t rtv = create_rtv(dx11, arena, rtv_desc);
    if (!is_valid_user_ptr(rtv)) {
        log::write("frostbite: native RT eye%d createRenderTargetView returned null", eye_idx);
        return false;
    }
    fb_add_ref(rtv);
    dst.rtv[eye_idx] = rtv;

    uint32_t rtv_w = 0;
    uint32_t rtv_h = 0;
    uint32_t color_cnt = 0;
    uintptr_t d3d_rtv0 = 0;
    if (!read_val(rtv, offsets::kDx11RtvWidthOffset, rtv_w) ||
        !read_val(rtv, offsets::kDx11RtvHeightOffset, rtv_h) ||
        !read_val(rtv, offsets::kDx11RtvColorCountOffset, color_cnt) ||
        !read_val(rtv, offsets::kDx11RtvD3D11Rtv0Offset, d3d_rtv0) ||
        rtv_w != width || rtv_h != height || color_cnt != 1u || !is_valid_user_ptr(d3d_rtv0)) {
        log::write("frostbite: native RT eye%d RTV verify failed (w=%u h=%u cnt=%u d3dRtv=0x%llX)",
                   eye_idx, rtv_w, rtv_h, color_cnt, static_cast<unsigned long long>(d3d_rtv0));
        return false;
    }
    return true;
}

}  // namespace

bool ensure_native_eye_targets(uint32_t width, uint32_t height, NativeEyeTargets& out) {
    out = NativeEyeTargets{};
    std::lock_guard<std::mutex> lock(g_native_rt_mutex);
    if (g_native_rt_failed_permanently) {
        return false;
    }
    if (!is_exact_build() || width < 256 || height < 256) {
        return false;
    }
    if (width > 4096 || height > 4096) {
        uint32_t fit_w = 0;
        uint32_t fit_h = 0;
        math::fit_eye_size(width, height, 1.0f, 4096u, 4096u, fit_w, fit_h);
        static bool logged_clamp = false;
        if (!logged_clamp) {
            logged_clamp = true;
            log::write("frostbite: native eye RT %ux%u exceeds 4096 limit -> clamping proportionally to %ux%u",
                       width, height, fit_w, fit_h);
        }
        width = fit_w;
        height = fit_h;
    }
    if (g_active_rt.valid && g_active_rt.width == width && g_active_rt.height == height) {
        out = g_active_rt;
        return true;
    }
    if (!verify_native_rt_prologues()) {
        g_native_rt_failed_permanently = true;
        return false;
    }

    uintptr_t dx11 = 0;
    uintptr_t arena = 0;
    int32_t tier = 0;
    uint8_t depth_flag = 1;
    if (!read_ptr(offsets::kDx11RendererPtr, dx11) || !is_valid_user_ptr(dx11) ||
        !read_val(dx11, offsets::kDx11RendererArenaOffset, arena) || !is_valid_user_ptr(arena) ||
        !read_val(dx11, offsets::kDx11RendererTierOffset, tier) ||
        !mem::safe_read(offsets::kDx11DepthFormatFlagAddr, &depth_flag, sizeof(depth_flag))) {
        log::write("frostbite: native RT missing Dx11Renderer/arena (dx11=0x%llX arena=0x%llX)",
                   static_cast<unsigned long long>(dx11), static_cast<unsigned long long>(arena));
        return false;
    }

    crash::Scope crash_scope(crash::Step::CreateEyeTargets);
    NativeEyeTargets next{};
    next.width = width;
    next.height = height;
    for (int i = 0; i < 2; ++i) {
        if (!create_eye_native_rt(i, dx11, arena, tier, depth_flag, width, height, next)) {
            release_native_rt_objects(next);
            g_native_rt_failed_permanently = true;
            return false;
        }
    }
    next.valid = true;

    if (g_active_rt.valid) {
        g_retired_rts.push_back({g_active_rt, 4u});
        g_active_rt = NativeEyeTargets{};
    }
    g_active_rt = next;
    out = g_active_rt;
    log::write("frostbite: created native per-eye RTs %ux%u (rtv0=0x%llX rtv1=0x%llX tex0=%p tex1=%p)",
               width, height,
               static_cast<unsigned long long>(next.rtv[0]),
               static_cast<unsigned long long>(next.rtv[1]),
               next.d3d_color_tex[0], next.d3d_color_tex[1]);
    return true;
}

void tick_deferred_rt_releases() {
    std::lock_guard<std::mutex> lock(g_native_rt_mutex);
    for (size_t i = 0; i < g_retired_rts.size();) {
        if (g_retired_rts[i].frames_left > 1u) {
            --g_retired_rts[i].frames_left;
            ++i;
        } else {
            release_native_rt_objects(g_retired_rts[i].rt);
            g_retired_rts[i] = g_retired_rts.back();
            g_retired_rts.pop_back();
        }
    }
}

void release_native_eye_targets() {
    std::lock_guard<std::mutex> lock(g_native_rt_mutex);
    if (g_active_rt.valid) {
        g_retired_rts.push_back({g_active_rt, 4u});
        g_active_rt = NativeEyeTargets{};
    }
}

}  // namespace swbfvr::engine
