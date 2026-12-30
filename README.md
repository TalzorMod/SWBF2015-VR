# SWBF2015-VR (`v1.3.1`) — by **TalzorMod**

**Native DirectX 11 OpenXR VR Mod for *Star Wars Battlefront (2015) Ultimate Edition***

> [Deutsche Anleitung / German README](README_DE.md) · Project by **[TalzorMod](https://github.com/TalzorMod)**

SWBF2015-VR is a standalone `dinput8.dll` proxy mod that brings **true native dual-eye 3D stereo VR**, **6DOF hand-aiming with barrel-origin firing (`Fire From Gun`) and per-weapon grip & muzzle offsets**, **arm-sync stabilization**, **two-handed virtual stock**, **horizon lock**, **floating 3D in-game HUD**, **controller haptics**, and an **in-headset quick-settings menu** to Frostbite 3's *Star Wars Battlefront (2015)* via **OpenXR** — no VorpX, no external injector, and no runtime dependencies.

> **IMPORTANT — OFFLINE ONLY (SKIRMISH & MISSIONS)**
> This mod is strictly built for **offline single-player Skirmish and Missions**. It includes an offline safety guard that blocks online/multiplayer launch arguments and verifies supported `starwarsbattlefront.exe` builds — both the **December 2026 Steam / EA App build** (`0x6B06E443`) and the **original January 2017 Ultimate Edition build** (`0x586BB774`). **Remove `dinput8.dll` before playing online multiplayer.**

---

## Key Features

- **True Native Dual-Eye Stereo 3D (`StereoSBS`) & 6DOF Mono (`Mono6DOF`)**: Hooks Frostbite's `WorldRenderModule::buildWorldViews` to render full-resolution per-eye D3D11 textures with asymmetric OpenXR eye FOVs, exact IPD, and rock-solid frame-matched camera tracking.
- **In-VR Quick-Settings Menu (`F8` or `Menu + R3`)**: Change VR mode, aim mode, head/hand move direction, anti-aliasing, HBAO, eye resolution scale, turn mode & max turn speed, snap-turn, horizon lock, thumbrest D-pad, comfort vignette, per-weapon grip & muzzle offsets, Fire From Gun, arm sync, weapon smoothing, two-handed grip, left-handed mode, seated height offset, HUD toggle, HUD scale & **HUD opacity (`20%–100%`)**, reticle style, gestures, and haptics live inside your headset — settings **auto-save** to `swbfvr.ini` when you close the menu!
- **Decoupled 6DOF Hand-Aim, Fire From Gun & Per-Weapon Offsets (`F11` or `Menu + X`)**:
  - **Fire From Gun (`fire_from_gun = 1`)**: Shots in 6DOF Hand-Aim originate directly from the drawn blaster barrel instead of the camera eye, with live per-weapon **Muzzle Forward / Down-Up / Left-Right** tuning.
  - **Per-Weapon Grip & Muzzle Offsets (`[weapons]`)**: Automatically recognizes your active blaster and recalls its own grip & muzzle offsets (or switch any weapon back to shared defaults via **`Offsets For`**). Optional community-tuned presets for 9 blasters (`DH-17`, `DLT-19`, `E-11`, `EE-3`, `RT-97C`, `SE-14C`, `T-21B`, `Relby-V10`, `X-8 Night Sniper`) are included in `presets/weapon_offsets_example.ini`.
  - **Hand 6DOF (Cyan 3D reticle) & Arm Sync (`arm_sync = 1`)**: Aim independently with your VR motion controller while your 1P blaster and arms stay locked cleanly to your hand even during fast movement and turning, with adjustable grip offsets and speed-adaptive smoothing.
  - **Head-Oriented Locomotion (On by default, `Move Dir: Head / Hand`)**: Push forward to move where your head is looking even while aiming your blaster sideways.
  - **Head-Aim (Gold 3D reticle)**: Look-to-aim mode for relaxed seated or gamepad-style play.
  - **Two-Handed Grip ("Virtual Stock")**: Grip with your off-hand in front of the blaster (`10–65 cm`) in Hand-Aim mode to stabilize your barrel along both hands, with haptic confirmation and Star Card bumper protection.
  - **Horizon Lock & Max Turn Speed (`turn_speed_deg = 180`)**: Keeps view pitch locked to your head/hand while on foot and caps runaway Frostbite smooth-turn stick acceleration (flight pitch in starfighters stays untouched).
- **Projective Sky & Cloud Fix**: Corrects Frostbite's `PhysicalSky` frustum corner rays for asymmetric VR lenses — zero lens distortion or sky drift.
- **Crisp Frostbite VR Visuals**: Native **Frostbite SMAA 1x** (or independent **Per-Eye TAA**), **stereo-safe single-frame HBAO**, LOD boost (`1.35×`), sharper texture mip bias (`-0.32`), `16×` anisotropic filtering, and optional CAS sharpening.
- **Real In-Game 2D HUD in 3D VR (`F7` or `Menu + Y`)**: Renders minimap, health, blaster cooling bar, Star Cards, objectives, and pause menus on a comfortable floating 3D stereo plane (`2.2 m`) with live **HUD Scale** and **HUD Opacity** (`20%–100%`, keeping pause menus crisp) while masking the flat center crosshair during live aiming. *(Tip: Raising Battlefront's desktop window resolution to 1440p/4K sharpens the 2D HUD in VR at near-zero FPS cost in `StereoSBS`.)*
- **Full VR Comfort & Accessibility**: Instant **Snap-Turn** (`15°–90°`) or **Smooth-Turn**, optional dynamic **Comfort Vignette**, **Left-Handed Mode** (with optional stick swap), **Seated/Standing Height Offset** (`-0.60 m` to `+0.60 m`), **Melee Swing** gesture, and **Crosshair / Center Dot / Off** reticle styles.
- **Multi-Headset OpenXR Support & Haptics**: Tested on **Apple Vision Pro (KRVR XR Runtime 2.0 + PSVR2 Sense)** and built with native OpenXR profiles for **Meta Quest 3 / 3S (Virtual Desktop VDXR / Meta Link)**, **Valve Steam Frame**, **Valve Index**, **Pimax Crystal / Super**, **PSVR2 PC Adapter**, **Pico 4**, **HP Reverb G2**, **HTC Vive Cosmos**, and **WMR** — including full `XInputSetState` → OpenXR vibration haptics.

---

## Installation (No Installer Needed)

1. Download **`SWBF2015-VR-v1.3.1-win64.zip`** from the [Releases](../../releases) page.
2. Extract **`dinput8.dll`** and **`swbfvr.ini`** directly into your *Star Wars Battlefront (2015)* installation folder (right next to `starwarsbattlefront.exe`), e.g.:
   - Steam: `C:\Program Files (x86)\Steam\steamapps\common\STAR WARS Battlefront\`
   - EA App / Origin: `C:\Program Files\EA Games\STAR WARS Battlefront\`
3. *(Optional)* Copy one of the tailored presets from `presets/` as your `swbfvr.ini` (see Headset Setup below).
4. **Important in-game setting**: In Battlefront's **Settings → Gameplay**, set **Default View** to **1st Person** for the best infantry VR experience. *(Note: Hero Battles are 3rd-person by game design because SWBF2015 Heroes have no 1st-person viewmodel.)*
5. Make sure your OpenXR runtime is running, launch the game, start an offline **Skirmish** or **Mission**, and press **`F6`** (or **`Menu + B`**) to enter native **Stereo-3D VR**!

### Uninstall
Simply delete `dinput8.dll` (and optionally `swbfvr.ini` / `swbfvr.log`) from your game folder — zero registry changes or game file modifications are made.

---

## Headset Setup Guide

| Headset / Runtime | OpenXR Runtime Setup | Recommended Preset & `vr_scale` |
| --- | --- | --- |
| **Meta Quest 3 / 3S + Virtual Desktop** | Set Virtual Desktop Streamer OpenXR Runtime to **VDXR** | `presets/swbfvr_quest3_virtual_desktop.ini` (`vr_scale = 0.85–1.00`) |
| **Meta Quest 3 / 2 + Meta Link / Air Link** | Set **Meta Quest Link** as active OpenXR runtime | `presets/swbfvr_quest3_virtual_desktop.ini` (`vr_scale = 0.85–1.00`) |
| **Valve Index / PSVR2 PC Adapter / Pico 4 (SteamVR)** | Set **SteamVR** as active OpenXR runtime; keep SteamVR resolution at `100%` | `presets/swbfvr_steamvr.ini` (`vr_scale = 0.85–1.00`) |
| **Apple Vision Pro + KRVR 2.0 + PSVR2 Sense** | Active KRVR OpenXR runtime | `presets/swbfvr_apple_vision_pro_krvr.ini` (`vr_scale = 0.90` for 90 Hz / `0.85` for 100 Hz) |

> Tip: You can fine-tune **Eye Scale (`vr_scale`)**, **Anti-Aliasing**, **Stereo HBAO**, and all comfort options live inside VR with **`F8`** or **`Menu + R3`**, then select **`Save swbfvr.ini`**.

---

## Controls & Shortcuts

### Keyboard Hotkeys
| Key | Action |
| --- | --- |
| `F5` | Toggle 1st-Person / 3rd-Person view |
| `F6` | Cycle VR Mode (**Theater → Stereo-3D (`StereoSBS`) → 6DOF Mono → Theater**) |
| `F7` | Toggle 3D In-Game **VR HUD** on / off |
| `F8` | Open / close **In-VR Quick-Settings Menu** (arrows / Enter / Esc also work) |
| `F9` | Recenter VR view & aim |
| `F11` | Toggle Aim Mode (**Head-Aim Gold** ↔ **Hand-Aim 6DOF Cyan**) |

### VR Motion Controller Shortcuts (No Keyboard Required)
A quick tap on the left **Menu** button (or **Left Trackpad Press** on Valve Index, avoiding SteamVR's reserved System button) opens the game's normal **Pause Menu**. Holding **Menu** while tapping another button triggers VR shortcuts with haptic confirmation:

| Chord | Action |
| --- | --- |
| `Menu + R3` | Open / close **In-VR Quick-Settings Menu** |
| `L3 + R3` (hold 350 ms) | **Recenter** view & aim |
| `Menu + A` (Cross) | **Recenter** view & aim |
| `Menu + B` (Circle) | Cycle VR Mode (**Theater → Stereo-3D → 6DOF Mono**) |
| `Menu + X` (Square) | Toggle Aim Mode (**Head** ↔ **Hand 6DOF**) |
| `Menu + Y` (Triangle) | Toggle **VR HUD** |
| `Menu + L3` | Toggle **1st-Person / 3rd-Person** |
| `Left Thumbrest (or hold Menu) + Right Stick` | **D-Pad** Up / Down / Left / Right (flick Down toggles **1P / 3P**) |

### Inside the In-VR Quick-Settings Menu (`F8` / `Menu + R3`)
- **Thumbstick Up / Down**: Navigate items
- **Thumbstick Left / Right** or **`A`**: Adjust value / toggle / execute
- **`B`** (or `Menu + R3` / `F8`): Close menu cleanly without triggering crouch/roll in-game (automatically saves any changed settings to `swbfvr.ini` in the background)
- **`Save swbfvr.ini`** (bottom of menu): Also lets you persist settings immediately on demand

---

## Troubleshooting

- **Game launches on monitor only / no headset image**: Check `swbfvr.log` in your game directory and verify your active OpenXR runtime (VDXR, Meta Link, SteamVR, or KRVR) is running before launching `starwarsbattlefront.exe`.
- **Stutters on high refresh rates (e.g. 100 Hz / 120 Hz)**: Open the In-VR menu (`F8` / `Menu + R3`) and lower **Eye Scale** by `0.05` (e.g., `0.90 → 0.85`) or toggle **Stereo HBAO** off until FPS locks cleanly to your headset refresh rate.
- **3rd-person view on spawn**: Set **Default View = 1st Person** inside Battlefront's Gameplay settings (or tap `F5` / `Menu + L3` / Thumbrest + Right Stick Down). Note that Hero Battles are 3rd-person by game design.
- **Respawning after death**: Press **`A`** (right controller) to spawn back in during offline Skirmish / Missions.
- **Valve Index opens SteamVR menu on Menu + R3**: As of `v1.1.0`, the Valve Index profile maps **Menu** to **Left Trackpad Press** instead of the reserved System button. You can also always press **`F8`** on your keyboard.
- **DLC Expansion Packs (Outer Rim, Bespin, Death Star, Scarif)**: By EA/DICE game design, SWBF2015's DLC expansion playlists are tied to online multiplayer and are not available in offline Skirmish.
- **Build mismatch in `swbfvr.log`**: SWBF2015-VR supports both the **December 2026 Steam / EA App build** (`0x6B06E443`) and the **January 2017 Ultimate Edition build** (`0x586BB774`). If an unknown build is detected, VR modes stay safely disabled in Theater mode. If the game crashes, check `swbfvr_crash.log` in the game directory.

---

## Building from Source

Requires CMake 3.25+, Ninja, and either **LLVM-MinGW x64** (`mingw-x64-release` preset) or **Visual Studio 2022 x64** (`vs2022-x64` preset). OpenXR SDK and MinHook are fetched automatically via CMake `FetchContent`.

```powershell
# Optional: load portable toolchain PATH if using ..\tools\
. .\tools\env.ps1

cmake --preset mingw-x64-release
cmake --build build
ctest --test-dir build --output-on-failure

# Optional: verify live OpenXR runtime + D3D11 pipeline without launching the game
.\build\swbfvr_smoke_openxr.exe

# Package a release ZIP under dist\
.\tools\package_release.ps1
```

---

## Credits, License & Disclaimer

Created by **TalzorMod** and released under the [MIT License](LICENSE).  
Special thanks to **LordBeardsteak** for contributing the December 2026 Steam/EA build port, Fire From Gun & per-weapon offsets system, arm-sync & weapon judder fixes, smooth turn-speed cap, horizon lock, live grip offsets, thumbrest D-pad, and crash recorder, and to the Flat2VR Modding community for testing and feedback.  
*Star Wars Battlefront* and *Frostbite* are trademarks of Electronic Arts Inc. and Lucasfilm Ltd. This is an unofficial, non-commercial, fan-made open-source project not affiliated with EA, DICE, or Disney/Lucasfilm.
