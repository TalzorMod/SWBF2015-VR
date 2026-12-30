# Changelog

All notable changes to **SWBF2015-VR** by **TalzorMod** are documented in this file.

## [1.3.1] — Fire From Gun Reticle Alignment, Live HUD Opacity, KRVR Stick Fix & Jan 2017 Build Fix

Thanks to **ccdeltabeta**, **rames**, and **ricogs400** for testing `v1.3.0` and sharing feedback!

### Aiming & HUD Improvements
- **`Fire From Gun` 3D Reticle Alignment**: When `Fire From Gun` is actively patching your blaster's shot origin, the 3D stereo reticle ray now projects directly from the live 3D gun muzzle instead of the soldier's camera anchor — keeping the crosshair aligned with actual blaster bolts during roomscale movement, physical turning, hip-fire, and close-range combat.
- **Live `HUD Opacity` (`vr_hud_opacity`, `20%–100%` in `10%` steps)**: Adjust the transparency of the floating 3D VR HUD live in the In-VR menu (`F8` / `Menu + R3`, right below `HUD Scale`) — ideal for starfighter cockpits and clean immersion. Pause menus automatically stay legible (`>= 85%` opacity).

### Compatibility & Controller Fixes
- **KRVR / PSVR2 Sense Thumbstick Fix**: Scoped Steam Frame controller actions (`left_bumper`, `right_bumper`, `dpad_*`) strictly to runtimes advertising `XR_VALVE_frame_controller_interaction` and disabled unsupported `thumbrest` bindings on KRVR runtimes, restoring rock-solid PSVR2 Sense thumbstick input on Apple Vision Pro + KRVR while preserving full Quest, Valve Index, and Steam Frame functionality.
- **Physical D-Pad Navigation in In-VR Menu**: Hardware D-pads (e.g. Valve Steam Frame) can now navigate and adjust the In-VR quick-settings menu directly, alongside a clean `StickDpadProcessor` release guard when brushing the modifier.
- **Jan 2017 Ultimate Edition `Fire From Gun` Fix**: Expanded dynamic Frostbite type-table discovery (`firing_data::game_image()`) to scan writable Denuvo-renamed PE data sections (`.code`, `.sdata`, `.reloc`), fixing `Fire From Gun` and automatic weapon detection on the original January 2017 Ultimate Edition executable (`0x586BB774`) as well as the December 2026 build (`0x6B06E443`).

## [1.3.0] — Fire From Gun, Per-Weapon Grip & Muzzle Offsets, Arm Sync & Turn-Speed Cap

Huge thanks to **LordBeardsteak** for contributing the Fire-From-Gun shot-origin system, automatic Frostbite weapon detection, per-weapon grip & muzzle offsets, tuned blaster presets, arm-sync alignment, smooth turn-speed cap, and menu auto-save!

### True Barrel-Origin Firing & Per-Weapon Offsets
- **Fire From Gun (`fire_from_gun = 1`)**: Resolves Frostbite's `FiringFunctionData` / `ShotConfigData` layout dynamically from runtime type tables (no hardcoded addresses, works on both Jan 2017 and Dec 2026 builds) so blaster bolts in 6DOF Hand-Aim fire directly from the drawn blaster barrel instead of the soldier's eye, with automatic restoration when switching back to Head-Aim or leaving gameplay.
- **Automatic Weapon Detection & Per-Weapon `[weapons]` Offsets**: Identifies the currently held `ClientSoldierWeapon` blueprint in the background and switches grip (`Grip Left/Right`, `Grip Down/Up`, `Grip Back/Fwd`, `Grip Angle`) and muzzle (`Muzzle Forward`, `Muzzle Down/Up`, `Muzzle Left/Right`) offsets automatically per blaster.
- **Shared vs. Own Weapon Toggle (`Offsets For`)**: Toggle any recognized weapon between its own saved offsets and shared defaults directly in the In-VR menu (`F8` / `Menu + R3`). Includes optional community-tuned presets for 9 blasters (`DH-17`, `DLT-19`, `E-11`, `EE-3`, `RT-97C`, `SE-14C`, `T-21B`, `Relby-V10`, `X-8 Night Sniper`) in `presets/weapon_offsets_example.ini`.
- **Background Auto-Save on Menu Close**: Any setting changed in the In-VR menu now saves automatically to `swbfvr.ini` on a background thread when the menu closes (no disk hitch on the render thread), while keeping the manual `Save swbfvr.ini` button.

### Aiming, Arm Stability & Performance
- **Arm Sync (`arm_sync = 1`, modes `OFF / A / B / C`)**: Eliminates subtle arm/blaster separation while moving or turning quickly by undoing the exact aim/camera transform Frostbite used when positioning first-person arms (`A` = latest aim update, `B` = previous aim update, `C` = previous camera frame).
- **Smooth Turn-Speed Cap (`turn_speed_deg = 180`, range `30–360 deg/s`)**: Caps runaway Frostbite smooth-turn stick acceleration (and resets the Dec 2026 turn-ramp timer when capped) for predictable, comfortable stick turning.
- **Low-Latency Memory Writes (`NtWriteVirtualMemory`)**: Replaces `WriteProcessMemory` with direct `NtWriteVirtualMemory` in `mem::safe_write`, avoiding multi-millisecond virtual-region queries across Frostbite's multi-gigabyte heaps during live aim and muzzle updates.
- **Diagnostic Dump Guard**: `swbfvr_weapons.txt` memory layout diagnostics are written only when `research = 1` in `swbfvr.ini`.

## [1.2.0] — Ultra-High-Res HMD Crash Fix, Head-Oriented Locomotion, HUD Scale & Steam Frame Support

Thanks to **@sharkysi**, **rames**, and **ccdeltabeta** for reporting and testing on Pimax Crystal Super and Valve Steam Frame!

### Ultra-High-Resolution HMD Stability (Pimax Crystal Super Fix — #3)
- **Proportional Native Eye Target Clamping (`<= 4096 px`)**: Headsets reporting recommended eye sizes above 4096 px (such as **Pimax Crystal Super**) now scale proportionally to fit Frostbite's 4096 px native render target limit while preserving exact aspect ratio and 1:1 native-to-swapchain pixel mapping, instead of failing target creation.
- **Safe Dec 2026 Fallback Guard**: Prevents `stereo_sbs_hook` from ever falling back to the crashing half-width path on the December 2026 build if native eye render targets are unavailable.

### Movement, Menu & Controller Improvements
- **Head-Oriented Locomotion (`locomotion_mode = head` / `hand`, default `head`)**: Rotates movement stick input from the headset frame into Frostbite's aim frame during 6DOF Hand-Aim so pushing forward always moves where you look even while pointing your blaster elsewhere. Live toggleable via **`Move Dir`** in the In-VR menu (`F8` / `Menu + R3`).
- **Live HUD Scale in In-VR Menu (`HUD Scale`, `50%–200%` in `10%` steps)**: Adjust floating 3D VR HUD readability directly inside the headset and persist via `Save swbfvr.ini`.
- **Native Valve Steam Frame Controller Support (`XR_VALVE_frame_controller_interaction`)**: Enables `/interaction_profiles/valve/frame_controller_valve` when advertised by the OpenXR runtime, mapping right-hand A/B/X/Y, dedicated L1/R1 shoulder bumpers (unaffected by two-handed grip suppression), physical left D-pad (including D-Pad Down 1P/3P toggle), and Menu button via progressive path negotiation.
- **Active OpenXR Profile Logging**: Logs `xrGetCurrentInteractionProfile` on session start and `XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED` to `swbfvr.log` for fast multi-headset input diagnostics.

## [1.1.0] — Steam / EA Dec 2026 Build Support, Weapon Sync & Community Polish

Big thanks to **LordBeardsteak** for contributing the December 2026 executable port, weapon synchronization / smoothing fixes, horizon lock, live grip offsets, thumbrest D-pad, and crash recorder, as well as **Ikaros**, **Notagameaddict**, and **dressler71** for community testing and feedback!

### Multi-Build Support & Stability
- **Steam & EA App December 2026 Build Support (`0x6B06E443`)**: Added automatic dual-build detection supporting both the original **Jan 2017 Ultimate Edition build (`0x586BB774`)** and the **Dec 2026 Denuvo-removed Steam / EA App build (`0x6B06E443`)**, including runtime code unpacking wait (`wait_for_game_code`), per-build prologue/call-target verification, and native per-eye render targets on both builds.
- **Safe VR Mode Guard on Unsupported Builds**: Refuses switching out of Theater mode when engine hooks are inactive on an unknown executable build, avoiding broken split/stretched views.
- **Crash Recorder (`swbfvr_crash.log`)**: Added a lightweight vectored exception observer recording registers, stack callers (supporting both Jan 2017 and Dec 2026 image ranges), and recent mod hook steps on fatal faults.

### Aiming, Weapons & Controls
- **Eliminated 6DOF Weapon Judder & Improved Hand-to-View Sync**:
  - Locates controller aim poses together with head views in the frame-wait thread for the exact same `predictedDisplayTime`, snapshotting head + hands when each eye view is acquired (`shot_*`).
  - Matches rendered camera transforms against an 8-entry aim update ring (`CameraAimScope` + `match_aim_record`, gated to live on-foot gameplay so vehicle/starfighter cameras never match stale on-foot history).
  - Locks the 1P weapon grip cleanly to the current hand orientation even when the game's sim-thread aimer lags by a tick.
- **Speed-Adaptive Weapon Smoothing (`weapon_smoothing`, 0–3, default `1` = Low)**: Steadies micro-jitter on a still hand while keeping fast motion responsive (`< 5 ms` lag at 1 m/s on Low).
- **Live Weapon Grip Offsets (In-VR Menu & `swbfvr.ini`)**: Added live **Grip Left/Right**, **Grip Down/Up**, **Grip Back/Fwd** (`±30 cm` in `1 cm` steps), **Grip Angle** (`±45°`), and **Reset Grip** (`[ PRESS A ]` with confirmation toast).
- **Horizon Lock (`horizon_lock = 1`)**: Ignores look-stick vertical pitch while on foot and sets aim pitch directly from headset/hand every update, eliminating vertical drift from stick input or recoil (starfighter/vehicle pitch remains unaffected).
- **Controller D-Pad via Thumbrest / Menu (`thumbrest_dpad = 1`)**: Rest left thumb on the thumbrest (or hold Menu) and push the right stick for D-pad Up/Down/Left/Right (including quick flick Down for 1P/3P toggle). Automatically retries OpenXR Touch profiles without thumbrest bindings if a runtime rejects them.
- **Valve Index Menu Fix**: Binds `Menu` on `/interaction_profiles/valve/index_controller` to **Left Trackpad Press** (`/user/hand/left/input/trackpad/force`, with fallback to `system/click`) so `Menu + R3` opens the In-VR menu without triggering the SteamVR Dashboard.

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
