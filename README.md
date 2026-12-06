# DQM4 Flat World & Monster Overlay

A lightweight, standalone native C++ (`winhttp.dll`) mod for **DRAGON QUEST MONSTERS: The Withered World** (PC / Steam, Unreal Engine 5.6).

It combines two independently toggleable features inside a single drop-in DLL with a dark floating **two-tab in-game settings window (`F9`)**:
1. **Flat World & Graphics Tweaks** — adjustable world curvature, curve edge fix, horizon fog opacity/distance, rim lighting, depth of field, FOV offset, full terrain detail (LOD 0), and live draw/shadow/monster spawn distance scaling.
2. **Field Monster Info Overlay** — GPU-accelerated overhead cards above field monsters showing level, localized name, size, family icon & name, official rank (`G`–`X`), currently owned count (Main Party + Reserve + Monster Paddock), Monsterpedia status (`New` / `Seen` / `Recruited`), and spoiler-free Common & Rare drops (shown only once recruited).

**Zero dependencies**: no UE4SS, no Mod Hub, no Lua runtime, and no game archives or save files modified. Coexists cleanly with `dsound.dll` mods such as *DQM4UltrawideFix*.

---

## Features

### Tab 1 — Flat World & Graphics
- **World Curvature (`0%`–`150%`, default `5%`)** & **Flat Distance Before Curve (`0.50x`–`3.00x`, default `2.50x`)**: flattens or tones down the rolling globe curvature, with `GetScalarParameterValue` / `GetVectorParameterValue` hooks so battles and cutscenes never corrupt curvature.
- **Curve Edge Fix (default: On)**: prevents distant cliffs, foliage, and props from disappearing near screen edges when flattening or reducing curvature (`0%`–`99%`) on curved overworld maps, using a low-cost asymmetric frustum hook + occlusion bounds margin so native UE5 frustum, foliage, and occlusion culling stay active for full FPS; turns itself off automatically indoors, at `100%`, and during *Monster Marathon*.
- **Terrain Full Detail (`LOD 0`, default: On)**: forces full terrain detail via `ULandscapeComponent::SetForcedLOD(0)` to eliminate distant terrain poking through cliffs (restores vanilla LOD when unchecked).
- **Smooth Horizon Fog Opacity (`0%`–`200%`, default `15%`)** & **Fog Distance (`0.50x`–`6.00x`)**: event-driven native PostProcess hooks (`FogOpacity` / `GradientDistance` on `MID_PPMI_Depth_Fog_*`) with zero per-frame polling and zero flash on weather/zone transitions (`0%` disables depth & volumetric fog completely).
- **Terrain Rim Lighting (`0%`–`100%`, default `0%`)**: reduces or removes pale horizon rim glow on distant terrain.
- **Depth of Field (`0%`–`100%`, default `Off`)**: smoothly scales or disables indoor/dungeon Gaussian DoF.
- **Field of View Offset (`-10°` to `+30°`, default `0°`)**: hooks `UCameraComponent::GetCameraView` directly (preserves zoom levels and stays neutral at `0°`).
- **Unified Draw, Shadow & Monster Spawn Distance (`1.00x`–`10.00x`, default `4.00x`, or Infinite)**:
  - Scales static mesh, spline mesh, ISM/HISM/foliage, and height culling distances directly.
  - Extends distant shadow cascades and monster shadows.
  - Scales monster spawn distance **live without restarting the game** (without touching `DT_FieldMap` or breaking teleport/healing roots).
- **Monster Marathon DLC Safe**: automatically restores vanilla curvature & culling while a *Monster Marathon* race is active, then re-applies your settings afterward.

Mod settings :  
<img width="1211" height="1029" alt="flatworld-options" src="https://github.com/user-attachments/assets/8bd92365-a0b3-48c3-a16a-98f609764793" />  
Vanilla :  
<img width="3440" height="1440" alt="flatworld-vanilla" src="https://github.com/user-attachments/assets/02bebe7a-3b04-439e-828a-b52ac8377d36" />  
Default mod settings :  
<img width="3440" height="1440" alt="flatworld-modded" src="https://github.com/user-attachments/assets/c703cfdc-231b-4c83-bc5b-171113c5692e" />  

### Tab 2 — Field Monster Info Overlay
- **Controls**: press **`LB` (Run 2)** on controller or **`Left Alt`** on keyboard while exploring a map.
- **3 Trigger Modes**: `Hold LB / Alt` (default), `Toggle LB / Alt`, or `Always Visible`.
- **Overhead Info Cards**:
  - **Level & Monster Name**
  - **Size Badge** (`S`/`L`, `P`/`G` in FR/IT/ES, `K`/`G` in DE — matching the game's localized icon)
  - **Family Icon + Family Name** & **Official Rank (`G`–`X`)**
  - **Owned Copy Counter**: language-independent box icon + `×N` badge showing how many copies you currently own across Main Party, Reserve, and Monster Paddock
  - **Monsterpedia Status**: `★ New` (orange), `● Seen` (blue), or `✓ Recruited` (green)
  - **Common & Rare Drops (Spoiler-Free)**: displayed only for monsters already recruited in your Monsterpedia (toggleable).
- **Full 9-Language Native Localization**: automatically reads monster names, families, drops, and official UI labels (`Lv.`, `Rank`, `Common`, `Rare`) directly from the game's active language in memory (`JA`, `EN`, `FR`, `IT`, `DE`, `ES`, `ZH-TW`, `ZH-CN`, `KO`).
- **Customization**: **Compact Mode** (single-line pill), **Max Distance (`10m`–`100m`, default `40m`)**, and **UI Scale (`75%`–`150%`, default `100%`)**.
- **Menu-Aware Auto-Hide**: automatically hides and ignores `LB` presses inside menus, map, battles, cutscenes, and the title screen (switching menu tabs with `LB` never toggles the overlay).
- **100% GPU-Accelerated**: rendered via **DirectComposition + D3D11 + Direct2D 1.1** (zero GDI / CPU bitmap copies, zero idle overhead when hidden) with frame-synced adaptive smoothing and native `16:9` / `21:9` / `32:9` Ultrawide alignment.

Mod settings :  
<img width="1197" height="943" alt="overlay-options" src="https://github.com/user-attachments/assets/98943680-2b43-4d18-b4e0-cb4a1247a45a" />  
Full overlay :  
<img width="801" height="595" alt="overlay-full png" src="https://github.com/user-attachments/assets/682e801e-7481-4407-bbfd-dfd32e363a9f" />  
Small overlay  
<img width="857" height="402" alt="overlay-small png" src="https://github.com/user-attachments/assets/206bf466-87da-43cc-bd2e-d15ba34867ad" />  


---

## Installation (Players)

1. Download `winhttp.dll` from the **Releases** page.
2. Open your game's Win64 binary folder:
   ```text
   <Steam>\steamapps\common\DRAGON QUEST MONSTERS ４\DragonQuestMonsters4\Binaries\Win64\
   ```
3. Copy `winhttp.dll` into that folder.
   - `DQM4FlatWorld.ini` is optional: the mod runs out of the box with its built-in defaults and creates `DQM4FlatWorld.ini` automatically when you click **Save** in the `F9` menu.
4. Launch the game in **Borderless Windowed** or **Windowed** mode *(required for the transparent Monster Overlay; Flat World graphics tweaks work in any display mode)*.
5. Press **`F9`** at any time in-game to open/close the live configuration window (includes **Saved Settings**, **Mod Default**, and **Vanilla** one-click presets).

### Uninstall
Delete `winhttp.dll` (and optionally `DQM4FlatWorld.ini` / `DQM4FlatWorld.log`) from the `Win64` folder.

---

## Building from Source

Requires any x64 MSVC toolchain (`cl.exe`, `ml64.exe`, `link.exe`) + Windows 10/11 SDK (e.g. from an **x64 Native Tools Command Prompt**):

```cmd
mkdir build
ml64 /nologo /c /Fo"build\winhttp_proxy.obj" winhttp_proxy.asm
cl /nologo /c /O2 /MT /EHsc /W3 /std:c++17 /Fo"build\main.obj" main.cpp
cl /nologo /c /O2 /MT /EHsc /W3 /std:c++17 /Fo"build\gui.obj" gui.cpp
cl /nologo /c /O2 /MT /EHsc /W3 /std:c++17 /Fo"build\overlay.obj" overlay.cpp
link /nologo /DLL /DEF:winhttp.def /OUT:"build\winhttp.dll" build\main.obj build\gui.obj build\overlay.obj build\winhttp_proxy.obj kernel32.lib user32.lib gdi32.lib comctl32.lib ole32.lib
```

---

## Project Structure

| File | Description |
|---|---|
| `main.cpp` | WinHTTP proxy loader, UE5 pattern scanner, inline detour engine, MPC/PostProcess/Camera/Spawner hooks, CVar & LOD/culling management, game-thread monster & localization reader, INI persistence |
| `gui.h` / `gui.cpp` | Two-tab dark-themed Win32 live configuration window (`F9`) |
| `overlay.h` / `overlay.cpp` | GPU-accelerated DirectComposition + D3D11 + Direct2D 1.1 overhead Monster Info Overlay renderer & XInput/keyboard trigger |
| `winhttp_proxy.asm` | x64 MASM jump thunks forwarding all 92 `winhttp.dll` exports to `System32\winhttp.dll` |
| `winhttp.def` | DLL export definition table matching Windows `winhttp.dll` |
| `DQM4FlatWorld.ini` | Reference configuration file with default values and comments |

---

## Credits & Notes
- Built and tested on the Steam PC release of *DRAGON QUEST MONSTERS: The Withered World* (UE 5.6).
- Curve Edge Fix CVar set, `foliage.LODDistanceScale` camera-dithering note, `FogOpacity`/`GradientDistance` MID parameter names, and Monster Marathon actor/screen detection were informed by findings from [DQM4-GraphicsSettingsSuite](https://github.com/OneCritNick/DQM4-GraphicsSettingsSuite).
- Client-side visual/informational mod only; does not modify game archives or save files. Play offline while using mods.
