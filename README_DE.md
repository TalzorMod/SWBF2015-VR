# SWBF2015-VR (`v1.3.1`) — von **TalzorMod**

**Nativer DirectX-11-OpenXR-VR-Mod für *Star Wars Battlefront (2015) Ultimate Edition***

> [English README](README.md) · Projekt von **[TalzorMod](https://github.com/TalzorMod)**

SWBF2015-VR ist ein eigenständiger `dinput8.dll`-Proxy-Mod für **echtes natives Stereo-3D-VR**, **6DOF-Hand-Aiming mit echten Lauf-Schüssen (`Fire From Gun`) und waffenspezifischen Grip-/Muzzle-Offsets**, **Arm-Sync-Stabilisierung**, **Zweihand-Waffenstabilisierung**, **Horizon-Lock**, **schwebendes 3D-In-Game-HUD**, **Controller-Haptik** und ein **In-VR-Schnellmenü** über **OpenXR** — komplett ohne VorpX, ohne externes Programm und ohne zusätzliche Laufzeitbibliotheken.

> **WICHTIG — NUR OFFLINE (GEFECHT / SKIRMISH & MISSIONEN)**
> Dieser Mod ist ausschließlich für **Offline-Gefechte (Skirmish) und Missionen** gedacht. Ein integrierter Offline-Safety-Guard unterstützt sowohl das **Dezember-2026-Update (Steam & EA App, PE-Timestamp `0x6B06E443`)** als auch die **ursprüngliche Januar-2017-Ultimate-Edition (`0x586BB774`)** und blockiert Online-Multiplayer-Flags. **Entferne `dinput8.dll`, bevor du online spielst.**

---

## Features

- **Echtes natives Stereo-3D (`StereoSBS`) & 6DOF-Mono (`Mono6DOF`)** über `F6` / `Menu + B` mit nativen Frostbite-Pro-Auge-Rendertargets (bis `4096×3288`/Auge), asymmetrischem FOV und 100 % frame-synchronem Kamera-Tracking.
- **In-VR-Schnellmenü (`F8` / `Menu + R3`)**: Direkt im D3D11-Stereo-Blitter gerendertes 3D-Holo-Menü (0 ms Overhead im geschlossenen Zustand). Alle wichtigen VR-, Komfort-, Bewegungsrichtungs-, HUD-Größen-, **HUD-Transparenz- (`20%–100%`)**, Waffen-Grip-/Muzzle-, Arm-Sync- und Grafik-Optionen lassen sich direkt im Headset umstellen und werden beim Schließen des Menüs **automatisch** (oder sofort über `Save swbfvr.ini`) gespeichert.
- **Kopf- & 6DOF-Hand-Aiming, Fire From Gun & Pro-Waffe-Offsets (`F11` / `Menu + X`)**:
  - **Fire From Gun (`fire_from_gun = 1`)**: Blaster-Schüsse im 6DOF-Hand-Aim starten direkt aus dem gerenderten Waffenlauf statt aus der Kamera-Mitte — inkl. Live-Feintuning (`Muzzle Forward / Down-Up / Left-Right`).
  - **Automatische Waffenerkennung & Pro-Waffe-Offsets (`[weapons]`)**: Erkennt den aktuellen Blaster automatisch und lädt/speichert für jede Waffe eigene Grip- und Muzzle-Offsets (oder schaltet per **`Offsets For`** auf geteilte Standard-Offsets um). Fertige Community-Presets für 9 Blaster liegen optional in `presets/weapon_offsets_example.ini`.
  - **Hand 6DOF (Cyan-Fadenkreuz) & Arm Sync (`arm_sync = 1`)**: Freies Zielen mit dem VR-Controller inkl. Display-Time-synchronem 6DOF-1P-Waffen-Tracking und Arm-Sync-Abgleich ohne Wegdriften bei schneller Bewegung, plus live einstellbare Griff-Offsets (`±30 cm` / `±45°`) und adaptives Weapon-Smoothing.
  - **Kopf-orientierte Bewegung (`Move Dir: Head / Hand`, Standard `Head`)**: Beim Laufen im Hand-Aim-Modus bewegt sich die Spielfigur dorthin, wohin du schaust — auch wenn der Blaster zur Seite zeigt.
  - **Head-Aim (Gold-Fadenkreuz)**: Zielen über Kopfbewegung.
  - **Zweihand-Griff („Virtual Stock“)**: Im Hand-Aim-Modus stabilisiert das Greifen mit der Stützhand (`Grip` im Bereich `10–65 cm` vor dem Blaster) die Ausrichtung entlang beider Hände — inkl. Haptik-Bestätigung und Sternkarten-Schutz.
  - **Horizon Lock & Max Turn Speed (`turn_speed_deg = 180`)**: Verhindert vertikales Kippen zu Fuß und begrenzt ausufernde Smooth-Turn-Beschleunigung am Stick (Raumjäger-Steuerung bleibt unberührt).
- **Projektiver Himmels- & Wolken-Fix**: Korrigiert Frostbites `PhysicalSky`-Strahlen für asymmetrische VR-Linsen ohne Lupenverzerrung oder Wolken-Drift.
- **Frostbite-Bildqualitäts-Engine**: Natives **Frostbite SMAA 1x** (oder unabhängiges **Pro-Auge-TAA**), **stereo-sicheres Single-Frame-HBAO**, höheres Geometrie-LOD (`1.35`), schärferes Textur-Mip-Bias (`-0.32`), `16×` anisotrope Filterung und optionales CAS-Sharpening.
- **Echtes In-Game-2D-HUD in 3D-VR (`F7` / `Menu + Y`)**: Projiziert Minimap, Lebensanzeige, Blaster-Hitze, Sternkarten, Missionsziele und Menüs als schwebende 3D-Ebene (`2,2 m` Tiefe) mit live einstellbarer **HUD Scale** und **HUD Opacity** (`20%–100%`, Pause-Menüs bleiben klar lesbar) sowie automatischer Ausblendung des 2D-Mittel-Fadenkreuzes beim Zielen. *(Tipp: Eine höhere Desktop-Auflösung im Spiel wie 1440p/4K macht das 2D-HUD in VR deutlich schärfer — nahezu ohne FPS-Verlust in `StereoSBS`.)*
- **VR-Komfort & Barrierefreiheit**: Exaktes **Snap-Turn** (`15°–90°`) oder **Smooth-Turn**, optionale dynamische **Komfort-Vignette**, **Linkshänder-Modus** (optional inkl. Stick-Tausch), **Sitz-/Steh-Höhenoffset** (`-0,60 m` bis `+0,60 m`), **Nahkampf-Schwung**-Geste und **Crosshair / Center Dot / Aus**-Fadenkreuz.
- **Breite Multi-Headset-Kompatibilität & Haptik**: Entwickelt & verifiziert auf **Apple Vision Pro M5 (KRVR XR Runtime 2.0 + PSVR2 Sense)** sowie mit nativen OpenXR-Profilen für **Meta Quest 3 / 3S (Virtual Desktop VDXR / Meta Link)**, **Valve Steam Frame**, **Valve Index**, **Pimax Crystal / Super**, **PSVR2 PC-Adapter**, **Pico 4**, **HP Reverb G2**, **HTC Vive Cosmos** und **WMR** — inkl. vollständiger `XInputSetState` → OpenXR-Haptik.

---

## Installation (ohne Installer)

1. **`SWBF2015-VR-v1.3.1-win64.zip`** von der [Releases](../../releases)-Seite herunterladen.
2. **`dinput8.dll`** und **`swbfvr.ini`** direkt in das Spielverzeichnis neben `starwarsbattlefront.exe` kopieren, z. B.:
   - Steam: `C:\Program Files (x86)\Steam\steamapps\common\STAR WARS Battlefront\`
   - EA App / Origin: `C:\Program Files\EA Games\STAR WARS Battlefront\`
3. *(Optional)* Passendes Headset-Preset aus `presets/` als `swbfvr.ini` übernehmen (siehe Tabelle unten).
4. **Wichtige Spieleinstellung**: Im Spiel unter **Einstellungen → Gameplay** die **Standard-Ansicht** auf **Egoperspektive (1. Person)** stellen. *(Hinweis: Heldengefechte sind in SWBF2015 spielbedingt in der 3. Person, da Helden kein 1P-Waffenmodell besitzen.)*
5. OpenXR-Runtime starten, Spiel starten, Offline-**Gefecht** oder **Mission** laden und **`F6`** (oder **`Menu + B`**) drücken, um in echtes **Stereo-3D-VR** zu wechseln!

### Deinstallation
Einfach `dinput8.dll` (und optional `swbfvr.ini` / `swbfvr.log`) aus dem Spielordner löschen — es werden keine Spieldateien verändert und keine Registry-Einträge angelegt.

---

## Empfohlene Headset-Profile

| Headset / Runtime | OpenXR-Einstellung | Empfohlenes Preset & `vr_scale` |
| --- | --- | --- |
| **Apple Vision Pro M5 + KRVR 2.0** | Aktive KRVR-OpenXR-Runtime | `presets/swbfvr_apple_vision_pro_krvr.ini` (`vr_scale = 0.90` bei 90 Hz / `0.85` bei 100 Hz) |
| **Meta Quest 3 / 3S + Virtual Desktop** | In Virtual Desktop als OpenXR-Runtime **VDXR** wählen | `presets/swbfvr_quest3_virtual_desktop.ini` (`vr_scale = 0.85–1.00`) |
| **Meta Quest 3 / 2 + Meta Link / Air Link** | **Meta Quest Link** als aktive OpenXR-Runtime setzen | `presets/swbfvr_quest3_virtual_desktop.ini` (`vr_scale = 0.85–1.00`) |
| **SteamVR (Index / PSVR2 PC-Adapter / Pico 4)** | **SteamVR** als aktive OpenXR-Runtime; SteamVR-Auflösung bei `100 %` belassen | `presets/swbfvr_steamvr.ini` (`vr_scale = 0.85–1.00`) |

---

## Steuerung & Tastenkürzel

### Tastatur-Hotkeys
| Taste | Funktion |
| --- | --- |
| `F5` | 1P / 3P-Perspektive umschalten |
| `F6` | VR-Modus wechseln (**Theater → Stereo-3D (`StereoSBS`) → 6DOF-Mono → Theater**) |
| `F7` | **VR-HUD** ein-/ausblenden |
| `F8` | **In-VR-Schnellmenü** öffnen / schließen (Pfeiltasten / Enter / Esc ebenfalls unterstützt) |
| `F9` | VR-Ansicht & Aiming neu zentrieren (Recenter) |
| `F11` | Zielmodus umschalten (**Head-Aim Gold** ↔ **Hand-Aim 6DOF Cyan**) |

### VR-Controller-Shortcuts (ohne Tastatur)
Ein kurzer Druck auf die linke **Menu**-Taste (auf Valve Index: **Linkes Trackpad drücken**, um das SteamVR-Menü nicht auszulösen) öffnet wie gewohnt das **Pause-Menü**. Hält man **Menu** gedrückt und tippt eine Taste an, wird die VR-Aktion ausgelöst:

| Kombination | Aktion |
| --- | --- |
| `Menu + R3` | **In-VR-Schnellmenü** öffnen / schließen |
| `L3 + R3` (350 ms halten) | **Recenter** (wie `F9`) |
| `Menu + A` (Kreuz) | **Recenter** (wie `F9`) |
| `Menu + B` (Kreis) | VR-Modus wechseln (**Theater → Stereo-3D → 6DOF-Mono**) |
| `Menu + X` (Quadrat) | Zielmodus wechseln (**Head** ↔ **Hand 6DOF**) |
| `Menu + Y` (Dreieck) | **VR-HUD** ein-/ausblenden |
| `Menu + L3` | **1P / 3P** umschalten |
| `Linker Thumbrest (oder Menu halten) + Rechter Stick` | **Steuerkreuz (D-Pad)** Hoch/Runter/Links/Rechts (Runter schaltet **1P / 3P** um) |

### Bedienung im In-VR-Schnellmenü (`F8` / `Menu + R3`)
- **Stick Hoch / Runter**: Punkt auswählen
- **Stick Links / Rechts** oder **`A`**: Wert ändern / umschalten / ausführen
- **`B`** (oder `Menu + R3` / `F8`): Menü schließen (ohne Ducken/Ausweichen im Spiel auszulösen; geänderte Einstellungen werden automatisch im Hintergrund in `swbfvr.ini` gespeichert)
- **`Save swbfvr.ini`** (ganz unten): Speichert alle Werte zusätzlich sofort auf Knopfdruck

---

## Selbst kompilieren (Build from Source)

```powershell
. .\tools\env.ps1
cmake --preset mingw-x64-release
cmake --build build
ctest --test-dir build --output-on-failure
.\build\swbfvr_smoke_openxr.exe
.\tools\package_release.ps1
```

## Danksagung, Lizenz & Hinweis

Entwickelt von **TalzorMod**, veröffentlicht unter der [MIT-Lizenz](LICENSE).  
Besonderer Dank an **LordBeardsteak** für den Port auf das Dezember-2026-Steam/EA-Update, Fire From Gun & waffenspezifische Offsets, Arm-Sync & Waffen-Judder-Fixes, Smooth-Turn-Limit, Horizon-Lock, Live-Grip-Offsets, Thumbrest-D-Pad und Crash-Recorder sowie an die Flat2VR-Modding-Community für Tests und Feedback.  
*Star Wars Battlefront* und *Frostbite* sind Marken von Electronic Arts Inc. und Lucasfilm Ltd. Dies ist ein inoffizielles, nicht-kommerzielles Open-Source-Community-Projekt.
