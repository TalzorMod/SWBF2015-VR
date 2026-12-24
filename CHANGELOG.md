# Changelog

All notable changes to **SWBF2015-VR** by **TalzorMod** are documented in this file.

## [1.0.0] — Initial Public Release

### Core Native VR Rendering
- **Native Frostbite 3 Dual-Eye Stereo Rendering (`StereoSBS`)**: Hooks `WorldRenderModule::buildWorldViews` to render true native per-eye D3D11 textures (up to `4096×3288`/eye) with asymmetric OpenXR eye frustums, exact IPD, and zero-shake frame-matched camera synchronization (`cam_match = 100%`).
- **6DOF Mono & Theater Modes**: Cycle cleanly between **Theater → Stereo-3D (`StereoSBS`) → 6DOF Mono (`Mono6DOF`)** via `F6` or `Menu + B`.
- **Projective Sky & Cloud Fix**: Fixes Frostbite's `PhysicalSky` and `ScreenRenderer::EyeVec` frustum rays for asymmetric VR FOVs, eliminating skybox lens distortion and cloud drift.
- **Frostbite Visual Quality Suite**:
  - Native **Frostbite SMAA 1x** (`sbs_aa_mode = smaa`) and **Per-Eye Independent TAA** (`sbs_aa_mode = taa`) plus `fxaa` / `none`.
  - **Stereo-Safe Single-Frame HBAO** (`vr_hbao = 1`, temporal filter disabled to eliminate stereo ghosting).
  - **LOD, Texture Mip Bias & 16× Anisotropy** (`vr_lod_scale = 1.35`, `vr_mip_bias = -0.32`, `vr_anisotropy = 16`).
  - Automatic 1-pass linear resample bypass at `1:1` native eye resolution (`sbs_res_scale = 1.00`) plus unlocked internal Frostbite SSAA support (`sbs_res_scale > 1.0`).

### Aiming, Weapons, HUD & Immersion
- **Decoupled 6DOF Hand-Aim & Head-Aim (`F11` / `Menu + X`)**: Aim freely with your VR motion controller (cyan 3D stereo reticle) or with head look (gold reticle), with exact 6DOF room-scale parallax projection.
- **6DOF First-Person Weapon Tracking**: Hooks `WorldViewDesc::m_firstPersonTransform` and fixes Frostbite's narrow flat-screen 1P weapon FOV override so blasters sit naturally in 3D stereo space and follow hand position and wrist roll.
- **Two-Handed Weapon Stabilization ("Virtual Stock")**: Hold off-hand Grip near the foregrip (`10–65 cm`) in Hand-Aim mode to steady your aim across both hands with haptic lock confirmation and Star Card bumper protection.
- **Real In-Game 2D HUD in 3D VR (`F7` / `Menu + Y`)**: Captures Frostbite's live 2D HUD/menus onto a floating 3D stereo plane (`2.2 m` depth) with automatic center-crosshair masking while aiming.
- **OpenXR Controller Haptics**: Translates Frostbite `XInputSetState` rumble (blaster recoil, explosions, hits) and VR shortcut feedback directly to OpenXR controller vibration.

### In-VR Menu, Comfort & Multi-Headset Support
- **Zero-Dependency In-VR Quick-Settings Menu (`F8` / `Menu + R3`)**: Crisp 3D stereo overlay rendered directly in the D3D11 blitter with live FPS/resolution telemetry, 18 live settings, and atomic **`Save swbfvr.ini`** persistence (0 ms overhead when closed).
- **VR Comfort & Accessibility**:
  - Exact instant **Snap-Turn** (`15°–90°`) or **Smooth-Turn**.
  - Optional dynamic **Comfort Vignette** (`0%–80%`).
  - **Left-Handed Mode** (swaps 6DOF hand/weapon tracking, firing trigger, haptics, and optionally thumbsticks).
  - **Seated / Standing Height Offset** (`-0.60 m` to `+0.60 m`), consistently adjusting camera, 1P blaster, and 3D reticle.
  - **Physical VR Gestures**: Vigorous melee swing (`R3` + haptics, tuned to prevent Hand-Aim misfires) and optional off-hand cooling tap (`X`).
  - **Reticle Styles**: Tactical 3D Crosshair, minimal Center Dot, or Off.
- **Broad OpenXR Controller Profiles**: Supports Oculus/Meta Touch, Meta Touch Plus (Quest 3/3S), Meta Touch Pro, Valve Index, PSVR2 Sense (KRVR / SteamVR), Pico 4, HP Reverb G2, HTC Vive Cosmos, and WMR controllers.
- **Offline Safety Guard**: Strictly restricted to offline **Skirmish** and **Missions**; refuses multiplayer launch flags and verifies the exact `starwarsbattlefront.exe` build (`1.0.7.64833`, PE timestamp `0x586BB774`).
