#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace swbfvr::engine {

namespace offsets {

inline constexpr uint32_t kBuildTimestamp = 0x586BB774u;         // 1.0.7.64833 (Jan 2017, Denuvo)
inline constexpr uint32_t kBuildTimestampDec2026 = 0x6B06E443u;  // Dec 2026 update (Denuvo removed)

// Defaults below are the Jan 2017 addresses. engine::detect_build() rewrites them once at startup,
// before any hook is installed, when the Dec 2026 executable is running.

inline uintptr_t kSettingsManagerPtr = 0x142A4EA00ull;
inline uintptr_t kSettingsGetObjectFn = 0x143363EE0ull;
inline uintptr_t kGameRendererPtr = 0x142C390E8ull;
inline uintptr_t kDxRendererPtr = 0x142C39020ull;
inline uintptr_t kDx11RendererPtr = 0x142C3A600ull;
inline uintptr_t kDx11DepthFormatFlagAddr = 0x1427B6A9Cull;
inline uintptr_t kRenderViewUpdateFn = 0x143E443C0ull;
inline uintptr_t kAimAssistUpdateFn = 0x1442F1B50ull;
inline uintptr_t kBuildWorldViewsFn = 0x143B5D0C0ull;
inline uintptr_t kWorldViewDescCopyFn = 0x143B490C0ull;
inline uintptr_t kCreateTextureFn = 0x143ED6E40ull;
inline uintptr_t kRenderTargetViewDescCtorFn = 0x143E371E0ull;
inline uintptr_t kCreateRenderTargetViewFn = 0x143EF8250ull;
inline uintptr_t kBuildSkyQuadFn = 0x14401F0E0ull;
inline uintptr_t kPhysicalSkyAerialPerspFn = 0x144021F70ull;
inline uintptr_t kScreenQuadEyeVecFn = 0x143EB2560ull;
inline uintptr_t kScreenQuadEyeVecNameAddr = 0x142139038ull;
inline uintptr_t kSetupFirstPersonRenderViewFn = 0x1442DBDE0ull;
inline uintptr_t kSetupFirstPersonRenderViewBaseFn = 0x143B5DDA0ull;
inline uintptr_t kRvSetTransformFn = 0x143E42CF0ull;
inline uintptr_t kRvSetViewportOffsetFn = 0x143E42DB0ull;
inline constexpr uint32_t kAerialPerspShaderHash = 0xF7360720u;
inline constexpr size_t kGrViewParamsCount = 0x0054;

// Frostbite Frustum corners offset (8x float4: near/far BL, TL, BR, TR)
inline constexpr size_t kFrustumCornersOffset = 0x0060;

// PhysicalSky Aerial Perspective CS CB corner ray offsets (float3 each, preserving .w at +0x0C)
inline constexpr size_t kPhysSkyCbRayTL = 0x0318;
inline constexpr size_t kPhysSkyCbRayTR = 0x0328;
inline constexpr size_t kPhysSkyCbRayBL = 0x0338;
inline constexpr size_t kPhysSkyCbRayBR = 0x0348;

// RenderContext vtable offsets used by PhysicalSky CS & ScreenRenderer EyeVec quad
inline constexpr size_t kRenderCtxVtblSetComputeShader = 0x02A0;
inline constexpr size_t kRenderCtxVtblDrawImmediateQuad = 0x0150;

inline constexpr size_t kDx11RendererArenaOffset = 0x0008;
inline constexpr size_t kDx11RendererTierOffset = 0x0910;
inline constexpr size_t kDx11TextureD3D11ResourceOffset = 0x00A0;
inline constexpr size_t kDx11RtvWidthOffset = 0x0014;
inline constexpr size_t kDx11RtvHeightOffset = 0x0018;
inline constexpr size_t kDx11RtvColorCountOffset = 0x0020;
inline constexpr size_t kDx11RtvD3D11Rtv0Offset = 0x0050;

// WorldRenderModule & WorldViewDesc fields (0x143B5D0C0 / 0x143B493E0 / 0x14407FF6F)
inline constexpr size_t kWrmViewsBegin = 0xB390;
inline constexpr size_t kWrmViewsEnd = 0xB398;
inline constexpr size_t kWrmViewsCap = 0xB3A0;
inline constexpr size_t kWorldViewDescSize = 0x1C40;
inline constexpr size_t kWvdViewType = 0x0010;
inline constexpr size_t kWvdRenderWidth = 0x0020;
inline constexpr size_t kWvdRenderHeight = 0x0024;
inline constexpr size_t kWvdMaxRenderWidth = 0x0028;
inline constexpr size_t kWvdMaxRenderHeight = 0x002C;
inline constexpr size_t kWvdViewportRect = 0x0050;
inline constexpr size_t kWvdEnableResScale = 0x0030;
inline constexpr size_t kWvdOutputColor = 0x0038;
inline constexpr size_t kWvdOutputDepth = 0x0040;
// WorldViewDesc RenderView slots (each 0x530 bytes; verified in buildWorldViews 0x143B5D420,
// GameRenderer 0x143E69D0B, WorldRenderer 0x144066AB3 / 0x144080B75):
//   +0x00C0: MainView       (current frame, InfiniteFarPlane=1)
//   +0x05F0: CullView       (current frame, InfiniteFarPlane=0; active cull/LOD/ViewConstants)
//   +0x0B20: PrevView       (previous frame, copied from kGrPrevRenderViews via view_params+0x530)
//   +0x1050: ShadowCullView (populated internally by WorldRenderer shadow pass)
//   +0x1580: ForegroundView (current frame, enabled when +0x1AB0 != 0)
inline constexpr size_t kWvdMainView = 0x00C0;
inline constexpr size_t kWvdCullView = 0x05F0;
inline constexpr size_t kWvdPrevView = 0x0B20;
inline constexpr size_t kWvdShadowCullView = 0x1050;
inline constexpr size_t kWvdForegroundView = 0x1580;
inline constexpr size_t kWvdForegroundEnable = 0x1AB0;
inline constexpr size_t kWvdFirstPersonTransform = 0x1AC0;
inline constexpr size_t kWvdPrevFirstPersonTransform = 0x1B50;
inline constexpr size_t kWvdLocalPlayerId = 0x1C30;
inline constexpr size_t kWvdViewId1 = 0x1C34;
inline constexpr size_t kWvdViewId2 = 0x1C38;
inline constexpr size_t kWvdViewId3 = 0x1C3C;

// AimAssist (m_fpsAimer) fields (0x1442F1B50 / 0x1442F0940 / 0x1442F0AE0)
inline constexpr size_t kAimAssistYaw = 0x0014;
inline constexpr size_t kAimAssistPitch = 0x0018;
inline constexpr size_t kAimAssistYawTarget = 0x0060;
inline constexpr size_t kAimAssistPitchTarget = 0x0064;
inline constexpr size_t kAimAssistTurnTimer = 0x00C0;  // Dec 2026 only: seconds the stick has been held over
inline constexpr size_t kGrViewParams = 0x0058;
inline constexpr size_t kGrPrevRenderViews = 0x0068;

// RenderView fields (0x143E443C0 / 0x143E3C490 / 0x143E451E0 / 0x143E44B30 / 0x143E44E70)
inline constexpr size_t kRvLocalTransform = 0x0000;
inline constexpr size_t kRvTransform = 0x0040;
inline constexpr size_t kRvViewportOffset = 0x0090;
inline constexpr size_t kRvViewportScale = 0x0098;
inline constexpr size_t kRvProjectionMode = 0x00E0;
inline constexpr size_t kRvFovY = 0x00E4;
inline constexpr size_t kRvNearPlane = 0x00FC;
inline constexpr size_t kRvFarPlane = 0x0100;
inline constexpr size_t kRvAspect = 0x0104;
inline constexpr size_t kRvSubpixelOffset = 0x0110;
inline constexpr size_t kRvInfiniteFarPlane = 0x0120;
inline constexpr size_t kRvReversedZ = 0x0121;
inline constexpr size_t kRvDirtyFlags = 0x0130;
inline constexpr size_t kRvFrustum = 0x0140;
inline constexpr size_t kRvFovX = 0x02A0;
inline constexpr size_t kRvViewMatrix = 0x02B0;
inline constexpr size_t kRvViewMatrixInverse = 0x0330;
inline constexpr size_t kRvProjectionMatrix = 0x0370;
inline constexpr size_t kRvProjectionMatrixTranspose = 0x03F0;
inline constexpr size_t kRvProjectionMatrixInverse = 0x0430;
inline constexpr size_t kRvViewProjection = 0x0470;
inline constexpr size_t kRvViewProjectionTranspose = 0x04B0;
inline constexpr size_t kRvViewProjectionInverse = 0x04F0;

inline uintptr_t kGameRenderSettingsPtr = 0x14281C858ull;
inline uintptr_t kWorldRenderSettingsPtr = 0x142AEF508ull;
inline uintptr_t kUISettingsPtr = 0x14281C8E0ull;

inline uintptr_t kCiGameRenderSettings = 0x142FE8D30ull;
inline uintptr_t kCiWorldRenderSettings = 0x142FF6220ull;
inline uintptr_t kCiGlobalPostProcessSettings = 0x142FE82B0ull;
inline uintptr_t kCiMeshSettings = 0x142FE8670ull;
inline uintptr_t kCiShaderSystemSettings = 0x142FE7EF0ull;
inline uintptr_t kCiUISettings = 0x142FD47D0ull;
inline uintptr_t kCiVRSettings = 0x14300F9D0ull;

// GameRenderSettings fields
inline constexpr size_t kGrsResolutionScale = 0x0014;
inline constexpr size_t kGrsResolutionScaleMax = 0x0018;
inline constexpr size_t kGrsNearPlane = 0x0024;
inline constexpr size_t kGrsForceFov = 0x002C;
inline constexpr size_t kGrsFovMultiplier = 0x0030;
inline constexpr size_t kGrsBlurEnable = 0x00B0;

// WorldRenderSettings fields
inline constexpr size_t kWrsShadowmapMinFov = 0x0040;
inline constexpr size_t kWrsShadowmapSliceCount = 0x0058;
inline constexpr size_t kWrsShadowmapViewDistance = 0x0064;
inline constexpr size_t kWrsMultisampleCount = 0x00C4;
inline constexpr size_t kWrsShadowmapsEnable = 0x0144;
inline constexpr size_t kWrsShadowmapCullVolumeEnable = 0x014B;
inline constexpr size_t kWrsShadowmapAccumEnable = 0x014E;
inline constexpr size_t kWrsShadowmapAccumReuseEnable = 0x014F;
inline constexpr size_t kWrsShadowmapForegroundEnable = 0x0154;
inline constexpr size_t kWrsShadowmapStereoShared = 0x0156;
inline constexpr size_t kWrsDrawListStereoShared = 0x0157;
inline constexpr size_t kWrsApplyShadowmapsEnable = 0x015B;
inline constexpr size_t kWrsGenerateShadowmapsEnable = 0x015C;
inline constexpr size_t kWrsSimpleShadowmapsEnable = 0x015D;
inline constexpr size_t kWrsMotionBlurEnable = 0x0161;
inline constexpr size_t kWrsPostProcessAntialiasingMode = 0x0278;
inline constexpr size_t kWrsTemporalAASharpness = 0x0280;
inline constexpr size_t kWrsRenderScaleResampleMode = 0x02BC;
inline constexpr size_t kWrsCloudShadowEnable = 0x03CE;
inline constexpr size_t kWrsShadowOcclusionCullingEnable = 0x0402;
inline constexpr size_t kWrsSmaaVelocityReprojectionEnable = 0x0418;
inline constexpr size_t kWrsSmaaUseStencil = 0x0419;
inline constexpr size_t kWrsSmaaPredicatedThresholdingEnable = 0x041A;
inline constexpr size_t kWrsTemporalAAHistorySharpeningEnable = 0x0420;
inline constexpr size_t kWrsRenderScaleResampleEnable = 0x0421;
inline constexpr size_t kWrsVrHmdLensDistortionEnable = 0x0425;
inline constexpr size_t kWrsVrHmdLateReprojectionEnable = 0x0426;
inline constexpr size_t kWrsLocalReflectionEnable = 0x042C;
inline constexpr size_t kWrsVolumetricLightingTemporalAAEnable = 0x0465;
inline constexpr size_t kWrsSoldierRenderFirstPersonTransformEnable = 0x0479;
inline constexpr size_t kWrsForceTemporalAAOff = 0x047E;

// GlobalPostProcessSettings fields
inline constexpr size_t kPpsForceDofEnable = 0x00C4;
inline constexpr size_t kPpsForceDofBlurFactor = 0x00C8;
inline constexpr size_t kPpsForceDofBlurAdd = 0x00CC;
inline constexpr size_t kPpsForceSimpleDofBlurMax = 0x00E4;
inline constexpr size_t kPpsForceSpriteDofBlurMax = 0x00F8;
inline constexpr size_t kPpsDynamicAOMethod = 0x01A0;
inline constexpr size_t kPpsBlurEnable = 0x0234;
inline constexpr size_t kPpsVignetteEnable = 0x0244;
inline constexpr size_t kPpsFilmGrainEnable = 0x024B;
inline constexpr size_t kPpsSpriteDofEnable = 0x0251;
inline constexpr size_t kPpsDynamicAOEnable = 0x025B;
inline constexpr size_t kPpsIronsightsDofEnable = 0x0263;
inline constexpr size_t kPpsDynamicAOTemporalFilterEnable = 0x026C;

// UISettings fields
inline constexpr size_t kUisDrawEnable = 0x0048;

// MeshSettings fields (0x142FE8670; verified at 0x143E838B6 / 0x1438F7FB0)
inline constexpr size_t kMsGlobalLodScale = 0x0024;
inline constexpr size_t kMsShadowDistanceScale = 0x0028;

// ShaderSystemSettings fields (0x142FE7EF0; verified at 0x143E8A914)
inline constexpr size_t kSssMipmapBias = 0x0064;
inline constexpr size_t kSssForceMaxAnisotropy = 0x0070;

// Verified Frostbite PostProcessAAMode enum (0x1430CBB90)
inline constexpr uint32_t kAaModeNone = 0u;
inline constexpr uint32_t kAaModeFxaaHigh = 3u;
inline constexpr uint32_t kAaModeSmaa1x = 6u;
inline constexpr uint32_t kAaModeTemporalAA = 8u;

// Verified Frostbite ScaleResampleMode enum (0x142FF44C8)
inline constexpr uint32_t kResampleLinear = 1u;
inline constexpr uint32_t kResampleBicubic = 2u;
inline constexpr uint32_t kResampleLanczos = 3u;
inline constexpr uint32_t kResampleLanczosSeparable = 4u;
inline constexpr uint32_t kResampleBicubicSharp = 5u;
inline constexpr uint32_t kResampleBicubicSharpSeparable = 6u;

// Verified Frostbite DynamicAOMethod enum
inline constexpr uint32_t kDynamicAoSsao = 0u;
inline constexpr uint32_t kDynamicAoHbao = 1u;

}  // namespace offsets

// Picks the address table for the running executable. Call once, before anything else in engine::.
bool detect_build();
// Waits until the game's code is readable and matches the table. Until it returns true,
// is_supported_build() is false and no game function is hooked or called.
bool wait_for_game_code(uint32_t timeout_ms);
bool is_supported_build();
bool is_dec2026_build();
// Compares code with `legacy` bytes (Jan 2017) or the `modern` pattern (Dec 2026, "??" = any byte).
bool code_matches(uintptr_t addr, const uint8_t* legacy, size_t legacy_len, const char* modern);

struct VrQualityConfig {
    uint32_t aa_mode = offsets::kAaModeSmaa1x;
    bool enable_hbao = true;
    bool allow_temporal_ao = false;
    uint32_t resample_mode = offsets::kResampleLanczosSeparable;
    float taa_sharpness = 1.0f;
    float lod_scale = 1.5f;
    float mip_bias = -0.35f;
    int32_t force_anisotropy = 16;
};

uint32_t parse_aa_mode(const std::string& name);
const char* aa_mode_name(uint32_t mode);
uint32_t parse_resample_mode(const std::string& name);
const char* resample_mode_name(uint32_t mode);
void compute_sbs_internal_size(uint32_t eye_vp_w,
                               uint32_t eye_vp_h,
                               float requested_scale,
                               bool use_native_rt,
                               uint32_t& out_w,
                               uint32_t& out_h);

bool is_orthonormal_transform4x4(const float m[16]);

uintptr_t get_game_renderer();
uintptr_t get_dx_renderer();
uintptr_t get_settings_manager();
uintptr_t get_game_render_settings();
uintptr_t get_world_render_settings();
uintptr_t get_ui_settings();
uintptr_t get_settings_by_class_info(uintptr_t class_info_va);
uintptr_t get_render_view();
uintptr_t get_render_view_fast();

std::string format_status();
std::string dump_game_renderer_vtable(size_t count = 32);
std::string scan_render_view();
std::string set_vr_clean(bool enable, const VrQualityConfig& quality = VrQualityConfig{});
void enforce_vr_clean(const VrQualityConfig& quality);
std::string set_force_fov(float fov_deg);
bool get_resolution_scale(float& out_scale);
std::string set_resolution_scale(float scale);
float compute_safe_resolution_scale(float requested_scale, uint32_t bb_w, uint32_t bb_h);
void enforce_resolution_scale(float scale);
std::string format_shadow_status();
std::string set_shadow_option(const std::string& opt, const std::string& val);
bool get_ui_draw(bool& out_enabled);
std::string set_ui_draw(bool enable);

struct NativeEyeTargets {
    uintptr_t color_tex[2]{};   // Frostbite Dx11Texture*
    uintptr_t depth_tex[2]{};   // Frostbite Dx11Texture*
    uintptr_t rtv[2]{};         // Frostbite Dx11RenderTargetView*
    void* d3d_color_tex[2]{};   // Underlying ID3D11Texture2D* (at color_tex + 0xA0)
    uint32_t width = 0;
    uint32_t height = 0;
    bool valid = false;
};

bool ensure_native_eye_targets(uint32_t width, uint32_t height, NativeEyeTargets& out);
void tick_deferred_rt_releases();
void release_native_eye_targets();

}  // namespace swbfvr::engine
