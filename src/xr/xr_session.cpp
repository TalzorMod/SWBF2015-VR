#include "xr/xr_session.hpp"

#include "common/log.hpp"

#include <windows.h>
#include <unknwn.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>

#define XR_USE_PLATFORM_WIN32
#define XR_USE_GRAPHICS_API_D3D11
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

namespace swbfvr::xr {

namespace {

using D3DCompileFn = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*,
                                      ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT,
                                      ID3DBlob**, ID3DBlob**);

D3DCompileFn resolve_d3d_compile() {
    static D3DCompileFn fn = []() -> D3DCompileFn {
        HMODULE mod = GetModuleHandleW(L"d3dcompiler_47.dll");
        if (!mod) mod = LoadLibraryW(L"d3dcompiler_47.dll");
        if (!mod) mod = LoadLibraryW(L"d3dcompiler_43.dll");
        if (!mod) return nullptr;
        return reinterpret_cast<D3DCompileFn>(GetProcAddress(mod, "D3DCompile"));
    }();
    return fn;
}

const char* kBlitVS = R"hlsl(
struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};
VSOut main(uint id : SV_VertexID) {
    VSOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    o.uv = uv;
    return o;
}
)hlsl";

const char* kBlitPS = R"hlsl(
cbuffer BlitParams : register(b0) {
    float sharpness;
    float invW;
    float invH;
    float useBicubic;
    float isLinear;
    float uvScaleX;
    float uvOffsetX;
    float uvMinU;
    float uvMaxU;
    float reticleEnable;
    float reticleU;
    float reticleV;
    float reticleAspect;
    float reticleScale;
    float reticleMode;
    float hudEnable;
    float hudTanL;
    float hudTanR;
    float hudTanU;
    float hudTanD;
    float hudEyeShiftX;
    float hudInvSpanW;
    float hudInvSpanH;
    float hudAspect;
    float hudMaskCenter;
    float hudMenuDim;
    float vignetteStrength;
    float reticleStyle;
    float menuEnable;
    float menuInvSpanW;
    float menuInvSpanH;
    float menuEyeShiftX;
    float hudOpacity;
    float _pad0;
    float _pad1;
    float _pad2;
};
Texture2D srcTex : register(t0);
Texture2D hudTex : register(t1);
Texture2D menuTex : register(t2);
SamplerState srcSamp : register(s0);

float3 sample_src(float u, float v) {
    return srcTex.Sample(srcSamp, float2(clamp(u, uvMinU, uvMaxU), v)).rgb;
}

float3 sample_catmull_rom(float2 srcUV, float2 invSize) {
    float2 texSize = 1.0 / invSize;
    float2 samplePos = srcUV * texSize;
    float2 texPos1 = floor(samplePos - 0.5) + 0.5;
    float2 f = samplePos - texPos1;
    float2 f2 = f * f;
    float2 f3 = f2 * f;

    float2 w0 = f2 - 0.5 * (f3 + f);
    float2 w1 = 1.5 * f3 - 2.5 * f2 + 1.0;
    float2 w3 = 0.5 * (f3 - f2);
    float2 w2 = 1.0 - w0 - w1 - w3;

    float2 w12 = w1 + w2;
    float2 offset12 = w2 / max(w12, 1e-5);

    float2 texPos0 = (texPos1 - 1.0) * invSize;
    float2 texPos3 = (texPos1 + 2.0) * invSize;
    float2 texPos12 = (texPos1 + offset12) * invSize;

    float3 result = 0.0;
    result += sample_src(texPos12.x, texPos0.y) * (w12.x * w0.y);
    result += sample_src(texPos0.x, texPos12.y) * (w0.x * w12.y);
    result += sample_src(texPos12.x, texPos12.y) * (w12.x * w12.y);
    result += sample_src(texPos3.x, texPos12.y) * (w3.x * w12.y);
    result += sample_src(texPos12.x, texPos3.y) * (w12.x * w3.y);

    float totalW = (w12.x * w0.y) + (w0.x * w12.y) + (w12.x * w12.y) + (w3.x * w12.y) + (w12.x * w3.y);
    return max(result / max(totalW, 1e-5), 0.0);
}

float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float2 invSize = float2(invW, invH);
    float2 srcUV = float2(clamp(uv.x * uvScaleX + uvOffsetX, uvMinU, uvMaxU), uv.y);
    float3 e_lin = (useBicubic > 0.5)
        ? sample_catmull_rom(srcUV, invSize)
        : sample_src(srcUV.x, srcUV.y);

    float3 out_col = e_lin;
    if (sharpness > 0.001) {
        float3 b_lin = sample_src(srcUV.x, srcUV.y - invH);
        float3 d_lin = sample_src(srcUV.x - invW, srcUV.y);
        float3 f_lin = sample_src(srcUV.x + invW, srcUV.y);
        float3 h_lin = sample_src(srcUV.x, srcUV.y + invH);

        float3 e = (isLinear > 0.5) ? sqrt(max(e_lin, 0.0)) : e_lin;
        float3 b = (isLinear > 0.5) ? sqrt(max(b_lin, 0.0)) : b_lin;
        float3 d = (isLinear > 0.5) ? sqrt(max(d_lin, 0.0)) : d_lin;
        float3 f = (isLinear > 0.5) ? sqrt(max(f_lin, 0.0)) : f_lin;
        float3 h = (isLinear > 0.5) ? sqrt(max(h_lin, 0.0)) : h_lin;

        float3 mn = min(e, min(min(b, d), min(f, h)));
        float3 mx = max(e, max(max(b, d), max(f, h)));
        float3 amp = saturate(min(mn, 1.0 - mx) / max(mx, 1e-4));
        float3 w = -sqrt(amp) * lerp(0.0, 0.195, saturate(sharpness));
        float3 sharp_p = saturate((e + (b + d + f + h) * w) / (1.0 + 4.0 * w));
        out_col = (isLinear > 0.5) ? (sharp_p * sharp_p) : sharp_p;
    }

    if (vignetteStrength > 0.001) {
        float2 v_delta = (uv - float2(0.5, 0.5)) * 2.0;
        float v_dist = length(v_delta);
        float inner_r = lerp(0.95, 0.36, saturate(vignetteStrength));
        float outer_r = lerp(1.30, 0.86, saturate(vignetteStrength));
        float vig = smoothstep(inner_r, outer_r, v_dist);
        out_col *= (1.0 - vig * saturate(vignetteStrength * 1.15));
    }

    if (hudEnable > 0.5) {
        float tx = lerp(hudTanL, hudTanR, uv.x);
        float ty = lerp(hudTanU, hudTanD, uv.y);
        float2 hudUV = float2(
            0.5 + (tx + hudEyeShiftX) * hudInvSpanW,
            0.5 - ty * hudInvSpanH
        );
        if (hudUV.x > 0.002 && hudUV.x < 0.998 && hudUV.y > 0.002 && hudUV.y < 0.998) {
            float4 hud = hudTex.Sample(srcSamp, hudUV);
            float cornerA = hudTex.Sample(srcSamp, float2(0.002, 0.002)).a;
            float luma = max(hud.r, max(hud.g, hud.b));
            float luma_p = (isLinear > 0.5) ? sqrt(max(luma, 0.0)) : luma;
            float alpha_from_a = (cornerA < 0.95) ? saturate(hud.a) : 0.0;
            float alpha_from_luma = smoothstep(0.015, 0.22, luma_p);
            float hud_alpha = max(alpha_from_a, alpha_from_luma);
            float center_mask = 1.0;
            if (hudMaskCenter > 0.5) {
                float2 c_delta = float2((hudUV.x - 0.5) * hudAspect, hudUV.y - 0.5);
                center_mask = smoothstep(0.038, 0.058, length(c_delta));
            }
            if (hudMenuDim > 0.001) {
                float edge_x = smoothstep(0.002, 0.025, hudUV.x) * smoothstep(0.998, 0.975, hudUV.x);
                float edge_y = smoothstep(0.002, 0.025, hudUV.y) * smoothstep(0.998, 0.975, hudUV.y);
                out_col *= (1.0 - hudMenuDim * edge_x * edge_y);
            }
            float eff_a = center_mask * saturate(hudOpacity);
            hud_alpha *= eff_a;
            float3 hud_rgb = hud.rgb * eff_a;
            out_col = out_col * (1.0 - saturate(hud_alpha)) + hud_rgb;
        }
    }

    if (reticleEnable > 0.5) {
        float r_scale = max(reticleScale, 0.2);
        float2 delta = float2((uv.x - reticleU) * reticleAspect, uv.y - reticleV) / r_scale;
        float r = length(delta);
        float fg = 0.0;
        float bg = 0.0;
        if (reticleStyle > 0.5) {
            fg = step(r, 0.0032);
            bg = step(r, 0.0048);
        } else {
            float ax = abs(delta.x);
            float ay = abs(delta.y);
            float inner_dot = step(r, 0.0022);
            float ring = step(0.0115, r) * step(r, 0.0136) * step(0.0028, min(ax, ay));
            float ticks = (step(0.0062, r) * step(r, 0.0148)) *
                          max(step(ax, 0.0012), step(ay, 0.0012));
            fg = max(inner_dot, max(ring, ticks));

            float ring_h = step(0.0103, r) * step(r, 0.0148) * step(0.0020, min(ax, ay));
            float ticks_h = (step(0.0052, r) * step(r, 0.0158)) *
                            max(step(ax, 0.0022), step(ay, 0.0022));
            bg = max(step(r, 0.0033), max(ring_h, ticks_h));
        }

        float3 col_hand = (isLinear > 0.5) ? float3(0.25, 0.85, 1.0) : float3(0.55, 0.93, 1.0);
        float3 col_head = (isLinear > 0.5) ? float3(1.0, 0.72, 0.14) : float3(1.0, 0.86, 0.42);
        float3 ret_col = (reticleMode > 0.5) ? col_hand : col_head;
        out_col = lerp(out_col, float3(0.02, 0.03, 0.05), bg * 0.55);
        out_col = lerp(out_col, ret_col, fg * 0.95);
    }

    if (menuEnable > 0.5) {
        float tx = lerp(hudTanL, hudTanR, uv.x);
        float ty = lerp(hudTanU, hudTanD, uv.y);
        float2 menuUV = float2(
            0.5 + (tx + menuEyeShiftX) * menuInvSpanW,
            0.5 - ty * menuInvSpanH
        );
        if (menuUV.x >= 0.0 && menuUV.x <= 1.0 && menuUV.y >= 0.0 && menuUV.y <= 1.0) {
            float4 m = menuTex.Sample(srcSamp, menuUV);
            out_col = lerp(out_col, m.rgb, saturate(m.a));
        }
    }

    return float4(saturate(out_col), 1.0);
}
)hlsl";

bool is_srgb_format(DXGI_FORMAT fmt) {
    return fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
           fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
}

DXGI_FORMAT make_typeless_format(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
            return DXGI_FORMAT_R8G8B8A8_TYPELESS;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            return DXGI_FORMAT_B8G8R8A8_TYPELESS;
        default:
            return fmt;
    }
}

DXGI_FORMAT make_srv_format(DXGI_FORMAT fmt, bool want_srgb) {
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
            return want_srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            return want_srgb ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
            return DXGI_FORMAT_R10G10B10A2_UNORM;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
            return DXGI_FORMAT_R16G16B16A16_FLOAT;
        default:
            return fmt;
    }
}

std::string xr_err_str(XrInstance inst, XrResult r) {
    char buf[XR_MAX_RESULT_STRING_SIZE]{};
    if (inst != XR_NULL_HANDLE && XR_SUCCEEDED(xrResultToString(inst, r, buf))) {
        return buf;
    }
    std::snprintf(buf, sizeof(buf), "XrResult(%d)", static_cast<int>(r));
    return buf;
}

struct SwapchainTarget {
    XrSwapchain swapchain = XR_NULL_HANDLE;
    uint32_t width = 0;
    uint32_t height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    std::vector<XrSwapchainImageD3D11KHR> images;
    std::vector<ID3D11RenderTargetView*> rtvs;

    void release() {
        for (auto* rtv : rtvs) {
            if (rtv) rtv->Release();
        }
        rtvs.clear();
        images.clear();
        if (swapchain != XR_NULL_HANDLE) {
            xrDestroySwapchain(swapchain);
            swapchain = XR_NULL_HANDLE;
        }
        width = 0;
        height = 0;
    }

    bool ensure(XrInstance instance, XrSession session, ID3D11Device* dev,
                uint32_t w, uint32_t h, const char* tag, std::string& err_out) {
        if (swapchain != XR_NULL_HANDLE && width == w && height == h) {
            return true;
        }
        release();
        if (w == 0 || h == 0) {
            return false;
        }

        uint32_t fmt_count = 0;
        xrEnumerateSwapchainFormats(session, 0, &fmt_count, nullptr);
        std::vector<int64_t> formats(fmt_count);
        if (fmt_count > 0) {
            xrEnumerateSwapchainFormats(session, fmt_count, &fmt_count, formats.data());
        }

        const DXGI_FORMAT preferred[] = {
            DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
            DXGI_FORMAT_R8G8B8A8_UNORM,
            DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,
            DXGI_FORMAT_B8G8R8A8_UNORM,
        };
        DXGI_FORMAT chosen = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        bool matched = false;
        for (DXGI_FORMAT p : preferred) {
            for (int64_t f : formats) {
                if (static_cast<DXGI_FORMAT>(f) == p) {
                    chosen = p;
                    matched = true;
                    break;
                }
            }
            if (matched) break;
        }
        if (!matched && !formats.empty()) {
            chosen = static_cast<DXGI_FORMAT>(formats[0]);
        }

        XrSwapchainCreateInfo sci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        sci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
        sci.format = static_cast<int64_t>(chosen);
        sci.sampleCount = 1;
        sci.width = w;
        sci.height = h;
        sci.faceCount = 1;
        sci.arraySize = 1;
        sci.mipCount = 1;

        const XrResult r = xrCreateSwapchain(session, &sci, &swapchain);
        if (XR_FAILED(r)) {
            err_out = std::string(tag) + " xrCreateSwapchain failed: " + xr_err_str(instance, r);
            log::write("xr: %s", err_out.c_str());
            return false;
        }

        uint32_t img_count = 0;
        xrEnumerateSwapchainImages(swapchain, 0, &img_count, nullptr);
        images.resize(img_count, {XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR});
        xrEnumerateSwapchainImages(swapchain, img_count, &img_count,
                                   reinterpret_cast<XrSwapchainImageBaseHeader*>(images.data()));

        rtvs.resize(img_count, nullptr);
        for (uint32_t i = 0; i < img_count; ++i) {
            D3D11_RENDER_TARGET_VIEW_DESC rtvd{};
            rtvd.Format = chosen;
            rtvd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            HRESULT hr = dev->CreateRenderTargetView(images[i].texture, &rtvd, &rtvs[i]);
            if (FAILED(hr)) {
                hr = dev->CreateRenderTargetView(images[i].texture, nullptr, &rtvs[i]);
            }
            if (FAILED(hr)) {
                log::write("xr: %s CreateRenderTargetView failed on image %u: 0x%08X", tag, i, hr);
                release();
                return false;
            }
        }

        width = w;
        height = h;
        format = chosen;
        log::write("xr: %s swapchain ready %ux%u fmt=%d images=%u",
                   tag, w, h, static_cast<int>(chosen), img_count);
        return true;
    }
};

struct PendingEyeFrame {
    int eye = 0;
    XrPosef pose{{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f}};
    XrFovf fov{-0.9f, 0.8f, 0.8f, -0.85f};
    HeadAimTracking aim{};
    math::Vec3 anchor_pos{};
    float anchor_yaw = 0.0f;
};

struct PendingStereoPair {
    XrPosef pose[2]{
        {{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f}},
        {{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f}},
    };
    XrFovf fov[2]{
        {-0.9f, 0.8f, 0.8f, -0.85f},
        {-0.8f, 0.9f, 0.8f, -0.85f},
    };
    HeadAimTracking aim{};
    math::Vec3 anchor_pos{};
    float anchor_yaw = 0.0f;
};

EyeRenderTargetPose compute_relative_eye_pose_from(const XrPosef& raw_pose,
                                                   const XrFovf& raw_fov,
                                                   const XrView views[2],
                                                   bool views_valid,
                                                   const math::Vec3& anchor_pos,
                                                   float anchor_yaw,
                                                   float ipd_scale,
                                                   bool is_stereo_eye,
                                                   const HeadAimTracking& head_aim) {
    EyeRenderTargetPose out{};
    out.valid = true;
    math::Vec3 world_pos{raw_pose.position.x, raw_pose.position.y, raw_pose.position.z};
    if (is_stereo_eye && views_valid) {
        const math::Vec3 mid{
            0.5f * (views[0].pose.position.x + views[1].pose.position.x),
            0.5f * (views[0].pose.position.y + views[1].pose.position.y),
            0.5f * (views[0].pose.position.z + views[1].pose.position.z),
        };
        world_pos.x = mid.x + (world_pos.x - mid.x) * ipd_scale;
        world_pos.y = mid.y + (world_pos.y - mid.y) * ipd_scale;
        world_pos.z = mid.z + (world_pos.z - mid.z) * ipd_scale;
    }

    const math::Vec3 delta{
        world_pos.x - anchor_pos.x,
        world_pos.y - anchor_pos.y,
        world_pos.z - anchor_pos.z,
    };
    const math::Quat q_raw{raw_pose.orientation.x, raw_pose.orientation.y,
                           raw_pose.orientation.z, raw_pose.orientation.w};

    if (head_aim.live) {
        float eye_yaw = 0.0f;
        float eye_pitch = 0.0f;
        float eye_roll = 0.0f;
        math::extract_euler_yxz(q_raw, eye_yaw, eye_pitch, eye_roll);
        const float res_yaw = math::wrap_angle_pi(eye_yaw - head_aim.applied_yaw);
        const float res_pitch = std::clamp(eye_pitch - head_aim.applied_pitch, -1.52f, 1.52f);
        out.rel_orient = math::normalize(
            math::mul(math::mul(math::quat_from_yaw_rad(res_yaw),
                                math::quat_from_pitch_rad(res_pitch)),
                      math::quat_from_roll_rad(eye_roll)));
        const math::Quat inv_yaw = math::quat_from_yaw_rad(-head_aim.applied_yaw);
        out.rel_pos = math::rotate_vec3(inv_yaw, delta);
    } else {
        const math::Quat inv_yaw = math::quat_from_yaw_rad(-anchor_yaw);
        out.rel_pos = math::rotate_vec3(inv_yaw, delta);
        out.rel_orient = math::normalize(math::mul(inv_yaw, q_raw));
    }
    out.fov = {raw_fov.angleLeft, raw_fov.angleRight, raw_fov.angleUp, raw_fov.angleDown};
    return out;
}

XrFovf make_sym_fov(const XrView views[2]) {
    XrFovf out = views[0].fov;
    const float max_h = std::max(std::fabs(views[0].fov.angleLeft),
                                 std::fabs(views[1].fov.angleRight));
    const float max_v = std::max(
        std::max(std::fabs(views[0].fov.angleUp), std::fabs(views[0].fov.angleDown)),
        std::max(std::fabs(views[1].fov.angleUp), std::fabs(views[1].fov.angleDown)));
    out.angleLeft = -max_h;
    out.angleRight = max_h;
    out.angleUp = max_v;
    out.angleDown = -max_v;
    return out;
}

void make_mono_center_pose_and_fov(const math::Vec3& head_pos,
                                   const math::Quat& head_orient,
                                   const XrView views[2],
                                   XrPosef& out_pose,
                                   XrFovf& out_fov) {
    out_pose.orientation = {head_orient.x, head_orient.y, head_orient.z, head_orient.w};
    out_pose.position = {head_pos.x, head_pos.y, head_pos.z};
    out_fov = make_sym_fov(views);
}

struct HudOverlayParams {
    ID3D11ShaderResourceView* srv_srgb = nullptr;
    ID3D11ShaderResourceView* srv_unorm = nullptr;
    float tan_l = -1.0f;
    float tan_r = 1.0f;
    float tan_u = 1.0f;
    float tan_d = -1.0f;
    float eye_shift_x = 0.0f;
    float inv_span_w = 0.5f;
    float inv_span_h = 0.5f;
    float aspect = 1.7777778f;
    bool mask_center = false;
    float menu_dim = 0.0f;
    float opacity = 1.0f;
};

struct MenuOverlayParams {
    ID3D11ShaderResourceView* srv_srgb = nullptr;
    ID3D11ShaderResourceView* srv_unorm = nullptr;
    float tan_l = -1.0f;
    float tan_r = 1.0f;
    float tan_u = 1.0f;
    float tan_d = -1.0f;
    float eye_shift_x = 0.0f;
    float inv_span_w = 0.5f;
    float inv_span_h = 0.5f;
};

}  // namespace

struct XrTheaterSession::Impl {
    mutable std::mutex mutex;
    mutable std::mutex cam_mutex;
    mutable std::mutex head_aim_query_mutex;
    HeadAimQueryFn head_aim_query;
    MuzzleOriginQueryFn muzzle_origin_query;

    XrInstance instance = XR_NULL_HANDLE;
    XrSystemId system_id = XR_NULL_SYSTEM_ID;
    XrSession session = XR_NULL_HANDLE;
    XrSpace local_space = XR_NULL_HANDLE;
    XrSpace view_space = XR_NULL_HANDLE;
    XrSessionState session_state = XR_SESSION_STATE_UNKNOWN;
    bool session_running = false;
    bool initialized = false;

    std::string runtime_name;
    std::string system_name;
    std::string last_error;
    uint32_t rec_eye_w = 0;
    uint32_t rec_eye_h = 0;
    uint32_t max_swap_w = 16384;
    uint32_t max_swap_h = 16384;
    bool frame_controller_ext_enabled = false;
    bool logged_eye_clamp = false;

    SwapchainTarget quad_target;
    SwapchainTarget eye_targets[2];

    ID3D11VertexShader* blit_vs = nullptr;
    ID3D11PixelShader* blit_ps = nullptr;
    ID3D11Buffer* blit_cb = nullptr;
    ID3D11SamplerState* blit_sampler = nullptr;
    ID3D11RasterizerState* blit_rs = nullptr;
    ID3D11DepthStencilState* blit_ds = nullptr;
    ID3D11BlendState* blit_blend = nullptr;

    ID3D11Texture2D* copy_tex = nullptr;
    ID3D11ShaderResourceView* copy_srv_srgb = nullptr;
    ID3D11ShaderResourceView* copy_srv_unorm = nullptr;
    uint32_t copy_w = 0;
    uint32_t copy_h = 0;
    DXGI_FORMAT copy_fmt = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT copy_srv_srgb_fmt = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT copy_srv_unorm_fmt = DXGI_FORMAT_UNKNOWN;

    ID3D11Texture2D* hud_copy_tex = nullptr;
    ID3D11ShaderResourceView* hud_copy_srv_srgb = nullptr;
    ID3D11ShaderResourceView* hud_copy_srv_unorm = nullptr;
    uint32_t hud_copy_w = 0;
    uint32_t hud_copy_h = 0;
    DXGI_FORMAT hud_copy_fmt = DXGI_FORMAT_UNKNOWN;
    std::atomic<uint32_t> hud_cleared_frames{0};
    std::atomic<bool> hud_active_last_frame{false};
    std::atomic<bool> hud_clear_armed{false};

    // In-VR quick-settings menu D3D11 texture + CPU staging
    mutable std::mutex menu_mutex;
    bool menu_visible = false;
    uint32_t menu_staged_w = 0;
    uint32_t menu_staged_h = 0;
    uint32_t menu_staged_version = 0;
    std::vector<uint8_t> menu_staged_rgba;
    ID3D11Texture2D* menu_tex = nullptr;
    ID3D11ShaderResourceView* menu_srv_srgb = nullptr;
    ID3D11ShaderResourceView* menu_srv_unorm = nullptr;
    uint32_t menu_tex_w = 0;
    uint32_t menu_tex_h = 0;
    uint32_t menu_uploaded_version = 0;

    ControllerActions actions;
    std::atomic<uint64_t> frames_submitted{0};
    std::atomic<uint32_t> last_bb_w{0};
    std::atomic<uint32_t> last_bb_h{0};
    std::chrono::steady_clock::time_point last_retry{};
    std::chrono::steady_clock::time_point last_frame_tp{};
    std::chrono::steady_clock::time_point last_tick_end_tp{};
    double ema_frame_ms = 0.0;
    double ema_game_ms = 0.0;
    double ema_wait_ms = 0.0;
    double ema_blit_ms = 0.0;
    double ema_end_ms = 0.0;
    double last_period_ms = 0.0;
    double window_max_frame_ms = 0.0;
    double window_max_game_ms = 0.0;
    uint32_t window_spikes_16ms = 0;
    uint32_t window_spikes_25ms = 0;

    std::thread waiter_thread;
    std::mutex waiter_mutex;
    std::condition_variable waiter_cv;
    bool waiter_stop = false;
    bool waiter_request = false;
    bool waiter_ready = false;
    bool waiter_in_flight = false;
    XrResult waiter_result = XR_ERROR_RUNTIME_FAILURE;
    XrFrameState waiter_frame_state{XR_TYPE_FRAME_STATE};
    bool waiter_head_valid = false;
    math::Vec3 waiter_head_pos{};
    math::Quat waiter_head_orient{};
    bool waiter_views_valid = false;
    XrView waiter_views[2]{{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};

    bool recenter_pending = true;
    math::Vec3 anchor_pos{0.0f, 0.0f, 0.0f};
    float anchor_yaw = 0.0f;

    bool head_valid = false;
    math::Vec3 head_pos{};
    math::Quat head_orient{};
    bool views_valid = false;
    float ipd_m = 0.0f;
    float left_fov_deg[4]{};
    float right_fov_deg[4]{};
    XrView latest_views[2]{{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};

    // Stereo / AER state (under mutex)
    RenderMode prev_tick_mode = RenderMode::Theater;
    int current_eye = 0;
    bool has_eye_image[2]{false, false};
    bool pose_locked_valid = false;
    XrPosef locked_xr_pose{{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f}};
    XrFovf locked_xr_fov{-0.9f, 0.8f, 0.8f, -0.85f};
    XrPosef submitted_eye_pose[2]{};
    XrFovf submitted_eye_fov[2]{};

    // Fast snapshot + FIFO eye-to-Present queue (under cam_mutex)
    bool cam_active = false;
    RenderMode cam_mode = RenderMode::Theater;
    bool cam_views_valid = false;
    XrView cam_latest_views[2]{{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
    math::Vec3 cam_head_pos{};
    math::Quat cam_head_orient{};
    struct HandSet {
        bool valid[2]{false, false};
        math::Vec3 pos[2]{};
        math::Quat orient[2]{};
        float grip[2]{0.0f, 0.0f};
    };
    HandSet cam_hands{};
    bool cam_hands_from_waiter = false;  // Hands located together with the head, for the same display time
    // Head and hands exactly as used for the last acquired view, so the weapon is posed from the same instant.
    bool shot_valid = false;
    HandSet shot_hands{};
    math::Vec3 shot_head_pos{};
    std::atomic<int> weapon_smoothing_cfg{1};
    math::PoseSmoother hand_smoother[2]{};  // Frame-wait thread only
    XrTime smoother_time = 0;
    mutable bool has_last_valid_hand = false;
    mutable float last_valid_hand_yaw = 0.0f;
    mutable float last_valid_hand_pitch = 0.0f;
    bool logged_hand_active[2]{false, false};
    math::Vec3 cam_anchor_pos{};
    float cam_anchor_yaw = 0.0f;
    float cam_ipd_scale = 1.0f;
    int next_cam_eye = 0;
    bool has_last_acquired = false;
    int last_acquired_eye = 0;
    EyeRenderTargetPose last_acquired_pose{};
    HeadAimTracking last_acquired_aim{};
    std::deque<PendingEyeFrame> pending_frames;
    std::deque<PendingStereoPair> pending_stereo_pairs;
    std::atomic<uint64_t> queue_drops{0};
    std::atomic<uint64_t> queue_misses{0};
    std::atomic<int> vr_delay_cfg{0};
    std::atomic<int> stereo_delay_cfg{1};
    std::atomic<bool> stereo_asym_cfg{false};
    std::atomic<bool> sbs_asym_cfg{true};
    std::atomic<bool> vr_reticle_cfg{true};
    std::atomic<float> reticle_scale_cfg{0.62f};
    std::atomic<float> reticle_depth_cfg{12.0f};
    std::atomic<int> reticle_style_cfg{0};
    std::atomic<float> world_scale_cfg{1.0f};
    std::atomic<bool> left_handed_cfg{false};
    std::atomic<bool> two_handed_grip_cfg{true};
    std::atomic<bool> two_handed_active_state{false};
    std::atomic<float> height_offset_m_cfg{0.0f};
    std::atomic<float> vignette_strength_cfg{0.0f};
    std::atomic<bool> vr_hud_cfg{true};
    std::atomic<float> vr_hud_scale_cfg{1.0f};
    std::atomic<float> vr_hud_opacity_cfg{1.0f};
    std::atomic<float> vr_hud_depth_cfg{2.2f};
    std::atomic<bool> vr_hud_mask_center_cfg{true};
    std::atomic<float> haptic_left_req{0.0f};
    std::atomic<float> haptic_right_req{0.0f};
    float last_ret_u[2]{0.5f, 0.5f};
    float last_ret_v[2]{0.5f, 0.5f};
    std::atomic<bool> last_used_native_eye_rt{false};
    std::atomic<bool> resync_requested{false};

    static void update_ema(double& ema, double val_ms) {
        if (val_ms >= 0.0 && val_ms < 500.0) {
            ema = (ema <= 0.0) ? val_ms : (0.92 * ema + 0.08 * val_ms);
        }
    }

    void reset_perf_timers() {
        ema_frame_ms = 0.0;
        ema_game_ms = 0.0;
        ema_wait_ms = 0.0;
        ema_blit_ms = 0.0;
        ema_end_ms = 0.0;
        window_max_frame_ms = 0.0;
        window_max_game_ms = 0.0;
        window_spikes_16ms = 0;
        window_spikes_25ms = 0;
        last_frame_tp = {};
        last_tick_end_tp = {};
        queue_drops.store(0, std::memory_order_relaxed);
        queue_misses.store(0, std::memory_order_relaxed);
    }

    void waiter_loop() {
        for (;;) {
            {
                std::unique_lock<std::mutex> wl(waiter_mutex);
                waiter_cv.wait(wl, [&]() { return waiter_stop || waiter_request; });
                if (waiter_stop) {
                    return;
                }
                waiter_request = false;
            }

            XrFrameWaitInfo wait_info{XR_TYPE_FRAME_WAIT_INFO};
            XrFrameState fs{XR_TYPE_FRAME_STATE};
            const XrResult wr = xrWaitFrame(session, &wait_info, &fs);

            bool h_valid = false;
            math::Vec3 h_pos{};
            math::Quat h_ori{};
            bool v_valid = false;
            XrView views[2]{{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};

            if (XR_SUCCEEDED(wr) && fs.shouldRender == XR_TRUE &&
                view_space != XR_NULL_HANDLE && local_space != XR_NULL_HANDLE) {
                XrSpaceLocation head_loc{XR_TYPE_SPACE_LOCATION};
                if (XR_SUCCEEDED(xrLocateSpace(view_space, local_space,
                                               fs.predictedDisplayTime, &head_loc)) &&
                    (head_loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) {
                    h_valid = true;
                    if (head_loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) {
                        h_pos = {head_loc.pose.position.x,
                                 head_loc.pose.position.y,
                                 head_loc.pose.position.z};
                    }
                    h_ori = {head_loc.pose.orientation.x,
                             head_loc.pose.orientation.y,
                             head_loc.pose.orientation.z,
                             head_loc.pose.orientation.w};
                }

                XrViewLocateInfo vli{XR_TYPE_VIEW_LOCATE_INFO};
                vli.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                vli.displayTime = fs.predictedDisplayTime;
                vli.space = local_space;
                XrViewState vs{XR_TYPE_VIEW_STATE};
                uint32_t vc = 0;
                if (XR_SUCCEEDED(xrLocateViews(session, &vli, &vs, 2, &vc, views)) &&
                    vc == 2 &&
                    (vs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT)) {
                    v_valid = true;
                }

                HandPose hands[2]{};
                actions.locate_aim_poses(local_space, fs.predictedDisplayTime, hands);
                const float hand_dt = (smoother_time > 0 && fs.predictedDisplayTime > smoother_time)
                    ? static_cast<float>(static_cast<double>(fs.predictedDisplayTime - smoother_time) * 1e-9) : 0.0f;
                smoother_time = fs.predictedDisplayTime;
                const int smoothing = weapon_smoothing_cfg.load(std::memory_order_relaxed);
                for (int h = 0; h < 2; ++h) {
                    if (hands[h].valid) {
                        hand_smoother[h].update(hands[h].position, hands[h].orientation, hand_dt, smoothing);
                    } else {
                        hand_smoother[h].reset();
                    }
                }

                if (h_valid || v_valid) {
                    std::lock_guard<std::mutex> cl(cam_mutex);
                    if (hands[0].valid || hands[1].valid || cam_hands_from_waiter) {
                        cam_hands_from_waiter = true;
                        for (int h = 0; h < 2; ++h) {
                            cam_hands.valid[h] = hands[h].valid;
                            cam_hands.pos[h] = hands[h].position;
                            cam_hands.orient[h] = hands[h].orientation;
                        }
                    }
                    if (h_valid) {
                        cam_head_pos = h_pos;
                        cam_head_orient = h_ori;
                    }
                    if (v_valid) {
                        cam_latest_views[0] = views[0];
                        cam_latest_views[1] = views[1];
                        cam_views_valid = true;
                    }
                }
            }

            {
                std::lock_guard<std::mutex> wl(waiter_mutex);
                waiter_result = wr;
                waiter_frame_state = fs;
                waiter_head_valid = h_valid;
                waiter_head_pos = h_pos;
                waiter_head_orient = h_ori;
                waiter_views_valid = v_valid;
                if (v_valid) {
                    waiter_views[0] = views[0];
                    waiter_views[1] = views[1];
                }
                waiter_ready = true;
            }
            waiter_cv.notify_all();
        }
    }

    void start_waiter() {
        if (waiter_thread.joinable()) {
            return;
        }
        {
            std::lock_guard<std::mutex> wl(waiter_mutex);
            waiter_stop = false;
            waiter_ready = false;
            waiter_request = true;
            waiter_in_flight = true;
        }
        waiter_thread = std::thread([this]() { waiter_loop(); });
    }

    void stop_waiter() {
        {
            std::lock_guard<std::mutex> wl(waiter_mutex);
            waiter_stop = true;
            waiter_request = false;
        }
        waiter_cv.notify_all();
        if (waiter_thread.joinable()) {
            waiter_thread.join();
        }
        std::lock_guard<std::mutex> wl(waiter_mutex);
        waiter_stop = false;
        waiter_request = false;
        waiter_ready = false;
        waiter_in_flight = false;
    }

    void request_next_wait() {
        std::lock_guard<std::mutex> wl(waiter_mutex);
        if (waiter_thread.joinable() && !waiter_stop && !waiter_in_flight) {
            waiter_ready = false;
            waiter_request = true;
            waiter_in_flight = true;
            waiter_cv.notify_one();
        }
    }

    void release_d3d_resources() {
        quad_target.release();
        eye_targets[0].release();
        eye_targets[1].release();
        has_eye_image[0] = false;
        has_eye_image[1] = false;
        pose_locked_valid = false;
        if (copy_srv_srgb) { copy_srv_srgb->Release(); copy_srv_srgb = nullptr; }
        if (copy_srv_unorm) { copy_srv_unorm->Release(); copy_srv_unorm = nullptr; }
        if (copy_tex) { copy_tex->Release(); copy_tex = nullptr; }
        copy_w = 0;
        copy_h = 0;
        copy_fmt = DXGI_FORMAT_UNKNOWN;
        copy_srv_srgb_fmt = DXGI_FORMAT_UNKNOWN;
        copy_srv_unorm_fmt = DXGI_FORMAT_UNKNOWN;
        release_hud_resources();
        release_menu_resources();
        if (blit_vs) { blit_vs->Release(); blit_vs = nullptr; }
        if (blit_ps) { blit_ps->Release(); blit_ps = nullptr; }
        if (blit_cb) { blit_cb->Release(); blit_cb = nullptr; }
        if (blit_sampler) { blit_sampler->Release(); blit_sampler = nullptr; }
        if (blit_rs) { blit_rs->Release(); blit_rs = nullptr; }
        if (blit_ds) { blit_ds->Release(); blit_ds = nullptr; }
        if (blit_blend) { blit_blend->Release(); blit_blend = nullptr; }
    }

    void release_hud_resources() {
        if (hud_copy_srv_srgb) { hud_copy_srv_srgb->Release(); hud_copy_srv_srgb = nullptr; }
        if (hud_copy_srv_unorm) { hud_copy_srv_unorm->Release(); hud_copy_srv_unorm = nullptr; }
        if (hud_copy_tex) { hud_copy_tex->Release(); hud_copy_tex = nullptr; }
        hud_copy_w = 0;
        hud_copy_h = 0;
        hud_copy_fmt = DXGI_FORMAT_UNKNOWN;
        hud_cleared_frames.store(0, std::memory_order_relaxed);
        hud_active_last_frame.store(false, std::memory_order_relaxed);
        hud_clear_armed.store(false, std::memory_order_relaxed);
    }

    void release_menu_resources() {
        if (menu_srv_srgb) { menu_srv_srgb->Release(); menu_srv_srgb = nullptr; }
        if (menu_srv_unorm) { menu_srv_unorm->Release(); menu_srv_unorm = nullptr; }
        if (menu_tex) { menu_tex->Release(); menu_tex = nullptr; }
        menu_tex_w = 0;
        menu_tex_h = 0;
        menu_uploaded_version = 0;
    }

    bool ensure_menu_texture(ID3D11Device* dev,
                             ID3D11DeviceContext* ctx,
                             uint32_t& out_w,
                             uint32_t& out_h) {
        std::vector<uint8_t> upload_pixels;
        uint32_t want_w = 0;
        uint32_t want_h = 0;
        uint32_t want_ver = 0;
        bool visible = false;
        {
            std::lock_guard<std::mutex> ml(menu_mutex);
            visible = menu_visible;
            want_w = menu_staged_w;
            want_h = menu_staged_h;
            want_ver = menu_staged_version;
            if (visible && want_w > 0 && want_h > 0 &&
                (want_ver != menu_uploaded_version || !menu_tex ||
                 menu_tex_w != want_w || menu_tex_h != want_h)) {
                upload_pixels = menu_staged_rgba;
            }
        }
        if (!visible || want_w == 0 || want_h == 0) {
            return false;
        }

        if (!menu_tex || menu_tex_w != want_w || menu_tex_h != want_h ||
            !menu_srv_srgb || !menu_srv_unorm) {
            release_menu_resources();
            D3D11_TEXTURE2D_DESC td{};
            td.Width = want_w;
            td.Height = want_h;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(dev->CreateTexture2D(&td, nullptr, &menu_tex))) {
                return false;
            }
            D3D11_SHADER_RESOURCE_VIEW_DESC srvd_srgb{};
            srvd_srgb.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
            srvd_srgb.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            srvd_srgb.Texture2D.MipLevels = 1;
            D3D11_SHADER_RESOURCE_VIEW_DESC srvd_unorm = srvd_srgb;
            srvd_unorm.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            if (FAILED(dev->CreateShaderResourceView(menu_tex, &srvd_srgb, &menu_srv_srgb)) ||
                FAILED(dev->CreateShaderResourceView(menu_tex, &srvd_unorm, &menu_srv_unorm))) {
                release_menu_resources();
                return false;
            }
            menu_tex_w = want_w;
            menu_tex_h = want_h;
            menu_uploaded_version = 0;
        }

        if (!upload_pixels.empty() && upload_pixels.size() >= static_cast<size_t>(want_w) * want_h * 4u) {
            ctx->UpdateSubresource(menu_tex, 0, nullptr, upload_pixels.data(), want_w * 4u, 0u);
            menu_uploaded_version = want_ver;
        }

        out_w = menu_tex_w;
        out_h = menu_tex_h;
        return (menu_srv_srgb != nullptr && menu_srv_unorm != nullptr);
    }

    math::Vec3 effective_anchor(const math::Vec3& raw_anchor) const {
        return {
            raw_anchor.x,
            raw_anchor.y - height_offset_m_cfg.load(std::memory_order_relaxed),
            raw_anchor.z,
        };
    }

    // Must be called with cam_mutex locked.
    bool resolve_primary_hand_locked(const HandSet& hands,
                                     float hand_pitch_offset_deg,
                                     math::Vec3& out_pos,
                                     math::Quat& out_orient,
                                     bool& out_two_handed,
                                     bool& out_left_handed) const {
        const bool lh = left_handed_cfg.load(std::memory_order_relaxed);
        const int primary = lh ? 0 : 1;
        const int support = 1 - primary;
        out_left_handed = lh;
        out_two_handed = false;
        if (!hands.valid[primary]) {
            return false;
        }
        out_pos = hands.pos[primary];
        math::Quat base_q = hands.orient[primary];

        if (two_handed_grip_cfg.load(std::memory_order_relaxed) &&
            hands.valid[support] &&
            hands.grip[support] > 0.55f) {
            math::Quat two_q{};
            if (math::compute_two_handed_aim_quat(
                    hands.pos[primary], hands.orient[primary],
                    hands.pos[support], two_q, 0.10f, 0.65f)) {
                base_q = two_q;
                out_two_handed = true;
            }
        }

        if (!out_two_handed) {
            constexpr float kDegToRad = 0.017453292519943295f;
            const float clamped_trim = std::clamp(hand_pitch_offset_deg, -45.0f, 45.0f);
            if (std::fabs(clamped_trim) > 1e-3f) {
                base_q = math::normalize(math::mul(base_q, math::quat_from_pitch_rad(clamped_trim * kDegToRad)));
            }
        }
        out_orient = base_q;
        return true;
    }

    bool capture_hud_from_backbuffer(ID3D11Device* dev,
                                     ID3D11DeviceContext* ctx,
                                     ID3D11Texture2D* backbuffer,
                                     const D3D11_TEXTURE2D_DESC& bb_desc) {
        if (!dev || !ctx || !backbuffer || bb_desc.Width == 0 || bb_desc.Height == 0) {
            return false;
        }
        if (!hud_copy_tex || hud_copy_w != bb_desc.Width || hud_copy_h != bb_desc.Height ||
            hud_copy_fmt != bb_desc.Format || !hud_copy_srv_srgb || !hud_copy_srv_unorm) {
            if (hud_copy_srv_srgb) { hud_copy_srv_srgb->Release(); hud_copy_srv_srgb = nullptr; }
            if (hud_copy_srv_unorm) { hud_copy_srv_unorm->Release(); hud_copy_srv_unorm = nullptr; }
            if (hud_copy_tex) { hud_copy_tex->Release(); hud_copy_tex = nullptr; }

            D3D11_TEXTURE2D_DESC td = bb_desc;
            td.Format = make_typeless_format(bb_desc.Format);
            td.SampleDesc.Count = 1;
            td.SampleDesc.Quality = 0;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            td.CPUAccessFlags = 0;
            td.MiscFlags = 0;

            if (FAILED(dev->CreateTexture2D(&td, nullptr, &hud_copy_tex))) {
                return false;
            }
            D3D11_SHADER_RESOURCE_VIEW_DESC srvd_srgb{};
            srvd_srgb.Format = make_srv_format(td.Format, true);
            srvd_srgb.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            srvd_srgb.Texture2D.MipLevels = 1;

            D3D11_SHADER_RESOURCE_VIEW_DESC srvd_unorm = srvd_srgb;
            srvd_unorm.Format = make_srv_format(td.Format, false);

            if (FAILED(dev->CreateShaderResourceView(hud_copy_tex, &srvd_srgb, &hud_copy_srv_srgb)) ||
                FAILED(dev->CreateShaderResourceView(hud_copy_tex, &srvd_unorm, &hud_copy_srv_unorm))) {
                release_hud_resources();
                return false;
            }
            hud_copy_w = bb_desc.Width;
            hud_copy_h = bb_desc.Height;
            hud_copy_fmt = bb_desc.Format;
            log::write("xr: HUD capture buffer ready %ux%u bbFmt=%d",
                       hud_copy_w, hud_copy_h, static_cast<int>(bb_desc.Format));
        }

        if (bb_desc.SampleDesc.Count > 1) {
            ctx->ResolveSubresource(hud_copy_tex, 0, backbuffer, 0, make_srv_format(bb_desc.Format, false));
        } else {
            ctx->CopyResource(hud_copy_tex, backbuffer);
        }
        return true;
    }

    bool ensure_blitter(ID3D11Device* dev) {
        if (blit_vs && blit_ps && blit_cb && blit_sampler && blit_rs && blit_ds && blit_blend) {
            return true;
        }
        D3DCompileFn compile = resolve_d3d_compile();
        if (!compile) {
            last_error = "D3DCompile not available";
            log::write("xr: %s", last_error.c_str());
            return false;
        }

        ID3DBlob* vs_blob = nullptr;
        ID3DBlob* ps_blob = nullptr;
        ID3DBlob* err_blob = nullptr;
        if (FAILED(compile(kBlitVS, std::strlen(kBlitVS), "blit_vs", nullptr, nullptr,
                           "main", "vs_5_0", 0, 0, &vs_blob, &err_blob))) {
            if (err_blob) {
                log::write("xr: VS compile failed: %s", static_cast<const char*>(err_blob->GetBufferPointer()));
                err_blob->Release();
            }
            return false;
        }
        if (err_blob) { err_blob->Release(); err_blob = nullptr; }

        if (FAILED(compile(kBlitPS, std::strlen(kBlitPS), "blit_ps", nullptr, nullptr,
                           "main", "ps_5_0", 0, 0, &ps_blob, &err_blob))) {
            if (err_blob) {
                log::write("xr: PS compile failed: %s", static_cast<const char*>(err_blob->GetBufferPointer()));
                err_blob->Release();
            }
            vs_blob->Release();
            return false;
        }
        if (err_blob) { err_blob->Release(); err_blob = nullptr; }

        const HRESULT hr_vs = dev->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), nullptr, &blit_vs);
        const HRESULT hr_ps = dev->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(), nullptr, &blit_ps);
        vs_blob->Release();
        ps_blob->Release();
        if (FAILED(hr_vs) || FAILED(hr_ps)) {
            return false;
        }

        D3D11_SAMPLER_DESC samp{};
        samp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        samp.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
        samp.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
        samp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        samp.MaxLOD = D3D11_FLOAT32_MAX;
        dev->CreateSamplerState(&samp, &blit_sampler);

        D3D11_RASTERIZER_DESC rs{};
        rs.FillMode = D3D11_FILL_SOLID;
        rs.CullMode = D3D11_CULL_NONE;
        rs.DepthClipEnable = TRUE;
        dev->CreateRasterizerState(&rs, &blit_rs);

        D3D11_DEPTH_STENCIL_DESC ds{};
        ds.DepthEnable = FALSE;
        ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        dev->CreateDepthStencilState(&ds, &blit_ds);

        D3D11_BLEND_DESC bd{};
        bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        dev->CreateBlendState(&bd, &blit_blend);

        if (!blit_cb) {
            D3D11_BUFFER_DESC cbd{};
            cbd.ByteWidth = 144;
            cbd.Usage = D3D11_USAGE_DYNAMIC;
            cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            dev->CreateBuffer(&cbd, nullptr, &blit_cb);
        }

        return blit_vs && blit_ps && blit_cb && blit_sampler && blit_rs && blit_ds && blit_blend;
    }

    bool init_openxr(ID3D11Device* dev) {
        const auto now = std::chrono::steady_clock::now();
        if (last_retry.time_since_epoch().count() != 0 &&
            std::chrono::duration_cast<std::chrono::milliseconds>(now - last_retry).count() < 2000) {
            return false;
        }
        last_retry = now;

        if (instance == XR_NULL_HANDLE) {
            uint32_t ext_count = 0;
            xrEnumerateInstanceExtensionProperties(nullptr, 0, &ext_count, nullptr);
            std::vector<XrExtensionProperties> exts(ext_count, {XR_TYPE_EXTENSION_PROPERTIES});
            if (ext_count > 0) {
                xrEnumerateInstanceExtensionProperties(nullptr, ext_count, &ext_count, exts.data());
            }
            bool has_d3d11 = false;
            for (const auto& e : exts) {
                if (std::strcmp(e.extensionName, XR_KHR_D3D11_ENABLE_EXTENSION_NAME) == 0) {
                    has_d3d11 = true;
                    break;
                }
            }
            if (!has_d3d11) {
                last_error = "OpenXR runtime missing XR_KHR_D3D11_enable";
                log::write("xr: %s", last_error.c_str());
                return false;
            }

            std::vector<const char*> enabled_exts;
            enabled_exts.push_back(XR_KHR_D3D11_ENABLE_EXTENSION_NAME);
            const char* optional_profile_exts[] = {
                "XR_META_touch_controller_plus",
                "XR_FB_touch_controller_pro",
                "XR_BD_controller_interaction",
                "XR_HTC_vive_cosmos_controller_interaction",
                "XR_EXT_hp_mixed_reality_controller",
                "XR_VALVE_frame_controller_interaction",
            };
            frame_controller_ext_enabled = false;
            for (const char* opt : optional_profile_exts) {
                for (const auto& e : exts) {
                    if (std::strcmp(e.extensionName, opt) == 0) {
                        enabled_exts.push_back(opt);
                        if (std::strcmp(opt, "XR_VALVE_frame_controller_interaction") == 0) {
                            frame_controller_ext_enabled = true;
                        }
                        log::write("xr: enabling optional controller extension %s", opt);
                        break;
                    }
                }
            }
            XrInstanceCreateInfo ici{XR_TYPE_INSTANCE_CREATE_INFO};
            std::strncpy(ici.applicationInfo.applicationName, "SWBF2015-VR", XR_MAX_APPLICATION_NAME_SIZE - 1);
            ici.applicationInfo.applicationVersion = 1;
            std::strncpy(ici.applicationInfo.engineName, "Frostbite3", XR_MAX_ENGINE_NAME_SIZE - 1);
            ici.applicationInfo.engineVersion = 3;
            ici.applicationInfo.apiVersion = XR_API_VERSION_1_0;
            ici.enabledExtensionCount = static_cast<uint32_t>(enabled_exts.size());
            ici.enabledExtensionNames = enabled_exts.data();

            const XrResult r = xrCreateInstance(&ici, &instance);
            if (XR_FAILED(r)) {
                last_error = "xrCreateInstance failed: " + xr_err_str(XR_NULL_HANDLE, r);
                log::write("xr: %s", last_error.c_str());
                return false;
            }

            XrInstanceProperties ip{XR_TYPE_INSTANCE_PROPERTIES};
            if (XR_SUCCEEDED(xrGetInstanceProperties(instance, &ip))) {
                char ver[128]{};
                std::snprintf(ver, sizeof(ver), "%s %u.%u.%u",
                              ip.runtimeName,
                              XR_VERSION_MAJOR(ip.runtimeVersion),
                              XR_VERSION_MINOR(ip.runtimeVersion),
                              XR_VERSION_PATCH(ip.runtimeVersion));
                runtime_name = ver;
                log::write("xr: runtime=%s", runtime_name.c_str());
            }
        }

        if (system_id == XR_NULL_SYSTEM_ID) {
            XrSystemGetInfo sgi{XR_TYPE_SYSTEM_GET_INFO};
            sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
            const XrResult r = xrGetSystem(instance, &sgi, &system_id);
            if (XR_FAILED(r)) {
                last_error = "xrGetSystem: " + xr_err_str(instance, r);
                log::write("xr: %s (headset asleep/disconnected; will retry)", last_error.c_str());
                return false;
            }

            XrSystemProperties sp{XR_TYPE_SYSTEM_PROPERTIES};
            if (XR_SUCCEEDED(xrGetSystemProperties(instance, system_id, &sp))) {
                system_name = sp.systemName;
                max_swap_w = sp.graphicsProperties.maxSwapchainImageWidth;
                max_swap_h = sp.graphicsProperties.maxSwapchainImageHeight;
                log::write("xr: system='%s' vendor=0x%X maxSwapchain=%ux%u",
                           system_name.c_str(), sp.vendorId, max_swap_w, max_swap_h);
            }

            uint32_t view_count = 0;
            xrEnumerateViewConfigurationViews(instance, system_id,
                                              XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                                              0, &view_count, nullptr);
            if (view_count > 0) {
                std::vector<XrViewConfigurationView> views(view_count, {XR_TYPE_VIEW_CONFIGURATION_VIEW});
                xrEnumerateViewConfigurationViews(instance, system_id,
                                                  XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                                                  view_count, &view_count, views.data());
                rec_eye_w = views[0].recommendedImageRectWidth;
                rec_eye_h = views[0].recommendedImageRectHeight;
                log::write("xr: recommended per-eye resolution %ux%u (views=%u)",
                           rec_eye_w, rec_eye_h, view_count);
            }
        }

        PFN_xrGetD3D11GraphicsRequirementsKHR pfn_reqs = nullptr;
        xrGetInstanceProcAddr(instance, "xrGetD3D11GraphicsRequirementsKHR",
                              reinterpret_cast<PFN_xrVoidFunction*>(&pfn_reqs));
        if (!pfn_reqs) {
            last_error = "xrGetD3D11GraphicsRequirementsKHR missing";
            log::write("xr: %s", last_error.c_str());
            return false;
        }

        XrGraphicsRequirementsD3D11KHR reqs{XR_TYPE_GRAPHICS_REQUIREMENTS_D3D11_KHR};
        const XrResult r_req = pfn_reqs(instance, system_id, &reqs);
        if (XR_FAILED(r_req)) {
            last_error = "xrGetD3D11GraphicsRequirementsKHR failed: " + xr_err_str(instance, r_req);
            log::write("xr: %s", last_error.c_str());
            return false;
        }

        IDXGIDevice* dxgi_dev = nullptr;
        if (SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgi_dev))) && dxgi_dev) {
            IDXGIAdapter* adapter = nullptr;
            if (SUCCEEDED(dxgi_dev->GetAdapter(&adapter)) && adapter) {
                DXGI_ADAPTER_DESC desc{};
                if (SUCCEEDED(adapter->GetDesc(&desc))) {
                    const bool luid_match = (desc.AdapterLuid.LowPart == reqs.adapterLuid.LowPart &&
                                             desc.AdapterLuid.HighPart == reqs.adapterLuid.HighPart);
                    log::write("xr: OpenXR LUID=%08X:%08X | D3D11 LUID=%08X:%08X (match=%d)",
                               reqs.adapterLuid.HighPart, reqs.adapterLuid.LowPart,
                               desc.AdapterLuid.HighPart, desc.AdapterLuid.LowPart,
                               luid_match ? 1 : 0);
                }
                adapter->Release();
            }
            dxgi_dev->Release();
        }

        XrGraphicsBindingD3D11KHR binding{XR_TYPE_GRAPHICS_BINDING_D3D11_KHR};
        binding.device = dev;

        XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO};
        sci.next = &binding;
        sci.systemId = system_id;

        const XrResult r_sess = xrCreateSession(instance, &sci, &session);
        if (XR_FAILED(r_sess)) {
            last_error = "xrCreateSession failed: " + xr_err_str(instance, r_sess);
            log::write("xr: %s", last_error.c_str());
            return false;
        }

        XrReferenceSpaceCreateInfo rsci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
        rsci.poseInReferenceSpace.orientation.w = 1.0f;
        rsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
        xrCreateReferenceSpace(session, &rsci, &local_space);

        rsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
        xrCreateReferenceSpace(session, &rsci, &view_space);

        const bool is_krvr = (runtime_name.find("KRVR") != std::string::npos);
        actions.create(instance, session, frame_controller_ext_enabled, !is_krvr);

        initialized = true;
        last_error.clear();
        log::write("xr: session initialized cleanly");
        return true;
    }

    void poll_events() {
        XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
        while (xrPollEvent(instance, &ev) == XR_SUCCESS) {
            if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
                const auto* sc = reinterpret_cast<const XrEventDataSessionStateChanged*>(&ev);
                session_state = sc->state;
                log::write("xr: session state -> %d", static_cast<int>(session_state));
                if (session_state == XR_SESSION_STATE_READY && !session_running) {
                    XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO};
                    bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                    if (XR_SUCCEEDED(xrBeginSession(session, &bi))) {
                        session_running = true;
                        start_waiter();
                        log::write("xr: xrBeginSession succeeded");
                        actions.log_current_profiles(instance, session);
                    }
                } else if (session_state == XR_SESSION_STATE_STOPPING && session_running) {
                    actions.stop_haptics(session);
                    stop_waiter();
                    xrEndSession(session);
                    session_running = false;
                    log::write("xr: xrEndSession called");
                } else if (session_state == XR_SESSION_STATE_EXITING ||
                           session_state == XR_SESSION_STATE_LOSS_PENDING) {
                    stop_waiter();
                    session_running = false;
                }
            } else if (ev.type == XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED) {
                actions.log_current_profiles(instance, session);
            }
            ev = {XR_TYPE_EVENT_DATA_BUFFER};
        }
    }

    bool blit_backbuffer(ID3D11Device* dev,
                         ID3D11DeviceContext* ctx,
                         ID3D11Texture2D* backbuffer,
                         ID3D11RenderTargetView* target_rtv,
                         DXGI_FORMAT target_format,
                         uint32_t w,
                         uint32_t h,
                         float sharpen,
                         float uv_scale_x = 1.0f,
                         float uv_offset_x = 0.0f,
                         bool draw_reticle = false,
                         float reticle_u = 0.5f,
                         float reticle_v = 0.5f,
                         bool skip_copy = false,
                         float reticle_mode = 0.0f,
                         const HudOverlayParams* hud_params = nullptr,
                         const MenuOverlayParams* menu_params = nullptr,
                         float vignette_strength = 0.0f) {
        if (!ensure_blitter(dev)) {
            return false;
        }

        D3D11_TEXTURE2D_DESC bb_desc{};
        backbuffer->GetDesc(&bb_desc);
        const bool want_srgb = is_srgb_format(target_format);
        bool copy_tex_created = false;

        if (!copy_tex || copy_w != bb_desc.Width || copy_h != bb_desc.Height ||
            copy_fmt != bb_desc.Format || !copy_srv_srgb || !copy_srv_unorm) {
            if (copy_srv_srgb) { copy_srv_srgb->Release(); copy_srv_srgb = nullptr; }
            if (copy_srv_unorm) { copy_srv_unorm->Release(); copy_srv_unorm = nullptr; }
            if (copy_tex) { copy_tex->Release(); copy_tex = nullptr; }

            D3D11_TEXTURE2D_DESC td = bb_desc;
            td.Format = make_typeless_format(bb_desc.Format);
            td.SampleDesc.Count = 1;
            td.SampleDesc.Quality = 0;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            td.CPUAccessFlags = 0;
            td.MiscFlags = 0;

            if (FAILED(dev->CreateTexture2D(&td, nullptr, &copy_tex))) {
                return false;
            }
            D3D11_SHADER_RESOURCE_VIEW_DESC srvd_srgb{};
            srvd_srgb.Format = make_srv_format(td.Format, true);
            srvd_srgb.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            srvd_srgb.Texture2D.MipLevels = 1;

            D3D11_SHADER_RESOURCE_VIEW_DESC srvd_unorm = srvd_srgb;
            srvd_unorm.Format = make_srv_format(td.Format, false);

            if (FAILED(dev->CreateShaderResourceView(copy_tex, &srvd_srgb, &copy_srv_srgb)) ||
                FAILED(dev->CreateShaderResourceView(copy_tex, &srvd_unorm, &copy_srv_unorm))) {
                if (copy_srv_srgb) { copy_srv_srgb->Release(); copy_srv_srgb = nullptr; }
                if (copy_srv_unorm) { copy_srv_unorm->Release(); copy_srv_unorm = nullptr; }
                copy_tex->Release();
                copy_tex = nullptr;
                return false;
            }
            copy_w = bb_desc.Width;
            copy_h = bb_desc.Height;
            copy_fmt = bb_desc.Format;
            copy_srv_srgb_fmt = srvd_srgb.Format;
            copy_srv_unorm_fmt = srvd_unorm.Format;
            copy_tex_created = true;
            log::write("xr: blit copy target %ux%u bbFmt=%d srvSrgb=%d srvUnorm=%d targetFmt=%d",
                       copy_w, copy_h, static_cast<int>(bb_desc.Format),
                       static_cast<int>(copy_srv_srgb_fmt), static_cast<int>(copy_srv_unorm_fmt),
                       static_cast<int>(target_format));
        }

        ID3D11ShaderResourceView* active_srv = want_srgb ? copy_srv_srgb : copy_srv_unorm;
        const DXGI_FORMAT active_srv_fmt = want_srgb ? copy_srv_srgb_fmt : copy_srv_unorm_fmt;

        if (!skip_copy || copy_tex_created) {
            if (bb_desc.SampleDesc.Count > 1) {
                ctx->ResolveSubresource(copy_tex, 0, backbuffer, 0, make_srv_format(bb_desc.Format, false));
            } else {
                ctx->CopyResource(copy_tex, backbuffer);
            }
        }

        ID3D11RenderTargetView* saved_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
        ID3D11DepthStencilView* saved_dsv = nullptr;
        ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, saved_rtvs, &saved_dsv);

        UINT num_vp = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
        D3D11_VIEWPORT saved_vps[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
        ctx->RSGetViewports(&num_vp, saved_vps);

        UINT num_sc = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
        D3D11_RECT saved_scs[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
        ctx->RSGetScissorRects(&num_sc, saved_scs);

        ID3D11BlendState* saved_blend = nullptr;
        FLOAT saved_blend_factor[4]{};
        UINT saved_sample_mask = 0xFFFFFFFF;
        ctx->OMGetBlendState(&saved_blend, saved_blend_factor, &saved_sample_mask);

        ID3D11DepthStencilState* saved_ds = nullptr;
        UINT saved_stencil_ref = 0;
        ctx->OMGetDepthStencilState(&saved_ds, &saved_stencil_ref);

        ID3D11RasterizerState* saved_rs = nullptr;
        ctx->RSGetState(&saved_rs);

        ID3D11VertexShader* saved_vs = nullptr;
        ID3D11ClassInstance* vs_inst[8]{};
        UINT vs_cnt = 8;
        ctx->VSGetShader(&saved_vs, vs_inst, &vs_cnt);

        ID3D11PixelShader* saved_ps = nullptr;
        ID3D11ClassInstance* ps_inst[8]{};
        UINT ps_cnt = 8;
        ctx->PSGetShader(&saved_ps, ps_inst, &ps_cnt);

        ID3D11GeometryShader* saved_gs = nullptr;
        ID3D11ClassInstance* gs_inst[8]{};
        UINT gs_cnt = 8;
        ctx->GSGetShader(&saved_gs, gs_inst, &gs_cnt);

        ID3D11HullShader* saved_hs = nullptr;
        ID3D11ClassInstance* hs_inst[8]{};
        UINT hs_cnt = 8;
        ctx->HSGetShader(&saved_hs, hs_inst, &hs_cnt);

        ID3D11DomainShader* saved_ds_sh = nullptr;
        ID3D11ClassInstance* ds_inst[8]{};
        UINT ds_cnt = 8;
        ctx->DSGetShader(&saved_ds_sh, ds_inst, &ds_cnt);

        ID3D11ShaderResourceView* saved_srvs[3]{nullptr, nullptr, nullptr};
        ctx->PSGetShaderResources(0, 3, saved_srvs);

        ID3D11SamplerState* saved_samp = nullptr;
        ctx->PSGetSamplers(0, 1, &saved_samp);

        ID3D11Buffer* saved_cb = nullptr;
        ctx->PSGetConstantBuffers(0, 1, &saved_cb);

        ID3D11InputLayout* saved_il = nullptr;
        ctx->IAGetInputLayout(&saved_il);

        D3D11_PRIMITIVE_TOPOLOGY saved_topo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
        ctx->IAGetPrimitiveTopology(&saved_topo);

        struct BlitParamsCB {
            float sharpness;
            float inv_w;
            float inv_h;
            float use_bicubic;
            float is_linear;
            float uv_scale_x;
            float uv_offset_x;
            float uv_min_u;
            float uv_max_u;
            float reticle_enable;
            float reticle_u;
            float reticle_v;
            float reticle_aspect;
            float reticle_scale;
            float reticle_mode;
            float hud_enable;
            float hud_tan_l;
            float hud_tan_r;
            float hud_tan_u;
            float hud_tan_d;
            float hud_eye_shift_x;
            float hud_inv_span_w;
            float hud_inv_span_h;
            float hud_aspect;
            float hud_mask_center;
            float hud_menu_dim;
            float vignette_strength;
            float reticle_style;
            float menu_enable;
            float menu_inv_span_w;
            float menu_inv_span_h;
            float menu_eye_shift_x;
            float hud_opacity;
            float pad0;
            float pad1;
            float pad2;
        };
        static_assert(sizeof(BlitParamsCB) == 144, "BlitParamsCB must match 144-byte HLSL cbuffer");

        ID3D11ShaderResourceView* active_hud_srv = nullptr;
        if (hud_params != nullptr) {
            active_hud_srv = want_srgb ? hud_params->srv_srgb : hud_params->srv_unorm;
        }
        const bool hud_on = (hud_params != nullptr && active_hud_srv != nullptr);

        ID3D11ShaderResourceView* active_menu_srv = nullptr;
        if (menu_params != nullptr) {
            active_menu_srv = want_srgb ? menu_params->srv_srgb : menu_params->srv_unorm;
        }
        const bool menu_on = (menu_params != nullptr && active_menu_srv != nullptr);

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(ctx->Map(blit_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            auto* cb = reinterpret_cast<BlitParamsCB*>(mapped.pData);
            const float inv_w = 1.0f / static_cast<float>(std::max(1u, copy_w));
            const float inv_h = 1.0f / static_cast<float>(std::max(1u, copy_h));
            const uint32_t src_region_w = static_cast<uint32_t>(std::lround(copy_w * uv_scale_x));
            cb->sharpness = std::clamp(sharpen, 0.0f, 1.0f);
            cb->inv_w = inv_w;
            cb->inv_h = inv_h;
            cb->use_bicubic = (w > static_cast<uint32_t>(std::lround(src_region_w * 1.05f)) ||
                               h > static_cast<uint32_t>(std::lround(copy_h * 1.05f))) ? 1.0f : 0.0f;
            cb->is_linear = is_srgb_format(active_srv_fmt) ? 1.0f : 0.0f;
            cb->uv_scale_x = uv_scale_x;
            cb->uv_offset_x = uv_offset_x;
            cb->uv_min_u = uv_offset_x + 0.5f * inv_w;
            cb->uv_max_u = uv_offset_x + uv_scale_x - 0.5f * inv_w;
            cb->reticle_enable = draw_reticle ? 1.0f : 0.0f;
            cb->reticle_u = reticle_u;
            cb->reticle_v = reticle_v;
            cb->reticle_aspect = static_cast<float>(w) / static_cast<float>(std::max(1u, h));
            cb->reticle_scale = std::clamp(reticle_scale_cfg.load(std::memory_order_relaxed), 0.25f, 2.0f);
            cb->reticle_mode = reticle_mode;
            cb->hud_enable = hud_on ? 1.0f : 0.0f;
            if (hud_on) {
                cb->hud_tan_l = hud_params->tan_l;
                cb->hud_tan_r = hud_params->tan_r;
                cb->hud_tan_u = hud_params->tan_u;
                cb->hud_tan_d = hud_params->tan_d;
                cb->hud_eye_shift_x = hud_params->eye_shift_x;
                cb->hud_inv_span_w = hud_params->inv_span_w;
                cb->hud_inv_span_h = hud_params->inv_span_h;
                cb->hud_aspect = hud_params->aspect;
                cb->hud_mask_center = hud_params->mask_center ? 1.0f : 0.0f;
                cb->hud_menu_dim = hud_params->menu_dim;
            } else {
                cb->hud_tan_l = menu_on ? menu_params->tan_l : -1.0f;
                cb->hud_tan_r = menu_on ? menu_params->tan_r : 1.0f;
                cb->hud_tan_u = menu_on ? menu_params->tan_u : 1.0f;
                cb->hud_tan_d = menu_on ? menu_params->tan_d : -1.0f;
                cb->hud_eye_shift_x = 0.0f;
                cb->hud_inv_span_w = 0.5f;
                cb->hud_inv_span_h = 0.5f;
                cb->hud_aspect = 1.7777778f;
                cb->hud_mask_center = 0.0f;
                cb->hud_menu_dim = 0.0f;
            }
            cb->vignette_strength = std::clamp(vignette_strength, 0.0f, 0.90f);
            cb->reticle_style = static_cast<float>(reticle_style_cfg.load(std::memory_order_relaxed));
            cb->menu_enable = menu_on ? 1.0f : 0.0f;
            if (menu_on) {
                cb->menu_inv_span_w = menu_params->inv_span_w;
                cb->menu_inv_span_h = menu_params->inv_span_h;
                cb->menu_eye_shift_x = menu_params->eye_shift_x;
            } else {
                cb->menu_inv_span_w = 0.5f;
                cb->menu_inv_span_h = 0.5f;
                cb->menu_eye_shift_x = 0.0f;
            }
            cb->hud_opacity = hud_on ? std::clamp(hud_params->opacity, 0.2f, 1.0f) : 1.0f;
            cb->pad0 = 0.0f;
            cb->pad1 = 0.0f;
            cb->pad2 = 0.0f;
            ctx->Unmap(blit_cb, 0);
        }

        D3D11_VIEWPORT vp{};
        vp.Width = static_cast<float>(w);
        vp.Height = static_cast<float>(h);
        vp.MaxDepth = 1.0f;

        ID3D11ShaderResourceView* bind_srvs[3] = {active_srv, active_hud_srv, active_menu_srv};
        ctx->OMSetRenderTargets(1, &target_rtv, nullptr);
        ctx->RSSetViewports(1, &vp);
        ctx->RSSetScissorRects(0, nullptr);
        ctx->OMSetBlendState(blit_blend, nullptr, 0xFFFFFFFF);
        ctx->OMSetDepthStencilState(blit_ds, 0);
        ctx->RSSetState(blit_rs);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(blit_vs, nullptr, 0);
        ctx->GSSetShader(nullptr, nullptr, 0);
        ctx->HSSetShader(nullptr, nullptr, 0);
        ctx->DSSetShader(nullptr, nullptr, 0);
        ctx->PSSetShader(blit_ps, nullptr, 0);
        ctx->PSSetShaderResources(0, 3, bind_srvs);
        ctx->PSSetSamplers(0, 1, &blit_sampler);
        ctx->PSSetConstantBuffers(0, 1, &blit_cb);
        ctx->Draw(3, 0);

        ID3D11ShaderResourceView* null_srvs[3] = {nullptr, nullptr, nullptr};
        ctx->PSSetShaderResources(0, 3, null_srvs);

        ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, saved_rtvs, saved_dsv);
        ctx->RSSetViewports(num_vp, saved_vps);
        ctx->RSSetScissorRects(num_sc, saved_scs);
        ctx->OMSetBlendState(saved_blend, saved_blend_factor, saved_sample_mask);
        ctx->OMSetDepthStencilState(saved_ds, saved_stencil_ref);
        ctx->RSSetState(saved_rs);
        ctx->VSSetShader(saved_vs, vs_inst, vs_cnt);
        ctx->GSSetShader(saved_gs, gs_inst, gs_cnt);
        ctx->HSSetShader(saved_hs, hs_inst, hs_cnt);
        ctx->DSSetShader(saved_ds_sh, ds_inst, ds_cnt);
        ctx->PSSetShader(saved_ps, ps_inst, ps_cnt);
        ctx->PSSetShaderResources(0, 3, saved_srvs);
        ctx->PSSetSamplers(0, 1, &saved_samp);
        ctx->PSSetConstantBuffers(0, 1, &saved_cb);
        ctx->IASetInputLayout(saved_il);
        ctx->IASetPrimitiveTopology(saved_topo);

        for (auto* rtv : saved_rtvs) { if (rtv) rtv->Release(); }
        if (saved_dsv) saved_dsv->Release();
        if (saved_blend) saved_blend->Release();
        if (saved_ds) saved_ds->Release();
        if (saved_rs) saved_rs->Release();
        if (saved_vs) saved_vs->Release();
        for (UINT i = 0; i < vs_cnt; ++i) { if (vs_inst[i]) vs_inst[i]->Release(); }
        if (saved_ps) saved_ps->Release();
        for (UINT i = 0; i < ps_cnt; ++i) { if (ps_inst[i]) ps_inst[i]->Release(); }
        if (saved_gs) saved_gs->Release();
        for (UINT i = 0; i < gs_cnt; ++i) { if (gs_inst[i]) gs_inst[i]->Release(); }
        if (saved_hs) saved_hs->Release();
        for (UINT i = 0; i < hs_cnt; ++i) { if (hs_inst[i]) hs_inst[i]->Release(); }
        if (saved_ds_sh) saved_ds_sh->Release();
        for (UINT i = 0; i < ds_cnt; ++i) { if (ds_inst[i]) ds_inst[i]->Release(); }
        if (saved_srvs[0]) saved_srvs[0]->Release();
        if (saved_srvs[1]) saved_srvs[1]->Release();
        if (saved_srvs[2]) saved_srvs[2]->Release();
        if (saved_samp) saved_samp->Release();
        if (saved_cb) saved_cb->Release();
        if (saved_il) saved_il->Release();

        return true;
    }

    bool blit_to_swapchain(SwapchainTarget& target,
                           ID3D11Device* dev,
                           ID3D11DeviceContext* ctx,
                           ID3D11Texture2D* backbuffer,
                           float sharpen,
                           float uv_scale_x = 1.0f,
                           float uv_offset_x = 0.0f,
                           bool draw_reticle = false,
                           float reticle_u = 0.5f,
                           float reticle_v = 0.5f,
                           bool skip_copy = false,
                           float reticle_mode = 0.0f,
                           const HudOverlayParams* hud_params = nullptr,
                           const MenuOverlayParams* menu_params = nullptr,
                           float vignette_strength = 0.0f) {
        uint32_t img_idx = 0;
        XrSwapchainImageAcquireInfo acq{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
        if (XR_FAILED(xrAcquireSwapchainImage(target.swapchain, &acq, &img_idx))) {
            return false;
        }
        bool ok = false;
        XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
        wi.timeout = XR_INFINITE_DURATION;
        if (XR_SUCCEEDED(xrWaitSwapchainImage(target.swapchain, &wi))) {
            ok = blit_backbuffer(dev, ctx, backbuffer, target.rtvs[img_idx], target.format,
                                 target.width, target.height, sharpen,
                                 uv_scale_x, uv_offset_x, draw_reticle, reticle_u, reticle_v,
                                 skip_copy, reticle_mode, hud_params, menu_params, vignette_strength);
            XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
            xrReleaseSwapchainImage(target.swapchain, &ri);
        }
        return ok;
    }

    void mirror_tex_to_backbuffer(ID3D11Device* dev,
                                  ID3D11DeviceContext* ctx,
                                  ID3D11Texture2D* src_tex,
                                  ID3D11Texture2D* backbuffer,
                                  const D3D11_TEXTURE2D_DESC& bb_desc,
                                  const HudOverlayParams* hud_params = nullptr,
                                  const MenuOverlayParams* menu_params = nullptr) {
        ID3D11RenderTargetView* bb_rtv = nullptr;
        DXGI_FORMAT bb_rtv_fmt = make_srv_format(bb_desc.Format, false);
        D3D11_RENDER_TARGET_VIEW_DESC rtvd{};
        rtvd.Format = bb_rtv_fmt;
        rtvd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        HRESULT hr_bb = dev->CreateRenderTargetView(backbuffer, &rtvd, &bb_rtv);
        if (FAILED(hr_bb)) {
            hr_bb = dev->CreateRenderTargetView(backbuffer, nullptr, &bb_rtv);
            bb_rtv_fmt = bb_desc.Format;
        }
        if (SUCCEEDED(hr_bb) && bb_rtv) {
            blit_backbuffer(dev, ctx, src_tex, bb_rtv, bb_rtv_fmt,
                            bb_desc.Width, bb_desc.Height, 0.0f,
                            1.0f, 0.0f, false, 0.5f, 0.5f, true, 0.0f, hud_params, menu_params, 0.0f);
            bb_rtv->Release();
        }
    }

    HeadAimTracking query_head_aim() const {
        HeadAimQueryFn fn;
        {
            std::lock_guard<std::mutex> ql(head_aim_query_mutex);
            fn = head_aim_query;
        }
        return fn ? fn() : HeadAimTracking{};
    }

    bool query_muzzle_origin(math::Vec3& out_offset_m) const {
        MuzzleOriginQueryFn fn;
        {
            std::lock_guard<std::mutex> ql(head_aim_query_mutex);
            fn = muzzle_origin_query;
        }
        return fn ? fn(out_offset_m) : false;
    }
};

XrTheaterSession::Impl& XrTheaterSession::ensure_impl() {
    if (impl_ == nullptr) {
        impl_ = new Impl();
    }
    return *impl_;
}

bool XrTheaterSession::tick_frame(IDXGISwapChain* swap_chain,
                                  ID3D11Device* device,
                                  ID3D11DeviceContext* context,
                                  RenderMode mode,
                                  float width_m,
                                  float distance_m,
                                  float height_m,
                                  float vr_scale,
                                  float ipd_scale,
                                  float vr_sharpen,
                                  ControllerState& out_controllers,
                                  ID3D11Texture2D* const* native_eye_tex,
                                  bool mirror_native_to_desktop) {
    out_controllers = ControllerState{};
    if (!swap_chain || !device || !context) {
        return false;
    }

    const auto t_enter = std::chrono::steady_clock::now();
    Impl& d = ensure_impl();
    std::lock_guard<std::mutex> lock(d.mutex);

    if (!d.initialized && !d.init_openxr(device)) {
        return false;
    }

    d.poll_events();
    if (!d.session_running) {
        std::lock_guard<std::mutex> cl(d.cam_mutex);
        d.cam_active = false;
        return false;
    }

    d.start_waiter();
    {
        std::unique_lock<std::mutex> wl(d.waiter_mutex);
        if (!d.waiter_in_flight && !d.waiter_ready) {
            d.waiter_request = true;
            d.waiter_in_flight = true;
            d.waiter_cv.notify_one();
        }
    }

    const auto t_wait0 = std::chrono::steady_clock::now();
    XrResult wait_res = XR_ERROR_RUNTIME_FAILURE;
    XrFrameState frame_state{XR_TYPE_FRAME_STATE};
    bool waiter_h_valid = false;
    math::Vec3 waiter_h_pos{};
    math::Quat waiter_h_ori{};
    bool waiter_v_valid = false;
    XrView waiter_v[2]{{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
    {
        std::unique_lock<std::mutex> wl(d.waiter_mutex);
        if (!d.waiter_cv.wait_for(wl, std::chrono::milliseconds(500),
                                  [&]() { return d.waiter_ready || d.waiter_stop; }) ||
            d.waiter_stop) {
            return false;
        }
        wait_res = d.waiter_result;
        frame_state = d.waiter_frame_state;
        waiter_h_valid = d.waiter_head_valid;
        waiter_h_pos = d.waiter_head_pos;
        waiter_h_ori = d.waiter_head_orient;
        waiter_v_valid = d.waiter_views_valid;
        if (waiter_v_valid) {
            waiter_v[0] = d.waiter_views[0];
            waiter_v[1] = d.waiter_views[1];
        }
        d.waiter_ready = false;
        d.waiter_in_flight = false;
    }
    const auto t_wait1 = std::chrono::steady_clock::now();

    if (XR_FAILED(wait_res)) {
        d.request_next_wait();
        return false;
    }

    {
        const double wait_ms = std::chrono::duration<double, std::milli>(t_wait1 - t_wait0).count();
        Impl::update_ema(d.ema_wait_ms, wait_ms);
        if (d.last_tick_end_tp.time_since_epoch().count() != 0) {
            const double game_ms = std::chrono::duration<double, std::milli>(t_enter - d.last_tick_end_tp).count();
            Impl::update_ema(d.ema_game_ms, game_ms);
            if (game_ms >= 0.0 && game_ms < 500.0 && game_ms > d.window_max_game_ms) {
                d.window_max_game_ms = game_ms;
            }
        }
        d.last_period_ms = static_cast<double>(frame_state.predictedDisplayPeriod) * 1e-6;
        if (d.last_frame_tp.time_since_epoch().count() != 0) {
            const double dt_ms = std::chrono::duration<double, std::milli>(t_wait1 - d.last_frame_tp).count();
            if (dt_ms > 0.5 && dt_ms < 500.0) {
                Impl::update_ema(d.ema_frame_ms, dt_ms);
                if (dt_ms > d.window_max_frame_ms) {
                    d.window_max_frame_ms = dt_ms;
                }
                if (dt_ms > 16.0) {
                    ++d.window_spikes_16ms;
                }
                if (dt_ms > 25.0) {
                    ++d.window_spikes_25ms;
                }
            }
        }
        d.last_frame_tp = t_wait1;
    }

    XrFrameBeginInfo begin_info{XR_TYPE_FRAME_BEGIN_INFO};
    if (XR_FAILED(xrBeginFrame(d.session, &begin_info))) {
        d.request_next_wait();
        return false;
    }

    XrCompositionLayerQuad quad_layer{XR_TYPE_COMPOSITION_LAYER_QUAD};
    XrCompositionLayerProjection proj_layer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    XrCompositionLayerProjectionView proj_views[2]{
        {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
        {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
    };
    int layer_mode = 0;  // 0=none, 1=quad, 2=projection
    double frame_blit_ms = 0.0;

    if (frame_state.shouldRender == XR_TRUE) {
        d.actions.poll(d.session, d.local_space, frame_state.predictedDisplayTime, out_controllers);
        d.actions.apply_haptics(d.session,
                                d.haptic_left_req.load(std::memory_order_relaxed),
                                d.haptic_right_req.load(std::memory_order_relaxed));
        {
            std::lock_guard<std::mutex> cl(d.cam_mutex);
            for (int h = 0; h < 2; ++h) {
                if (d.cam_hands_from_waiter) break;
                d.cam_hands.valid[h] = out_controllers.aim_poses[h].valid;
                d.cam_hands.pos[h] = out_controllers.aim_poses[h].position;
                d.cam_hands.orient[h] = out_controllers.aim_poses[h].orientation;
            }
            d.cam_hands.grip[0] = out_controllers.left_grip;
            d.cam_hands.grip[1] = out_controllers.right_grip;

            math::Vec3 tmp_pos{};
            math::Quat tmp_ori{};
            bool two_h = false;
            bool left_h = false;
            d.resolve_primary_hand_locked(d.cam_hands, 0.0f, tmp_pos, tmp_ori, two_h, left_h);
            d.two_handed_active_state.store(two_h, std::memory_order_relaxed);
        }
        for (int h = 0; h < 2; ++h) {
            if (out_controllers.aim_poses[h].valid && !d.logged_hand_active[h]) {
                d.logged_hand_active[h] = true;
                log::write("xr: %s-hand 6DOF aim pose active", (h == 0) ? "left" : "right");
            }
        }

        if (waiter_h_valid) {
            d.head_valid = true;
            d.head_pos = waiter_h_pos;
            d.head_orient = waiter_h_ori;

            if (d.recenter_pending) {
                d.anchor_pos = d.head_pos;
                d.anchor_yaw = math::extract_yaw_rad(d.head_orient);
                d.recenter_pending = false;
                log::write("xr: recentered anchor pos=(%.2f, %.2f, %.2f) yaw=%.2f rad",
                           d.anchor_pos.x, d.anchor_pos.y, d.anchor_pos.z, d.anchor_yaw);
            }
        }

        if (waiter_v_valid) {
            d.views_valid = true;
            d.latest_views[0] = waiter_v[0];
            d.latest_views[1] = waiter_v[1];
            const float dx = waiter_v[1].pose.position.x - waiter_v[0].pose.position.x;
            const float dy = waiter_v[1].pose.position.y - waiter_v[0].pose.position.y;
            const float dz = waiter_v[1].pose.position.z - waiter_v[0].pose.position.z;
            d.ipd_m = std::sqrt(dx * dx + dy * dy + dz * dz);
            constexpr float kRadToDeg = 57.2957795f;
            d.left_fov_deg[0] = waiter_v[0].fov.angleLeft * kRadToDeg;
            d.left_fov_deg[1] = waiter_v[0].fov.angleRight * kRadToDeg;
            d.left_fov_deg[2] = waiter_v[0].fov.angleUp * kRadToDeg;
            d.left_fov_deg[3] = waiter_v[0].fov.angleDown * kRadToDeg;
            d.right_fov_deg[0] = waiter_v[1].fov.angleLeft * kRadToDeg;
            d.right_fov_deg[1] = waiter_v[1].fov.angleRight * kRadToDeg;
            d.right_fov_deg[2] = waiter_v[1].fov.angleUp * kRadToDeg;
            d.right_fov_deg[3] = waiter_v[1].fov.angleDown * kRadToDeg;
        }

        const auto t_blit0 = std::chrono::steady_clock::now();
        ID3D11Texture2D* backbuffer = nullptr;
        if (SUCCEEDED(swap_chain->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                            reinterpret_cast<void**>(&backbuffer))) &&
            backbuffer) {
            D3D11_TEXTURE2D_DESC bb_desc{};
            backbuffer->GetDesc(&bb_desc);
            d.last_bb_w.store(bb_desc.Width, std::memory_order_relaxed);
            d.last_bb_h.store(bb_desc.Height, std::memory_order_relaxed);

            const bool do_resync = d.resync_requested.exchange(false, std::memory_order_relaxed);
            if (mode != d.prev_tick_mode) {
                d.reset_perf_timers();
            }
            if (mode != d.prev_tick_mode || do_resync) {
                d.has_eye_image[0] = false;
                d.has_eye_image[1] = false;
                d.pose_locked_valid = false;
                d.current_eye = 0;
                {
                    std::lock_guard<std::mutex> cl(d.cam_mutex);
                    d.pending_frames.clear();
                    d.pending_stereo_pairs.clear();
                    d.next_cam_eye = 0;
                    d.has_last_acquired = false;
                    d.shot_valid = false;
                }
                d.prev_tick_mode = mode;
            }

            uint32_t menu_w = 0;
            uint32_t menu_h = 0;
            const bool menu_ready = d.ensure_menu_texture(device, context, menu_w, menu_h);
            const float cur_vignette = d.vignette_strength_cfg.load(std::memory_order_relaxed);

            if (mode == RenderMode::Theater) {
                d.has_eye_image[0] = false;
                d.has_eye_image[1] = false;
                d.pose_locked_valid = false;
                d.current_eye = 0;
                d.hud_cleared_frames.store(0, std::memory_order_relaxed);
                d.hud_active_last_frame.store(false, std::memory_order_relaxed);
                d.hud_clear_armed.store(false, std::memory_order_relaxed);
                {
                    std::lock_guard<std::mutex> cl(d.cam_mutex);
                    d.cam_active = false;
                    d.cam_mode = mode;
                    d.pending_frames.clear();
                    d.pending_stereo_pairs.clear();
                    d.next_cam_eye = 0;
                    d.has_last_acquired = false;
                    d.shot_valid = false;
                }
                MenuOverlayParams theater_menu{};
                if (menu_ready) {
                    const float bb_aspect = static_cast<float>(bb_desc.Width) /
                                            static_cast<float>(std::max(1u, bb_desc.Height));
                    const float m_aspect = static_cast<float>(menu_w) / static_cast<float>(std::max(1u, menu_h));
                    const float half_h = 0.78f;
                    const float half_w = half_h * (m_aspect / std::max(0.5f, bb_aspect));
                    theater_menu.srv_srgb = d.menu_srv_srgb;
                    theater_menu.srv_unorm = d.menu_srv_unorm;
                    theater_menu.tan_l = -1.0f;
                    theater_menu.tan_r = 1.0f;
                    theater_menu.tan_u = 1.0f;
                    theater_menu.tan_d = -1.0f;
                    theater_menu.eye_shift_x = 0.0f;
                    theater_menu.inv_span_w = 0.5f / std::max(0.15f, half_w);
                    theater_menu.inv_span_h = 0.5f / half_h;
                }
                if (d.quad_target.ensure(d.instance, d.session, device,
                                         bb_desc.Width, bb_desc.Height, "quad", d.last_error) &&
                    d.blit_to_swapchain(d.quad_target, device, context, backbuffer, 0.0f,
                                        1.0f, 0.0f, false, 0.5f, 0.5f, false, 0.0f,
                                        nullptr, menu_ready ? &theater_menu : nullptr, 0.0f)) {
                    math::Vec3 qpos{};
                    math::Quat qori{};
                    math::compute_theater_quad_pose(d.anchor_pos, d.anchor_yaw,
                                                    distance_m, height_m, qpos, qori);
                    const float aspect = static_cast<float>(d.quad_target.height) /
                                         static_cast<float>(std::max(1u, d.quad_target.width));
                    quad_layer.space = d.local_space;
                    quad_layer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
                    quad_layer.pose.position = {qpos.x, qpos.y, qpos.z};
                    quad_layer.pose.orientation = {qori.x, qori.y, qori.z, qori.w};
                    quad_layer.size = {width_m, width_m * aspect};
                    quad_layer.subImage.swapchain = d.quad_target.swapchain;
                    quad_layer.subImage.imageRect.offset = {0, 0};
                    quad_layer.subImage.imageRect.extent = {
                        static_cast<int32_t>(d.quad_target.width),
                        static_cast<int32_t>(d.quad_target.height)};
                    layer_mode = 1;
                }
            } else {
                const uint32_t base_w = (d.rec_eye_w > 0) ? d.rec_eye_w : bb_desc.Width;
                const uint32_t base_h = (d.rec_eye_h > 0) ? d.rec_eye_h : bb_desc.Height;
                const uint32_t max_w = std::min(d.max_swap_w, 4096u);
                const uint32_t max_h = std::min(d.max_swap_h, 4096u);
                uint32_t eye_w = 0;
                uint32_t eye_h = 0;
                if (math::fit_eye_size(base_w, base_h, vr_scale, max_w, max_h, eye_w, eye_h) &&
                    !d.logged_eye_clamp) {
                    d.logged_eye_clamp = true;
                    log::write("xr: eye target %ux%u * %.2f exceeded %ux%u cap -> clamped proportionally to %ux%u",
                               base_w, base_h, vr_scale, max_w, max_h, eye_w, eye_h);
                }

                const bool ok0 = d.eye_targets[0].ensure(d.instance, d.session, device,
                                                         eye_w, eye_h, "eye0", d.last_error);
                const bool ok1 = (mode == RenderMode::Mono6DOF)
                    ? true
                    : d.eye_targets[1].ensure(d.instance, d.session, device,
                                              eye_w, eye_h, "eye1", d.last_error);

                if (ok0 && ok1 && d.views_valid) {
                    {
                        std::lock_guard<std::mutex> cl(d.cam_mutex);
                        d.cam_active = true;
                        d.cam_mode = mode;
                        d.cam_views_valid = d.views_valid;
                        d.cam_latest_views[0] = d.latest_views[0];
                        d.cam_latest_views[1] = d.latest_views[1];
                        d.cam_head_pos = d.head_pos;
                        d.cam_head_orient = d.head_orient;
                        d.cam_anchor_pos = d.anchor_pos;
                        d.cam_anchor_yaw = d.anchor_yaw;
                        d.cam_ipd_scale = ipd_scale;
                    }

                    if (mode == RenderMode::StereoSBS) {
                        const bool use_asym = d.sbs_asym_cfg.load(std::memory_order_relaxed);
                        const bool reticle = d.vr_reticle_cfg.load(std::memory_order_relaxed);
                        const size_t target_q = static_cast<size_t>(
                            std::max(0, d.vr_delay_cfg.load(std::memory_order_relaxed)));
                        PendingStereoPair psp{};
                        bool has_pair = false;
                        {
                            std::lock_guard<std::mutex> cl(d.cam_mutex);
                            while (d.pending_stereo_pairs.size() > target_q + 1) {
                                d.pending_stereo_pairs.pop_front();
                                d.queue_drops.fetch_add(1, std::memory_order_relaxed);
                            }
                            if (d.pending_stereo_pairs.size() > target_q) {
                                psp = d.pending_stereo_pairs.front();
                                d.pending_stereo_pairs.pop_front();
                                has_pair = true;
                            }
                        }
                        if (!has_pair) {
                            d.queue_misses.fetch_add(1, std::memory_order_relaxed);
                            const XrFovf sym_fov = make_sym_fov(d.latest_views);
                            for (int i = 0; i < 2; ++i) {
                                psp.pose[i] = d.latest_views[i].pose;
                                psp.fov[i] = use_asym ? d.latest_views[i].fov : sym_fov;
                            }
                        }

                        const HeadAimTracking aim_tr = has_pair ? psp.aim : d.query_head_aim();
                        const math::Vec3 frame_anchor_pos = has_pair ? psp.anchor_pos : d.effective_anchor(d.anchor_pos);
                        const float frame_anchor_yaw = has_pair ? psp.anchor_yaw : d.anchor_yaw;
                        const float ret_mode = (aim_tr.live && aim_tr.is_hand) ? 1.0f : 0.0f;
                        const float ret_depth = std::clamp(
                            d.reticle_depth_cfg.load(std::memory_order_relaxed), 1.0f, 100.0f);
                        const float eff_ws = std::clamp(
                            d.world_scale_cfg.load(std::memory_order_relaxed), 0.25f, 4.0f);
                        const math::Vec3 mid_eye{
                            0.5f * (psp.pose[0].position.x + psp.pose[1].position.x),
                            0.5f * (psp.pose[0].position.y + psp.pose[1].position.y),
                            0.5f * (psp.pose[0].position.z + psp.pose[1].position.z),
                        };
                        const math::Quat aim_q = aim_tr.live
                            ? math::mul(math::quat_from_yaw_rad(aim_tr.applied_yaw),
                                        math::quat_from_pitch_rad(aim_tr.applied_pitch))
                            : math::quat_from_yaw_rad(frame_anchor_yaw);
                        const math::Vec3 aim_dir = math::rotate_vec3(aim_q, {0.0f, 0.0f, -1.0f});
                        math::Vec3 gun_origin = frame_anchor_pos;
                        if (aim_tr.live && aim_tr.is_hand) {
                            math::Vec3 muzzle_off{};
                            if (d.query_muzzle_origin(muzzle_off)) {
                                const float inv_ws = 1.0f / eff_ws;
                                gun_origin.x += muzzle_off.x * inv_ws;
                                gun_origin.y += muzzle_off.y * inv_ws;
                                gun_origin.z += muzzle_off.z * inv_ws;
                            }
                        }
                        const math::Vec3 aim_pt = math::compute_gun_reticle_world_point(
                            gun_origin, mid_eye, aim_dir, ret_depth, eff_ws);

                        bool draw_ret[2]{false, false};
                        float ret_u[2]{0.5f, 0.5f};
                        float ret_v[2]{0.5f, 0.5f};
                        if (reticle) {
                            for (int i = 0; i < 2; ++i) {
                                const math::Vec3 eye_pos_i{
                                    mid_eye.x + (psp.pose[i].position.x - mid_eye.x) * ipd_scale,
                                    mid_eye.y + (psp.pose[i].position.y - mid_eye.y) * ipd_scale,
                                    mid_eye.z + (psp.pose[i].position.z - mid_eye.z) * ipd_scale,
                                };
                                const math::Quat eye_ori_i{
                                    psp.pose[i].orientation.x,
                                    psp.pose[i].orientation.y,
                                    psp.pose[i].orientation.z,
                                    psp.pose[i].orientation.w,
                                };
                                draw_ret[i] = math::project_world_point_to_eye_uv(
                                    aim_pt, eye_pos_i, eye_ori_i,
                                    psp.fov[i].angleLeft, psp.fov[i].angleRight,
                                    psp.fov[i].angleUp, psp.fov[i].angleDown,
                                    ret_u[i], ret_v[i]);
                            }
                            d.last_ret_u[0] = ret_u[0];
                            d.last_ret_v[0] = ret_v[0];
                            d.last_ret_u[1] = ret_u[1];
                            d.last_ret_v[1] = ret_v[1];
                        }

                        const bool use_native =
                            (native_eye_tex != nullptr &&
                             native_eye_tex[0] != nullptr &&
                             native_eye_tex[1] != nullptr);
                        d.last_used_native_eye_rt.store(use_native, std::memory_order_relaxed);

                        const bool want_vr_hud = use_native && d.vr_hud_cfg.load(std::memory_order_relaxed);
                        d.hud_clear_armed.store(want_vr_hud, std::memory_order_relaxed);
                        if (!want_vr_hud) {
                            d.hud_cleared_frames.store(0, std::memory_order_relaxed);
                        }

                        HudOverlayParams eye_hud[2]{};
                        HudOverlayParams flat_hud{};
                        bool hud_ready = false;
                        if (want_vr_hud &&
                            d.hud_cleared_frames.load(std::memory_order_relaxed) >= 2u &&
                            d.capture_hud_from_backbuffer(device, context, backbuffer, bb_desc)) {
                            const float hud_scale = std::clamp(
                                d.vr_hud_scale_cfg.load(std::memory_order_relaxed), 0.4f, 2.0f);
                            const float hud_opacity = std::clamp(
                                d.vr_hud_opacity_cfg.load(std::memory_order_relaxed), 0.2f, 1.0f);
                            const float eff_hud_opacity = aim_tr.live ? hud_opacity : std::max(hud_opacity, 0.85f);
                            const float hud_depth = std::clamp(
                                d.vr_hud_depth_cfg.load(std::memory_order_relaxed), 0.8f, 10.0f);
                            const float hud_aspect = static_cast<float>(bb_desc.Width) /
                                                     static_cast<float>(std::max(1u, bb_desc.Height));
                            const float half_tan_w = 0.62f * hud_scale;
                            const float half_tan_h = half_tan_w / std::max(0.5f, hud_aspect);
                            const float half_ipd = 0.5f * d.ipd_m * ipd_scale;
                            const bool mask_center = aim_tr.live &&
                                d.vr_hud_mask_center_cfg.load(std::memory_order_relaxed);
                            const float menu_dim = aim_tr.live ? 0.0f : 0.22f;

                            for (int i = 0; i < 2; ++i) {
                                eye_hud[i].srv_srgb = d.hud_copy_srv_srgb;
                                eye_hud[i].srv_unorm = d.hud_copy_srv_unorm;
                                eye_hud[i].tan_l = std::tan(psp.fov[i].angleLeft);
                                eye_hud[i].tan_r = std::tan(psp.fov[i].angleRight);
                                eye_hud[i].tan_u = std::tan(psp.fov[i].angleUp);
                                eye_hud[i].tan_d = std::tan(psp.fov[i].angleDown);
                                eye_hud[i].eye_shift_x = ((i == 0) ? -half_ipd : half_ipd) / hud_depth;
                                eye_hud[i].inv_span_w = 0.5f / half_tan_w;
                                eye_hud[i].inv_span_h = 0.5f / half_tan_h;
                                eye_hud[i].aspect = hud_aspect;
                                eye_hud[i].mask_center = mask_center;
                                eye_hud[i].menu_dim = menu_dim;
                                eye_hud[i].opacity = eff_hud_opacity;
                            }
                            flat_hud.srv_srgb = d.hud_copy_srv_srgb;
                            flat_hud.srv_unorm = d.hud_copy_srv_unorm;
                            flat_hud.tan_l = -1.0f;
                            flat_hud.tan_r = 1.0f;
                            flat_hud.tan_u = 1.0f;
                            flat_hud.tan_d = -1.0f;
                            flat_hud.eye_shift_x = 0.0f;
                            flat_hud.inv_span_w = 0.5f;
                            flat_hud.inv_span_h = 0.5f;
                            flat_hud.aspect = hud_aspect;
                            flat_hud.mask_center = false;
                            flat_hud.menu_dim = 0.0f;
                            flat_hud.opacity = 1.0f;
                            hud_ready = true;
                        }
                        d.hud_active_last_frame.store(hud_ready, std::memory_order_relaxed);

                        MenuOverlayParams eye_menu[2]{};
                        MenuOverlayParams flat_menu{};
                        if (menu_ready) {
                            const float m_aspect = static_cast<float>(menu_w) / static_cast<float>(std::max(1u, menu_h));
                            const float half_tan_w = 0.44f;
                            const float half_tan_h = half_tan_w / std::max(0.5f, m_aspect);
                            const float half_ipd = 0.5f * d.ipd_m * ipd_scale;
                            constexpr float kMenuDepthM = 1.8f;
                            for (int i = 0; i < 2; ++i) {
                                eye_menu[i].srv_srgb = d.menu_srv_srgb;
                                eye_menu[i].srv_unorm = d.menu_srv_unorm;
                                eye_menu[i].tan_l = std::tan(psp.fov[i].angleLeft);
                                eye_menu[i].tan_r = std::tan(psp.fov[i].angleRight);
                                eye_menu[i].tan_u = std::tan(psp.fov[i].angleUp);
                                eye_menu[i].tan_d = std::tan(psp.fov[i].angleDown);
                                eye_menu[i].eye_shift_x = ((i == 0) ? -half_ipd : half_ipd) / kMenuDepthM;
                                eye_menu[i].inv_span_w = 0.5f / half_tan_w;
                                eye_menu[i].inv_span_h = 0.5f / half_tan_h;
                            }
                            const float bb_aspect = static_cast<float>(bb_desc.Width) /
                                                    static_cast<float>(std::max(1u, bb_desc.Height));
                            const float fh = 0.78f;
                            const float fw = fh * (m_aspect / std::max(0.5f, bb_aspect));
                            flat_menu.srv_srgb = d.menu_srv_srgb;
                            flat_menu.srv_unorm = d.menu_srv_unorm;
                            flat_menu.tan_l = -1.0f;
                            flat_menu.tan_r = 1.0f;
                            flat_menu.tan_u = 1.0f;
                            flat_menu.tan_d = -1.0f;
                            flat_menu.eye_shift_x = 0.0f;
                            flat_menu.inv_span_w = 0.5f / std::max(0.15f, fw);
                            flat_menu.inv_span_h = 0.5f / fh;
                        }

                        bool ok_l = false;
                        bool ok_r = false;
                        if (use_native) {
                            ok_l = d.blit_to_swapchain(
                                d.eye_targets[0], device, context, native_eye_tex[0], vr_sharpen,
                                1.0f, 0.0f, draw_ret[0], ret_u[0], ret_v[0], false, ret_mode,
                                hud_ready ? &eye_hud[0] : nullptr,
                                menu_ready ? &eye_menu[0] : nullptr, cur_vignette);
                            ok_r = d.blit_to_swapchain(
                                d.eye_targets[1], device, context, native_eye_tex[1], vr_sharpen,
                                1.0f, 0.0f, draw_ret[1], ret_u[1], ret_v[1], false, ret_mode,
                                hud_ready ? &eye_hud[1] : nullptr,
                                menu_ready ? &eye_menu[1] : nullptr, cur_vignette);
                            if (ok_l && ok_r && (mirror_native_to_desktop || hud_ready || menu_ready)) {
                                d.mirror_tex_to_backbuffer(device, context, native_eye_tex[1], backbuffer, bb_desc,
                                                           hud_ready ? &flat_hud : nullptr,
                                                           menu_ready ? &flat_menu : nullptr);
                            }
                        } else {
                            const float sbs_sharpen = (bb_desc.Width < 4400)
                                ? std::min(vr_sharpen, 0.35f)
                                : vr_sharpen;
                            ok_l = d.blit_to_swapchain(
                                d.eye_targets[0], device, context, backbuffer, sbs_sharpen,
                                0.5f, 0.0f, draw_ret[0], ret_u[0], ret_v[0], false, ret_mode,
                                nullptr, menu_ready ? &eye_menu[0] : nullptr, cur_vignette);
                            ok_r = d.blit_to_swapchain(
                                d.eye_targets[1], device, context, backbuffer, sbs_sharpen,
                                0.5f, 0.5f, draw_ret[1], ret_u[1], ret_v[1], true, ret_mode,
                                nullptr, menu_ready ? &eye_menu[1] : nullptr, cur_vignette);
                        }
                        if (ok_l && ok_r) {
                            d.has_eye_image[0] = true;
                            d.has_eye_image[1] = true;
                            for (int i = 0; i < 2; ++i) {
                                d.submitted_eye_pose[i] = psp.pose[i];
                                d.submitted_eye_fov[i] = psp.fov[i];
                                proj_views[i].pose = psp.pose[i];
                                proj_views[i].fov = psp.fov[i];
                                proj_views[i].subImage.swapchain = d.eye_targets[i].swapchain;
                                proj_views[i].subImage.imageRect.offset = {0, 0};
                                proj_views[i].subImage.imageRect.extent = {
                                    static_cast<int32_t>(eye_w), static_cast<int32_t>(eye_h)};
                            }
                            proj_layer.space = d.local_space;
                            proj_layer.viewCount = 2;
                            proj_layer.views = proj_views;
                            layer_mode = 2;
                        }
                    } else if (mode == RenderMode::StereoAER) {
                        d.hud_cleared_frames.store(0, std::memory_order_relaxed);
                        d.hud_active_last_frame.store(false, std::memory_order_relaxed);
                        d.hud_clear_armed.store(false, std::memory_order_relaxed);
                        const bool use_asym = d.stereo_asym_cfg.load(std::memory_order_relaxed);
                        const size_t target_q = static_cast<size_t>(std::max(0, d.stereo_delay_cfg.load(std::memory_order_relaxed)));
                        PendingEyeFrame pf{};
                        bool from_queue = false;
                        {
                            std::lock_guard<std::mutex> cl(d.cam_mutex);
                            while (d.pending_frames.size() > target_q + 1) {
                                d.pending_frames.pop_front();
                            }
                            if (d.pending_frames.size() > target_q) {
                                pf = d.pending_frames.front();
                                d.pending_frames.pop_front();
                                from_queue = true;
                            }
                        }
                        const bool waiting_delay = (!from_queue && target_q > 0);

                        int rendered_eye = d.current_eye;
                        XrPosef submit_pose = d.locked_xr_pose;
                        XrFovf submit_fov = d.locked_xr_fov;
                        if (from_queue) {
                            rendered_eye = pf.eye;
                            submit_pose = pf.pose;
                            submit_fov = pf.fov;
                        } else {
                            if (!d.pose_locked_valid) {
                                d.locked_xr_pose = d.latest_views[rendered_eye].pose;
                                d.locked_xr_fov = use_asym ? d.latest_views[rendered_eye].fov
                                                           : make_sym_fov(d.latest_views);
                                d.pose_locked_valid = true;
                            }
                            submit_pose = d.locked_xr_pose;
                            submit_fov = d.locked_xr_fov;
                        }

                        if (d.blit_to_swapchain(d.eye_targets[rendered_eye], device, context, backbuffer, vr_sharpen)) {
                            d.has_eye_image[rendered_eye] = true;
                            d.submitted_eye_pose[rendered_eye] = submit_pose;
                            d.submitted_eye_fov[rendered_eye] = submit_fov;

                            for (int i = 0; i < 2; ++i) {
                                const int src_idx = d.has_eye_image[i] ? i : rendered_eye;
                                proj_views[i].pose = d.submitted_eye_pose[src_idx];
                                proj_views[i].fov = d.submitted_eye_fov[src_idx];
                                proj_views[i].subImage.swapchain = d.eye_targets[src_idx].swapchain;
                                proj_views[i].subImage.imageRect.offset = {0, 0};
                                proj_views[i].subImage.imageRect.extent = {
                                    static_cast<int32_t>(eye_w), static_cast<int32_t>(eye_h)};
                            }
                            proj_layer.space = d.local_space;
                            proj_layer.viewCount = 2;
                            proj_layer.views = proj_views;
                            layer_mode = 2;
                        }

                        if (from_queue) {
                            d.current_eye = 1 - rendered_eye;
                        } else if (!waiting_delay) {
                            const int next_eye = 1 - rendered_eye;
                            d.current_eye = next_eye;
                            d.locked_xr_pose = d.latest_views[next_eye].pose;
                            d.locked_xr_fov = use_asym ? d.latest_views[next_eye].fov
                                                       : make_sym_fov(d.latest_views);
                            d.pose_locked_valid = true;
                        }
                    } else {
                        // Mono6DOF: render center view into eye0 swapchain and present to both views
                        const size_t target_q = static_cast<size_t>(
                            std::max(0, d.vr_delay_cfg.load(std::memory_order_relaxed)));
                        PendingEyeFrame pf{};
                        bool from_queue = false;
                        {
                            std::lock_guard<std::mutex> cl(d.cam_mutex);
                            while (d.pending_frames.size() > target_q + 1) {
                                d.pending_frames.pop_front();
                                d.queue_drops.fetch_add(1, std::memory_order_relaxed);
                            }
                            if (d.pending_frames.size() > target_q) {
                                pf = d.pending_frames.front();
                                d.pending_frames.pop_front();
                                from_queue = true;
                            }
                        }

                        XrPosef submit_pose{};
                        XrFovf submit_fov{};
                        if (from_queue) {
                            submit_pose = pf.pose;
                            submit_fov = pf.fov;
                        } else {
                            d.queue_misses.fetch_add(1, std::memory_order_relaxed);
                            make_mono_center_pose_and_fov(d.head_pos, d.head_orient, d.latest_views,
                                                          submit_pose, submit_fov);
                        }
                        d.locked_xr_pose = submit_pose;
                        d.locked_xr_fov = submit_fov;
                        d.pose_locked_valid = true;

                        const bool use_native = (native_eye_tex != nullptr && native_eye_tex[0] != nullptr);
                        d.last_used_native_eye_rt.store(use_native, std::memory_order_relaxed);

                        const HeadAimTracking aim_tr = from_queue ? pf.aim : d.query_head_aim();
                        const math::Vec3 frame_anchor_pos = from_queue ? pf.anchor_pos : d.effective_anchor(d.anchor_pos);
                        const float frame_anchor_yaw = from_queue ? pf.anchor_yaw : d.anchor_yaw;
                        const float ret_mode = (aim_tr.live && aim_tr.is_hand) ? 1.0f : 0.0f;
                        const bool reticle = d.vr_reticle_cfg.load(std::memory_order_relaxed);
                        const float ret_depth = std::clamp(
                            d.reticle_depth_cfg.load(std::memory_order_relaxed), 1.0f, 100.0f);
                        const float eff_ws = std::clamp(
                            d.world_scale_cfg.load(std::memory_order_relaxed), 0.25f, 4.0f);
                        bool draw_mono_ret = false;
                        float mono_ret_u = 0.5f;
                        float mono_ret_v = 0.5f;
                        const bool want_mono_ret = reticle && (use_native || (aim_tr.live && aim_tr.is_hand));
                        if (want_mono_ret) {
                            const math::Vec3 sub_pos{
                                submit_pose.position.x,
                                submit_pose.position.y,
                                submit_pose.position.z,
                            };
                            const math::Quat sub_ori{
                                submit_pose.orientation.x,
                                submit_pose.orientation.y,
                                submit_pose.orientation.z,
                                submit_pose.orientation.w,
                            };
                            const math::Quat aim_q = aim_tr.live
                                ? math::mul(math::quat_from_yaw_rad(aim_tr.applied_yaw),
                                            math::quat_from_pitch_rad(aim_tr.applied_pitch))
                                : math::quat_from_yaw_rad(frame_anchor_yaw);
                            const math::Vec3 aim_dir = math::rotate_vec3(aim_q, {0.0f, 0.0f, -1.0f});
                            math::Vec3 gun_origin = frame_anchor_pos;
                            if (aim_tr.live && aim_tr.is_hand) {
                                math::Vec3 muzzle_off{};
                                if (d.query_muzzle_origin(muzzle_off)) {
                                    const float inv_ws = 1.0f / eff_ws;
                                    gun_origin.x += muzzle_off.x * inv_ws;
                                    gun_origin.y += muzzle_off.y * inv_ws;
                                    gun_origin.z += muzzle_off.z * inv_ws;
                                }
                            }
                            const math::Vec3 aim_pt = math::compute_gun_reticle_world_point(
                                gun_origin, sub_pos, aim_dir, ret_depth, eff_ws);
                            draw_mono_ret = math::project_world_point_to_eye_uv(
                                aim_pt, sub_pos, sub_ori,
                                submit_fov.angleLeft, submit_fov.angleRight,
                                submit_fov.angleUp, submit_fov.angleDown,
                                mono_ret_u, mono_ret_v);
                            d.last_ret_u[0] = mono_ret_u;
                            d.last_ret_v[0] = mono_ret_v;
                            d.last_ret_u[1] = mono_ret_u;
                            d.last_ret_v[1] = mono_ret_v;
                        }

                        const bool want_vr_hud = use_native && d.vr_hud_cfg.load(std::memory_order_relaxed);
                        d.hud_clear_armed.store(want_vr_hud, std::memory_order_relaxed);
                        if (!want_vr_hud) {
                            d.hud_cleared_frames.store(0, std::memory_order_relaxed);
                        }

                        HudOverlayParams mono_hud{};
                        HudOverlayParams flat_hud{};
                        bool hud_ready = false;
                        if (want_vr_hud &&
                            d.hud_cleared_frames.load(std::memory_order_relaxed) >= 2u &&
                            d.capture_hud_from_backbuffer(device, context, backbuffer, bb_desc)) {
                            const float hud_scale = std::clamp(
                                d.vr_hud_scale_cfg.load(std::memory_order_relaxed), 0.4f, 2.0f);
                            const float hud_opacity = std::clamp(
                                d.vr_hud_opacity_cfg.load(std::memory_order_relaxed), 0.2f, 1.0f);
                            const float eff_hud_opacity = aim_tr.live ? hud_opacity : std::max(hud_opacity, 0.85f);
                            const float hud_aspect = static_cast<float>(bb_desc.Width) /
                                                     static_cast<float>(std::max(1u, bb_desc.Height));
                            const float half_tan_w = 0.62f * hud_scale;
                            const float half_tan_h = half_tan_w / std::max(0.5f, hud_aspect);
                            const bool mask_center = aim_tr.live &&
                                d.vr_hud_mask_center_cfg.load(std::memory_order_relaxed);
                            const float menu_dim = aim_tr.live ? 0.0f : 0.22f;

                            mono_hud.srv_srgb = d.hud_copy_srv_srgb;
                            mono_hud.srv_unorm = d.hud_copy_srv_unorm;
                            mono_hud.tan_l = std::tan(submit_fov.angleLeft);
                            mono_hud.tan_r = std::tan(submit_fov.angleRight);
                            mono_hud.tan_u = std::tan(submit_fov.angleUp);
                            mono_hud.tan_d = std::tan(submit_fov.angleDown);
                            mono_hud.eye_shift_x = 0.0f;
                            mono_hud.inv_span_w = 0.5f / half_tan_w;
                            mono_hud.inv_span_h = 0.5f / half_tan_h;
                            mono_hud.aspect = hud_aspect;
                            mono_hud.mask_center = mask_center;
                            mono_hud.menu_dim = menu_dim;
                            mono_hud.opacity = eff_hud_opacity;

                            flat_hud.srv_srgb = d.hud_copy_srv_srgb;
                            flat_hud.srv_unorm = d.hud_copy_srv_unorm;
                            flat_hud.tan_l = -1.0f;
                            flat_hud.tan_r = 1.0f;
                            flat_hud.tan_u = 1.0f;
                            flat_hud.tan_d = -1.0f;
                            flat_hud.eye_shift_x = 0.0f;
                            flat_hud.inv_span_w = 0.5f;
                            flat_hud.inv_span_h = 0.5f;
                            flat_hud.aspect = hud_aspect;
                            flat_hud.mask_center = false;
                            flat_hud.menu_dim = 0.0f;
                            flat_hud.opacity = 1.0f;
                            hud_ready = true;
                        }
                        d.hud_active_last_frame.store(hud_ready, std::memory_order_relaxed);

                        MenuOverlayParams mono_menu{};
                        MenuOverlayParams flat_menu{};
                        if (menu_ready) {
                            const float m_aspect = static_cast<float>(menu_w) / static_cast<float>(std::max(1u, menu_h));
                            const float half_tan_w = 0.44f;
                            const float half_tan_h = half_tan_w / std::max(0.5f, m_aspect);
                            mono_menu.srv_srgb = d.menu_srv_srgb;
                            mono_menu.srv_unorm = d.menu_srv_unorm;
                            mono_menu.tan_l = std::tan(submit_fov.angleLeft);
                            mono_menu.tan_r = std::tan(submit_fov.angleRight);
                            mono_menu.tan_u = std::tan(submit_fov.angleUp);
                            mono_menu.tan_d = std::tan(submit_fov.angleDown);
                            mono_menu.eye_shift_x = 0.0f;
                            mono_menu.inv_span_w = 0.5f / half_tan_w;
                            mono_menu.inv_span_h = 0.5f / half_tan_h;

                            const float bb_aspect = static_cast<float>(bb_desc.Width) /
                                                    static_cast<float>(std::max(1u, bb_desc.Height));
                            const float fh = 0.78f;
                            const float fw = fh * (m_aspect / std::max(0.5f, bb_aspect));
                            flat_menu.srv_srgb = d.menu_srv_srgb;
                            flat_menu.srv_unorm = d.menu_srv_unorm;
                            flat_menu.tan_l = -1.0f;
                            flat_menu.tan_r = 1.0f;
                            flat_menu.tan_u = 1.0f;
                            flat_menu.tan_d = -1.0f;
                            flat_menu.eye_shift_x = 0.0f;
                            flat_menu.inv_span_w = 0.5f / std::max(0.15f, fw);
                            flat_menu.inv_span_h = 0.5f / fh;
                        }

                        ID3D11Texture2D* mono_src = use_native ? native_eye_tex[0] : backbuffer;
                        if (d.blit_to_swapchain(d.eye_targets[0], device, context, mono_src, vr_sharpen,
                                                 1.0f, 0.0f, draw_mono_ret, mono_ret_u, mono_ret_v, false, ret_mode,
                                                 hud_ready ? &mono_hud : nullptr,
                                                 menu_ready ? &mono_menu : nullptr, cur_vignette)) {
                            if (use_native && (mirror_native_to_desktop || hud_ready || menu_ready)) {
                                d.mirror_tex_to_backbuffer(device, context, mono_src, backbuffer, bb_desc,
                                                           hud_ready ? &flat_hud : nullptr,
                                                           menu_ready ? &flat_menu : nullptr);
                            }
                            d.has_eye_image[0] = true;
                            for (int i = 0; i < 2; ++i) {
                                proj_views[i].pose = submit_pose;
                                proj_views[i].fov = submit_fov;
                                proj_views[i].subImage.swapchain = d.eye_targets[0].swapchain;
                                proj_views[i].subImage.imageRect.offset = {0, 0};
                                proj_views[i].subImage.imageRect.extent = {
                                    static_cast<int32_t>(eye_w), static_cast<int32_t>(eye_h)};
                            }
                            proj_layer.space = d.local_space;
                            proj_layer.viewCount = 2;
                            proj_layer.views = proj_views;
                            layer_mode = 2;
                        }
                    }
                }
            }
            backbuffer->Release();
        }
        frame_blit_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_blit0).count();
    }
    Impl::update_ema(d.ema_blit_ms, frame_blit_ms);

    const XrCompositionLayerBaseHeader* layers[1] = {
        (layer_mode == 2)
            ? reinterpret_cast<const XrCompositionLayerBaseHeader*>(&proj_layer)
            : reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad_layer)
    };
    XrFrameEndInfo end_info{XR_TYPE_FRAME_END_INFO};
    end_info.displayTime = frame_state.predictedDisplayTime;
    end_info.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    end_info.layerCount = (layer_mode != 0) ? 1u : 0u;
    end_info.layers = (layer_mode != 0) ? layers : nullptr;

    const auto t_end0 = std::chrono::steady_clock::now();
    const XrResult end_res = xrEndFrame(d.session, &end_info);
    const auto t_end1 = std::chrono::steady_clock::now();
    Impl::update_ema(d.ema_end_ms, std::chrono::duration<double, std::milli>(t_end1 - t_end0).count());

    if (d.session_running) {
        d.request_next_wait();
    }
    d.last_tick_end_tp = std::chrono::steady_clock::now();

    if (XR_SUCCEEDED(end_res)) {
        if (layer_mode != 0) {
            d.frames_submitted.fetch_add(1, std::memory_order_relaxed);
        }
        return true;
    }
    return false;
}

bool XrTheaterSession::acquire_eye_camera(bool advance_frame,
                                          int& out_eye_idx,
                                          EyeRenderTargetPose& out_pose,
                                          HeadAimTracking* out_aim) {
    if (!impl_) return false;
    const HeadAimTracking head_aim = impl_->query_head_aim();
    std::lock_guard<std::mutex> cl(impl_->cam_mutex);
    if (!impl_->cam_active || !impl_->cam_views_valid) {
        return false;
    }
    if (!advance_frame && impl_->has_last_acquired) {
        out_eye_idx = impl_->last_acquired_eye;
        out_pose = impl_->last_acquired_pose;
        if (out_aim) {
            *out_aim = impl_->last_acquired_aim;
        }
        return true;
    }

    const math::Vec3 eff_anchor = impl_->effective_anchor(impl_->cam_anchor_pos);
    PendingEyeFrame pf{};
    pf.aim = head_aim;
    pf.anchor_pos = eff_anchor;
    pf.anchor_yaw = impl_->cam_anchor_yaw;
    EyeRenderTargetPose pose{};
    if (impl_->cam_mode == RenderMode::StereoAER) {
        const bool use_asym = impl_->stereo_asym_cfg.load(std::memory_order_relaxed);
        const int eye = impl_->next_cam_eye;
        pf.eye = eye;
        pf.pose = impl_->cam_latest_views[eye].pose;
        pf.fov = use_asym ? impl_->cam_latest_views[eye].fov
                          : make_sym_fov(impl_->cam_latest_views);
        pose = compute_relative_eye_pose_from(
            pf.pose, pf.fov, impl_->cam_latest_views, impl_->cam_views_valid,
            eff_anchor, impl_->cam_anchor_yaw, impl_->cam_ipd_scale, true, head_aim);
        if (advance_frame) {
            if (impl_->pending_frames.size() >= 4) {
                impl_->pending_frames.pop_front();
                impl_->queue_drops.fetch_add(1, std::memory_order_relaxed);
            }
            impl_->pending_frames.push_back(pf);
            impl_->next_cam_eye = 1 - eye;
        }
    } else if (impl_->cam_mode == RenderMode::Mono6DOF) {
        pf.eye = 0;
        impl_->shot_hands = impl_->cam_hands;
        impl_->shot_head_pos = impl_->cam_head_pos;
        impl_->shot_valid = true;
        make_mono_center_pose_and_fov(
            impl_->cam_head_pos, impl_->cam_head_orient, impl_->cam_latest_views,
            pf.pose, pf.fov);
        pose = compute_relative_eye_pose_from(
            pf.pose, pf.fov, impl_->cam_latest_views, impl_->cam_views_valid,
            eff_anchor, impl_->cam_anchor_yaw, 0.0f, false, head_aim);
        if (advance_frame) {
            if (impl_->pending_frames.size() >= 4) {
                impl_->pending_frames.pop_front();
                impl_->queue_drops.fetch_add(1, std::memory_order_relaxed);
            }
            impl_->pending_frames.push_back(pf);
        }
    } else if (impl_->cam_mode == RenderMode::StereoSBS) {
        pf.eye = 0;
        make_mono_center_pose_and_fov(
            impl_->cam_head_pos, impl_->cam_head_orient, impl_->cam_latest_views,
            pf.pose, pf.fov);
        pose = compute_relative_eye_pose_from(
            pf.pose, pf.fov, impl_->cam_latest_views, impl_->cam_views_valid,
            eff_anchor, impl_->cam_anchor_yaw, 0.0f, false, head_aim);
    } else {
        return false;
    }

    impl_->has_last_acquired = true;
    impl_->last_acquired_eye = pf.eye;
    impl_->last_acquired_pose = pose;
    impl_->last_acquired_aim = head_aim;
    out_eye_idx = pf.eye;
    out_pose = pose;
    if (out_aim) {
        *out_aim = head_aim;
    }
    return true;
}

bool XrTheaterSession::get_active_eye_camera(int& out_eye_idx, EyeRenderTargetPose& out_pose) const {
    if (!impl_) return false;
    const HeadAimTracking head_aim = impl_->query_head_aim();
    std::lock_guard<std::mutex> cl(impl_->cam_mutex);
    if (impl_->has_last_acquired) {
        out_eye_idx = impl_->last_acquired_eye;
        out_pose = impl_->last_acquired_pose;
        return true;
    }
    if (!impl_->cam_active || !impl_->cam_views_valid) {
        return false;
    }
    const math::Vec3 eff_anchor = impl_->effective_anchor(impl_->cam_anchor_pos);
    if (impl_->cam_mode == RenderMode::StereoAER) {
        const bool use_asym = impl_->stereo_asym_cfg.load(std::memory_order_relaxed);
        const int eye = impl_->next_cam_eye;
        const XrFovf eye_fov = use_asym ? impl_->cam_latest_views[eye].fov
                                        : make_sym_fov(impl_->cam_latest_views);
        out_eye_idx = eye;
        out_pose = compute_relative_eye_pose_from(
            impl_->cam_latest_views[eye].pose, eye_fov,
            impl_->cam_latest_views, impl_->cam_views_valid,
            eff_anchor, impl_->cam_anchor_yaw, impl_->cam_ipd_scale, true, head_aim);
        return true;
    }
    if (impl_->cam_mode == RenderMode::Mono6DOF || impl_->cam_mode == RenderMode::StereoSBS) {
        XrPosef center_pose{};
        XrFovf sym_fov{};
        make_mono_center_pose_and_fov(
            impl_->cam_head_pos, impl_->cam_head_orient, impl_->cam_latest_views,
            center_pose, sym_fov);
        out_eye_idx = 0;
        out_pose = compute_relative_eye_pose_from(
            center_pose, sym_fov, impl_->cam_latest_views, impl_->cam_views_valid,
            eff_anchor, impl_->cam_anchor_yaw, 0.0f, false, head_aim);
        return true;
    }
    return false;
}

bool XrTheaterSession::acquire_stereo_pair(EyeRenderTargetPose& out_left,
                                           EyeRenderTargetPose& out_right,
                                           const HeadAimTracking* override_aim) {
    if (!impl_) return false;
    const HeadAimTracking head_aim = override_aim ? *override_aim : impl_->query_head_aim();
    std::lock_guard<std::mutex> cl(impl_->cam_mutex);
    if (!impl_->cam_active || !impl_->cam_views_valid || impl_->cam_mode != RenderMode::StereoSBS) {
        return false;
    }

    const bool use_asym = impl_->sbs_asym_cfg.load(std::memory_order_relaxed);
    const XrFovf sym_fov = make_sym_fov(impl_->cam_latest_views);
    const XrFovf fov_l = use_asym ? impl_->cam_latest_views[0].fov : sym_fov;
    const XrFovf fov_r = use_asym ? impl_->cam_latest_views[1].fov : sym_fov;
    const math::Vec3 eff_anchor = impl_->effective_anchor(impl_->cam_anchor_pos);

    out_left = compute_relative_eye_pose_from(
        impl_->cam_latest_views[0].pose, fov_l, impl_->cam_latest_views, impl_->cam_views_valid,
        eff_anchor, impl_->cam_anchor_yaw, impl_->cam_ipd_scale, true, head_aim);
    out_right = compute_relative_eye_pose_from(
        impl_->cam_latest_views[1].pose, fov_r, impl_->cam_latest_views, impl_->cam_views_valid,
        eff_anchor, impl_->cam_anchor_yaw, impl_->cam_ipd_scale, true, head_aim);

    impl_->shot_hands = impl_->cam_hands;
    impl_->shot_head_pos = {
        0.5f * (impl_->cam_latest_views[0].pose.position.x + impl_->cam_latest_views[1].pose.position.x),
        0.5f * (impl_->cam_latest_views[0].pose.position.y + impl_->cam_latest_views[1].pose.position.y),
        0.5f * (impl_->cam_latest_views[0].pose.position.z + impl_->cam_latest_views[1].pose.position.z),
    };
    impl_->shot_valid = true;

    PendingStereoPair psp{};
    psp.pose[0] = impl_->cam_latest_views[0].pose;
    psp.pose[1] = impl_->cam_latest_views[1].pose;
    psp.fov[0] = fov_l;
    psp.fov[1] = fov_r;
    psp.aim = head_aim;
    psp.anchor_pos = eff_anchor;
    psp.anchor_yaw = impl_->cam_anchor_yaw;
    if (impl_->pending_stereo_pairs.size() >= 4) {
        impl_->pending_stereo_pairs.pop_front();
        impl_->queue_drops.fetch_add(1, std::memory_order_relaxed);
    }
    impl_->pending_stereo_pairs.push_back(psp);
    return true;
}

void XrTheaterSession::set_head_aim_query(HeadAimQueryFn fn) {
    Impl& d = ensure_impl();
    std::lock_guard<std::mutex> ql(d.head_aim_query_mutex);
    d.head_aim_query = std::move(fn);
}

void XrTheaterSession::set_muzzle_origin_query(MuzzleOriginQueryFn fn) {
    Impl& d = ensure_impl();
    std::lock_guard<std::mutex> ql(d.head_aim_query_mutex);
    d.muzzle_origin_query = std::move(fn);
}

bool XrTheaterSession::get_latest_head_euler(float& out_yaw_rad, float& out_pitch_rad) const {
    float head_yaw = 0.0f;
    bool hand_tracked = false;
    return get_latest_aim_euler(false, 0.0f, out_yaw_rad, out_pitch_rad, head_yaw, hand_tracked);
}

bool XrTheaterSession::get_latest_aim_euler(bool use_hand,
                                            float hand_pitch_offset_deg,
                                            float& out_yaw_rad,
                                            float& out_pitch_rad,
                                            float& out_head_yaw_rad,
                                            bool& out_hand_tracked) const {
    if (!impl_) return false;
    std::lock_guard<std::mutex> cl(impl_->cam_mutex);
    if (!impl_->cam_active || !impl_->cam_views_valid) {
        return false;
    }
    float head_yaw = 0.0f;
    float head_pitch = 0.0f;
    float head_roll = 0.0f;
    math::extract_euler_yxz(impl_->cam_head_orient, head_yaw, head_pitch, head_roll);
    out_head_yaw_rad = head_yaw;

    if (!use_hand) {
        out_yaw_rad = head_yaw;
        out_pitch_rad = head_pitch;
        out_hand_tracked = false;
        return true;
    }

    math::Vec3 hand_pos{};
    math::Quat q_hand{};
    bool two_handed = false;
    bool left_handed = false;
    if (impl_->resolve_primary_hand_locked(impl_->cam_hands, hand_pitch_offset_deg, hand_pos, q_hand, two_handed, left_handed)) {
        float hand_roll = 0.0f;
        math::extract_euler_yxz(q_hand, out_yaw_rad, out_pitch_rad, hand_roll);
        impl_->last_valid_hand_yaw = out_yaw_rad;
        impl_->last_valid_hand_pitch = out_pitch_rad;
        impl_->has_last_valid_hand = true;
        out_hand_tracked = true;
        return true;
    }

    out_hand_tracked = false;
    if (impl_->has_last_valid_hand) {
        out_yaw_rad = impl_->last_valid_hand_yaw;
        out_pitch_rad = impl_->last_valid_hand_pitch;
    } else {
        out_yaw_rad = head_yaw;
        out_pitch_rad = head_pitch;
    }
    return true;
}

bool XrTheaterSession::get_weapon_hand_pose(float hand_pitch_offset_deg,
                                            WeaponHandPose& out_pose,
                                            const HeadAimTracking* override_aim,
                                            bool newest_hands) const {
    out_pose = WeaponHandPose{};
    if (!impl_) return false;
    const HeadAimTracking aim = override_aim ? *override_aim : impl_->query_head_aim();
    std::lock_guard<std::mutex> cl(impl_->cam_mutex);
    if (!impl_->cam_active || !impl_->cam_views_valid) {
        return false;
    }
    out_pose.anchor_pos = impl_->effective_anchor(impl_->cam_anchor_pos);
    const bool as_drawn = impl_->shot_valid && !newest_hands;
    out_pose.head_pos = as_drawn ? impl_->shot_head_pos : impl_->cam_head_pos;
    out_pose.head_valid = true;
    out_pose.aim_yaw_rad = aim.live ? aim.applied_yaw : impl_->cam_anchor_yaw;
    out_pose.aim_pitch_rad = aim.live ? aim.applied_pitch : 0.0f;
    out_pose.is_hand_aim = aim.live && aim.is_hand;
    if (!impl_->resolve_primary_hand_locked(as_drawn ? impl_->shot_hands : impl_->cam_hands, hand_pitch_offset_deg,
                                            out_pose.hand_pos, out_pose.hand_orient,
                                            out_pose.two_handed, out_pose.left_handed)) {
        out_pose.valid = false;
        return true;
    }
    out_pose.valid = true;
    return true;
}

void XrTheaterSession::set_weapon_smoothing(int level) {
    Impl& d = ensure_impl();
    const int v = std::clamp(level, 0, 3);
    if (d.weapon_smoothing_cfg.exchange(v, std::memory_order_relaxed) != v) {
        log::write("xr: weapon_smoothing -> %d", v);
    }
}

void XrTheaterSession::set_vr_delay(int delay_frames) {
    Impl& d = ensure_impl();
    const int clamped = std::clamp(delay_frames, 0, 2);
    d.vr_delay_cfg.store(clamped, std::memory_order_relaxed);
    d.resync_requested.store(true, std::memory_order_relaxed);
    log::write("xr: vr_delay -> %d", clamped);
}

int XrTheaterSession::cycle_vr_delay() {
    Impl& d = ensure_impl();
    const int cur = d.vr_delay_cfg.load(std::memory_order_relaxed);
    const int next = (cur + 1) % 3;
    set_vr_delay(next);
    return next;
}

void XrTheaterSession::set_stereo_delay(int delay_frames) {
    Impl& d = ensure_impl();
    const int clamped = std::clamp(delay_frames, 0, 2);
    d.stereo_delay_cfg.store(clamped, std::memory_order_relaxed);
    d.resync_requested.store(true, std::memory_order_relaxed);
    log::write("xr: stereo_delay -> %d", clamped);
}

int XrTheaterSession::cycle_stereo_delay() {
    Impl& d = ensure_impl();
    const int cur = d.stereo_delay_cfg.load(std::memory_order_relaxed);
    const int next = (cur == 1) ? 0 : ((cur == 0) ? 2 : 1);
    set_stereo_delay(next);
    return next;
}

void XrTheaterSession::set_stereo_asym_fov(bool asym) {
    Impl& d = ensure_impl();
    d.stereo_asym_cfg.store(asym, std::memory_order_relaxed);
    d.resync_requested.store(true, std::memory_order_relaxed);
    log::write("xr: stereo_fov -> %s", asym ? "asym" : "sym");
}

void XrTheaterSession::set_sbs_asym_fov(bool asym) {
    Impl& d = ensure_impl();
    d.sbs_asym_cfg.store(asym, std::memory_order_relaxed);
    d.resync_requested.store(true, std::memory_order_relaxed);
    log::write("xr: sbs_fov -> %s", asym ? "asym" : "sym");
}

void XrTheaterSession::set_vr_reticle(bool enable) {
    Impl& d = ensure_impl();
    d.vr_reticle_cfg.store(enable, std::memory_order_relaxed);
    log::write("xr: vr_reticle -> %d", enable ? 1 : 0);
}

void XrTheaterSession::set_reticle_scale(float scale) {
    Impl& d = ensure_impl();
    const float clamped = std::clamp(scale, 0.25f, 2.0f);
    d.reticle_scale_cfg.store(clamped, std::memory_order_relaxed);
    log::write("xr: reticle_scale -> %.2f", clamped);
}

void XrTheaterSession::set_reticle_depth_m(float depth_m) {
    Impl& d = ensure_impl();
    const float clamped = std::clamp(depth_m, 1.0f, 100.0f);
    d.reticle_depth_cfg.store(clamped, std::memory_order_relaxed);
    log::write("xr: reticle_depth -> %.1fm", clamped);
}

void XrTheaterSession::set_reticle_style(int style) {
    Impl& d = ensure_impl();
    const int clamped = (style != 0) ? 1 : 0;
    d.reticle_style_cfg.store(clamped, std::memory_order_relaxed);
    log::write("xr: reticle_style -> %s", clamped ? "dot" : "crosshair");
}

void XrTheaterSession::set_world_scale(float world_scale) {
    Impl& d = ensure_impl();
    const float clamped = std::clamp(world_scale, 0.25f, 4.0f);
    d.world_scale_cfg.store(clamped, std::memory_order_relaxed);
}

void XrTheaterSession::set_left_handed(bool left_handed) {
    Impl& d = ensure_impl();
    d.left_handed_cfg.store(left_handed, std::memory_order_relaxed);
    log::write("xr: left_handed -> %d", left_handed ? 1 : 0);
}

void XrTheaterSession::set_two_handed_grip(bool enable) {
    Impl& d = ensure_impl();
    d.two_handed_grip_cfg.store(enable, std::memory_order_relaxed);
    if (!enable) {
        d.two_handed_active_state.store(false, std::memory_order_relaxed);
    }
    log::write("xr: two_handed_grip -> %d", enable ? 1 : 0);
}

bool XrTheaterSession::is_two_handed_active() const {
    if (!impl_) return false;
    return impl_->two_handed_active_state.load(std::memory_order_relaxed);
}

void XrTheaterSession::set_height_offset_m(float offset_m) {
    Impl& d = ensure_impl();
    const float clamped = std::clamp(offset_m, -0.60f, 0.60f);
    d.height_offset_m_cfg.store(clamped, std::memory_order_relaxed);
    log::write("xr: height_offset_m -> %+.2fm", clamped);
}

void XrTheaterSession::set_vignette_strength(float strength) {
    Impl& d = ensure_impl();
    d.vignette_strength_cfg.store(std::clamp(strength, 0.0f, 0.90f), std::memory_order_relaxed);
}

void XrTheaterSession::set_menu_overlay(bool visible,
                                        const uint8_t* rgba,
                                        uint32_t w,
                                        uint32_t h,
                                        uint32_t version) {
    Impl& d = ensure_impl();
    std::lock_guard<std::mutex> ml(d.menu_mutex);
    d.menu_visible = visible;
    if (visible && rgba != nullptr && w > 0 && h > 0 &&
        (version != d.menu_staged_version || w != d.menu_staged_w || h != d.menu_staged_h)) {
        const size_t bytes = static_cast<size_t>(w) * h * 4u;
        d.menu_staged_rgba.assign(rgba, rgba + bytes);
        d.menu_staged_w = w;
        d.menu_staged_h = h;
        d.menu_staged_version = version;
    }
}

void XrTheaterSession::set_vr_hud(bool enable) {
    Impl& d = ensure_impl();
    d.vr_hud_cfg.store(enable, std::memory_order_relaxed);
    if (!enable) {
        d.hud_cleared_frames.store(0, std::memory_order_relaxed);
        d.hud_clear_armed.store(false, std::memory_order_relaxed);
    }
    log::write("xr: vr_hud -> %d", enable ? 1 : 0);
}

void XrTheaterSession::set_vr_hud_scale(float scale) {
    Impl& d = ensure_impl();
    const float clamped = std::clamp(scale, 0.4f, 2.0f);
    d.vr_hud_scale_cfg.store(clamped, std::memory_order_relaxed);
    log::write("xr: vr_hud_scale -> %.2f", clamped);
}

void XrTheaterSession::set_vr_hud_opacity(float opacity) {
    Impl& d = ensure_impl();
    const float clamped = std::clamp(opacity, 0.2f, 1.0f);
    d.vr_hud_opacity_cfg.store(clamped, std::memory_order_relaxed);
    log::write("xr: vr_hud_opacity -> %.2f", clamped);
}

void XrTheaterSession::set_vr_hud_depth_m(float depth_m) {
    Impl& d = ensure_impl();
    const float clamped = std::clamp(depth_m, 0.8f, 10.0f);
    d.vr_hud_depth_cfg.store(clamped, std::memory_order_relaxed);
    log::write("xr: vr_hud_depth -> %.2fm", clamped);
}

void XrTheaterSession::set_vr_hud_mask_center(bool mask) {
    Impl& d = ensure_impl();
    d.vr_hud_mask_center_cfg.store(mask, std::memory_order_relaxed);
    log::write("xr: vr_hud_mask_center -> %d", mask ? 1 : 0);
}

void XrTheaterSession::set_haptic_rumble(float left_amp, float right_amp) {
    Impl& d = ensure_impl();
    d.haptic_left_req.store(std::clamp(left_amp, 0.0f, 1.0f), std::memory_order_relaxed);
    d.haptic_right_req.store(std::clamp(right_amp, 0.0f, 1.0f), std::memory_order_relaxed);
}

void XrTheaterSession::clear_backbuffer_for_hud(IDXGISwapChain* swap_chain,
                                                ID3D11Device* device,
                                                ID3D11DeviceContext* context) {
    if (!impl_ || !swap_chain || !device || !context) {
        return;
    }
    if (!impl_->hud_clear_armed.load(std::memory_order_relaxed)) {
        return;
    }
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->hud_clear_armed.load(std::memory_order_relaxed)) {
        return;
    }
    ID3D11Texture2D* next_bb = nullptr;
    if (FAILED(swap_chain->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                     reinterpret_cast<void**>(&next_bb))) ||
        next_bb == nullptr) {
        return;
    }
    D3D11_TEXTURE2D_DESC desc{};
    next_bb->GetDesc(&desc);
    ID3D11RenderTargetView* rtv = nullptr;
    D3D11_RENDER_TARGET_VIEW_DESC rtvd{};
    rtvd.Format = make_srv_format(desc.Format, false);
    rtvd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    HRESULT hr = device->CreateRenderTargetView(next_bb, &rtvd, &rtv);
    if (FAILED(hr)) {
        hr = device->CreateRenderTargetView(next_bb, nullptr, &rtv);
    }
    if (SUCCEEDED(hr) && rtv != nullptr) {
        const float clear_zero[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        context->ClearRenderTargetView(rtv, clear_zero);
        rtv->Release();
        const uint32_t prev = impl_->hud_cleared_frames.load(std::memory_order_relaxed);
        if (prev < 1000u) {
            impl_->hud_cleared_frames.store(prev + 1u, std::memory_order_relaxed);
        }
    }
    next_bb->Release();
}

void XrTheaterSession::shift_stereo_phase() {
    cycle_stereo_delay();
}

void XrTheaterSession::on_resize(uint32_t /*new_width*/, uint32_t /*new_height*/) {
    if (!impl_) return;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->quad_target.release();
    impl_->release_hud_resources();
}

void XrTheaterSession::recenter() {
    if (!impl_) return;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->recenter_pending = true;
}

void XrTheaterSession::shutdown() {
    if (!impl_) return;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->stop_waiter();
    if (impl_->session_running && impl_->session != XR_NULL_HANDLE) {
        impl_->actions.stop_haptics(impl_->session);
        xrEndSession(impl_->session);
        impl_->session_running = false;
    }
    impl_->actions.destroy();
    impl_->release_d3d_resources();
    if (impl_->view_space != XR_NULL_HANDLE) {
        xrDestroySpace(impl_->view_space);
        impl_->view_space = XR_NULL_HANDLE;
    }
    if (impl_->local_space != XR_NULL_HANDLE) {
        xrDestroySpace(impl_->local_space);
        impl_->local_space = XR_NULL_HANDLE;
    }
    if (impl_->session != XR_NULL_HANDLE) {
        xrDestroySession(impl_->session);
        impl_->session = XR_NULL_HANDLE;
    }
    if (impl_->instance != XR_NULL_HANDLE) {
        xrDestroyInstance(impl_->instance);
        impl_->instance = XR_NULL_HANDLE;
    }
    impl_->initialized = false;
}

bool XrTheaterSession::get_backbuffer_size(uint32_t& out_w, uint32_t& out_h) const {
    if (!impl_) return false;
    const uint32_t w = impl_->last_bb_w.load(std::memory_order_relaxed);
    const uint32_t h = impl_->last_bb_h.load(std::memory_order_relaxed);
    if (w == 0 || h == 0) {
        return false;
    }
    out_w = w;
    out_h = h;
    return true;
}

bool XrTheaterSession::get_target_eye_size(float vr_scale, uint32_t& out_w, uint32_t& out_h) const {
    if (!impl_) return false;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->initialized) {
        return false;
    }
    const uint32_t bb_w = impl_->last_bb_w.load(std::memory_order_relaxed);
    const uint32_t bb_h = impl_->last_bb_h.load(std::memory_order_relaxed);
    const uint32_t base_w = (impl_->rec_eye_w > 0) ? impl_->rec_eye_w : bb_w;
    const uint32_t base_h = (impl_->rec_eye_h > 0) ? impl_->rec_eye_h : bb_h;
    if (base_w == 0 || base_h == 0) {
        return false;
    }
    const uint32_t max_w = std::min(impl_->max_swap_w, 4096u);
    const uint32_t max_h = std::min(impl_->max_swap_h, 4096u);
    math::fit_eye_size(base_w, base_h, vr_scale, max_w, max_h, out_w, out_h);
    return (out_w >= 256u && out_h >= 256u);
}

PerfWindowStats XrTheaterSession::consume_perf_window_stats() {
    PerfWindowStats out{};
    if (!impl_) return out;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    out.max_frame_ms = static_cast<float>(impl_->window_max_frame_ms);
    out.max_game_ms = static_cast<float>(impl_->window_max_game_ms);
    out.spikes_16ms = impl_->window_spikes_16ms;
    out.spikes_25ms = impl_->window_spikes_25ms;
    impl_->window_max_frame_ms = 0.0;
    impl_->window_max_game_ms = 0.0;
    impl_->window_spikes_16ms = 0;
    impl_->window_spikes_25ms = 0;
    return out;
}

XrStatusSnapshot XrTheaterSession::status() const {
    XrStatusSnapshot snap{};
    if (!impl_) return snap;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    snap.initialized = impl_->initialized;
    snap.session_running = impl_->session_running;
    snap.runtime_name = impl_->runtime_name;
    snap.system_name = impl_->system_name;
    snap.rec_eye_width = impl_->rec_eye_w;
    snap.rec_eye_height = impl_->rec_eye_h;
    snap.quad_width = impl_->quad_target.width;
    snap.quad_height = impl_->quad_target.height;
    snap.eye_width = impl_->eye_targets[0].width;
    snap.eye_height = impl_->eye_targets[0].height;
    snap.bb_width = impl_->last_bb_w.load(std::memory_order_relaxed);
    snap.bb_height = impl_->last_bb_h.load(std::memory_order_relaxed);
    snap.frames_submitted = impl_->frames_submitted.load(std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> cl(impl_->cam_mutex);
        const bool is_sbs = (impl_->cam_mode == RenderMode::StereoSBS);
        snap.pending_queue_depth = static_cast<uint32_t>(
            is_sbs ? impl_->pending_stereo_pairs.size() : impl_->pending_frames.size());
        snap.left_hand_valid = impl_->cam_hands.valid[0];
        snap.right_hand_valid = impl_->cam_hands.valid[1];
        const int pri = impl_->left_handed_cfg.load(std::memory_order_relaxed) ? 0 : 1;
        if (impl_->cam_hands.valid[pri]) {
            constexpr float kRadToDeg = 57.2957795f;
            float hy = 0.0f, hp = 0.0f, hr = 0.0f;
            math::extract_euler_yxz(impl_->cam_hands.orient[pri], hy, hp, hr);
            snap.right_hand_euler_deg[0] = hy * kRadToDeg;
            snap.right_hand_euler_deg[1] = hp * kRadToDeg;
        }
    }
    snap.two_handed_active = impl_->two_handed_active_state.load(std::memory_order_relaxed);
    snap.left_handed = impl_->left_handed_cfg.load(std::memory_order_relaxed);
    snap.height_offset_m = impl_->height_offset_m_cfg.load(std::memory_order_relaxed);
    snap.reticle_style = impl_->reticle_style_cfg.load(std::memory_order_relaxed);
    snap.vignette_strength = impl_->vignette_strength_cfg.load(std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> ml(impl_->menu_mutex);
        snap.menu_visible = impl_->menu_visible;
    }
    snap.queue_drops = impl_->queue_drops.load(std::memory_order_relaxed);
    snap.queue_misses = impl_->queue_misses.load(std::memory_order_relaxed);
    snap.avg_frame_ms = static_cast<float>(impl_->ema_frame_ms);
    snap.avg_fps = (impl_->ema_frame_ms > 0.1) ? static_cast<float>(1000.0 / impl_->ema_frame_ms) : 0.0f;
    snap.avg_game_ms = static_cast<float>(impl_->ema_game_ms);
    snap.avg_wait_ms = static_cast<float>(impl_->ema_wait_ms);
    snap.avg_blit_ms = static_cast<float>(impl_->ema_blit_ms);
    snap.avg_end_ms = static_cast<float>(impl_->ema_end_ms);
    snap.predicted_period_ms = static_cast<float>(impl_->last_period_ms);
    snap.vr_delay = impl_->vr_delay_cfg.load(std::memory_order_relaxed);
    snap.stereo_delay = impl_->stereo_delay_cfg.load(std::memory_order_relaxed);
    snap.stereo_asym_fov = impl_->stereo_asym_cfg.load(std::memory_order_relaxed);
    snap.sbs_asym_fov = impl_->sbs_asym_cfg.load(std::memory_order_relaxed);
    snap.vr_reticle = impl_->vr_reticle_cfg.load(std::memory_order_relaxed);
    snap.reticle_scale = impl_->reticle_scale_cfg.load(std::memory_order_relaxed);
    snap.reticle_depth_m = impl_->reticle_depth_cfg.load(std::memory_order_relaxed);
    snap.vr_hud = impl_->vr_hud_cfg.load(std::memory_order_relaxed);
    snap.vr_hud_scale = impl_->vr_hud_scale_cfg.load(std::memory_order_relaxed);
    snap.vr_hud_opacity = impl_->vr_hud_opacity_cfg.load(std::memory_order_relaxed);
    snap.vr_hud_depth_m = impl_->vr_hud_depth_cfg.load(std::memory_order_relaxed);
    snap.vr_hud_mask_center = impl_->vr_hud_mask_center_cfg.load(std::memory_order_relaxed);
    snap.vr_hud_active = impl_->hud_active_last_frame.load(std::memory_order_relaxed);
    snap.native_eye_rt = impl_->last_used_native_eye_rt.load(std::memory_order_relaxed);
    snap.session_state = static_cast<int>(impl_->session_state);
    snap.head_valid = impl_->head_valid;
    snap.head_pos = impl_->head_pos;
    snap.head_orient = impl_->head_orient;
    snap.anchor_pos = impl_->anchor_pos;
    snap.anchor_yaw = impl_->anchor_yaw;
    snap.last_ret_u[0] = impl_->last_ret_u[0];
    snap.last_ret_u[1] = impl_->last_ret_u[1];
    snap.last_ret_v[0] = impl_->last_ret_v[0];
    snap.last_ret_v[1] = impl_->last_ret_v[1];
    if (impl_->head_valid) {
        constexpr float kRadToDeg = 57.2957795f;
        float hy = 0.0f, hp = 0.0f, hr = 0.0f;
        math::extract_euler_yxz(impl_->head_orient, hy, hp, hr);
        snap.head_euler_deg[0] = hy * kRadToDeg;
        snap.head_euler_deg[1] = hp * kRadToDeg;
        snap.head_euler_deg[2] = hr * kRadToDeg;
    }
    snap.views_valid = impl_->views_valid;
    if (impl_->views_valid) {
        constexpr float kRadToDeg = 57.2957795f;
        for (int i = 0; i < 2; ++i) {
            const math::Quat vq{
                impl_->latest_views[i].pose.orientation.x,
                impl_->latest_views[i].pose.orientation.y,
                impl_->latest_views[i].pose.orientation.z,
                impl_->latest_views[i].pose.orientation.w,
            };
            float vy = 0.0f, vp = 0.0f, vr = 0.0f;
            math::extract_euler_yxz(vq, vy, vp, vr);
            snap.view_yaw_deg[i] = vy * kRadToDeg;
        }
    }
    snap.ipd_m = impl_->ipd_m;
    std::memcpy(snap.left_fov_deg, impl_->left_fov_deg, sizeof(snap.left_fov_deg));
    std::memcpy(snap.right_fov_deg, impl_->right_fov_deg, sizeof(snap.right_fov_deg));
    snap.last_error = impl_->last_error;
    return snap;
}

}  // namespace swbfvr::xr
