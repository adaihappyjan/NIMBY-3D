<div align="center">

<a href="https://github.com/adaihappyjan/NIMBY-3D/releases/latest"><img src="docs/images/banner.webp" alt="Nimby3D: your NIMBY Rails network in 3D, right inside the game" width="100%"></a>

<br>

**English** &nbsp;·&nbsp; [简体中文](README.zh-CN.md)

<br>

<a href="https://github.com/adaihappyjan/NIMBY-3D/releases/latest/download/Nimby3D-0.2.0-win64.zip"><img src="https://img.shields.io/badge/Download-Nimby3D%200.2.0%20for%20Windows-2EE6C8?style=for-the-badge&labelColor=0B1220" alt="Download Nimby3D 0.2.0 for Windows" height="40"></a>

<a href="https://store.steampowered.com/app/1134710/NIMBY_Rails/"><img src="https://img.shields.io/badge/NIMBY%20Rails-Steam-1b2838?style=flat-square&logo=steam&logoColor=white" alt="NIMBY Rails on Steam"></a>
<img src="https://img.shields.io/badge/Windows-10%20%7C%2011%20(64--bit)-3A9BFF?style=flat-square" alt="Windows 10 or 11, 64-bit">
<img src="https://img.shields.io/badge/DirectX-11-8B7CFF?style=flat-square" alt="DirectX 11">
<a href="LICENSE"><img src="https://img.shields.io/badge/licence-MIT-2EE6C8?style=flat-square" alt="MIT licence"></a>
<a href="https://github.com/adaihappyjan/NIMBY-3D/releases"><img src="https://img.shields.io/github/downloads/adaihappyjan/NIMBY-3D/total?style=flat-square&color=3A9BFF&label=downloads" alt="Downloads"></a>
<a href="https://github.com/adaihappyjan/NIMBY-3D/stargazers"><img src="https://img.shields.io/github/stars/adaihappyjan/NIMBY-3D?style=flat-square&color=8B7CFF" alt="Stars"></a>

<h3>Tilt the map, and your railway stands up.</h3>

Nimby3D turns the NIMBY Rails map into a 3D world <b>in the game's own window</b>:<br>
terrain, track on the ground, on viaducts and in tunnels, stations and trains, built from your save and the game's own map.<br>
Keep playing as usual; drag with the middle mouse button whenever you want to look around.

[Features](#features) · [Quick start](#quick-start) · [Keys](#keys-in-the-game) · [Train models](#3d-models-for-your-train-mods) · [Source and technology stack](#source-and-technology-stack) · [FAQ](#faq)

</div>

<br>

<img src="docs/images/station.webp" alt="A Montreal station in 3D: platforms with canopies, benches, a name sign and a footbridge" width="100%">

<table>
<tr>
<td width="50%" valign="top">
<img src="docs/images/trains.webp" alt="GO Transit bilevel coaches between downtown towers" width="100%">
<b>Trains wear their mods' 3D models</b><br>
<sub>Car by car, with livery, doors and windows, following the game's own trains.</sub>
</td>
<td width="50%" valign="top">
<img src="docs/images/inside.webp" alt="Inside a metro car standing at a platform" width="100%">
<b>Step inside</b><br>
<sub>Walk the platforms in first or third person, then board the car beside you and ride along.</sub>
</td>
</tr>
</table>

<img src="docs/images/elevated.webp" alt="An elevated metro station beside a road with traffic" width="100%">
<p align="center"><sub>An elevated line, its stations and the street below, with the traffic of the game's own map.</sub></p>

> [!NOTE]
**[What changed in 0.2.0](CHANGELOG.md)** · Station icons for NIMBY Rails 1.20, Nimby3D-chan v2 and textured train models.

> The download includes one player figure, Nimby3D-chan v2, plus road vehicles and boats. Train models come from train mods. Shader packs and station icon packs are separate.

## Features

<table>
<tr>
<td width="33%" valign="top">

### 🏔️ The real ground
Terrain from the game's own elevation data, fields, forests and water by land cover, with lakes and rivers that shine and ripple.

</td>
<td width="33%" valign="top">

### 🛤️ Your railway, built
Ballast, sleepers and rails; viaducts on piers, tunnels and covered ramps; platforms, canopies, signals and footbridges at every station. The name boards carry the icons of the station or of the lines that call there.

</td>
<td width="33%" valign="top">

### 🚆 Living trains
The game's trains, drawn with their mods' 3D models, with lit windows at night. Trains without a model become a car of the right length.

</td>
</tr>
<tr>
<td valign="top">

### 🏙️ A whole city
Buildings, roads, bridges, street lamps, traffic and boats, all from the map that ships with the game. Nothing to download.

</td>
<td valign="top">

### 🌤️ Sky and time
Day and night follow the game's clock, with a real sun position, volumetric clouds, weather and shadows.

</td>
<td valign="top">

### 🚶 Walk and ride
Switch to third person to see Nimby3D-chan v2 or a VRM you choose. Board a train with <kbd>R</kbd> and watch the line go by.

</td>
</tr>
<tr>
<td valign="top">

### 🎛️ One-click manager
Install & Play, refresh save data, auto-sync, disable, uninstall. It shows exactly which files it put in the game folder, and its **Check-up** says in plain words what the add-on loaded in your last game and what it refused.

</td>
<td valign="top">

### 🎨 Your look
Every setting in an in-game panel (<kbd>F10</kbd>) with presets from Ultra to Minimal, plus Minecraft Iris / OptiFine shader packs as an option.

</td>
<td valign="top">

### 🧰 Train editor
Make 3D models for your own train mods, step by step, or import a model made in Blender.

</td>
</tr>
</table>

## Quick start

**1.** [Download **Nimby3D-0.2.0-win64.zip**](https://github.com/adaihappyjan/NIMBY-3D/releases/latest/download/Nimby3D-0.2.0-win64.zip).

**2.** Right-click the ZIP → **Extract All…**

**3.** Open the folder and double-click **Nimby3D.exe**.
<sub>If Windows says "Windows protected your PC", click **More info → Run anyway**. The program is not code-signed.</sub>

**4.** Click **Install & Play**. NIMBY Rails starts with Nimby3D installed.

**5.** In the game, hold the **middle mouse button** and drag down to tilt the map into 3D.

<sub>After you change your network, click **Refresh save data**, or turn on **Auto-sync saves**. Nothing else to install: Nimby3D brings its own Python.</sub>

<img src="docs/images/manager.webp" alt="The Nimby3D program: Play, refresh, auto-sync and uninstall, with the game, add-on and save data cards" width="100%">

**You need:** Windows 10 or 11 (64-bit), [NIMBY Rails](https://store.steampowered.com/app/1134710/NIMBY_Rails/) from Steam and a DirectX 11 graphics card. Shader packs need an NVIDIA card for now.

## Keys in the game

| Key | What it does | | Key | What it does |
|---|---|---|---|---|
| <kbd>F8</kbd> | 3D view on / off | | <kbd>F10</kbd> | Nimby3D settings panel |
| Middle-drag | Turn and tilt (drag back up for 2D) | | <kbd>Ctrl</kbd>+<kbd>F10</kbd> | First person: <kbd>W</kbd><kbd>A</kbd><kbd>S</kbd><kbd>D</kbd> walk, <kbd>Shift</kbd> run, <kbd>Space</kbd> jump |
| Right-drag, <kbd>W</kbd><kbd>A</kbd><kbd>S</kbd><kbd>D</kbd> | Pan | | <kbd>C</kbd> or <kbd>Shift</kbd>+<kbd>F10</kbd> | Third person |
| Wheel | Zoom about the cursor | | <kbd>R</kbd> | Get on / off the car beside you |
| <kbd>Ctrl</kbd>+<kbd>F8</kbd> | Terrain height 1×, 2×, 3×, 5× | | <kbd>Shift</kbd>+<kbd>F8</kbd> | Show what is underground |

The **Guide** page in Nimby3D explains everything else, including weather, sound and station markers.

## 3D models for your train mods

<img src="docs/images/train-editor.webp" alt="The train editor in Nimby3D" width="100%">

Nimby3D draws a train with the 3D models its mod carries in a `nimby3d` folder; trains without one become a car of the right length. The **Train editor** makes these models for Workshop mods and for your own mods in `%USERPROFILE%\Saved Games\Weird and Wry\NIMBY Rails\mods`:

- **Guide me step by step:** nine steps worked through with the GO Transit example, from picking the mod's unit to testing it in the game.
- **Colours from the mod itself:** the unit's own top-view pictures sit beside the 3D preview; click to pick a colour, and line up doors and windows with them.
- **Templates:** EMU car, coach, cab car, hood locomotive and box-cab electric, stretched to the unit's length and width, with three levels of detail.
- **Import GLB:** bring in a model made in Blender. The guide's *Model it in Blender* section gives the axes, the export settings and a naming checklist.
- **Textures:** pictures on a material's Base Color (PNG or JPEG packed into the `.glb`) come along and are drawn in the game: up to 16 a model, written at 1024 pixels a side unless you choose otherwise (2048 at most). Normal, roughness and emission maps are not used.
- **Lighter levels made for you:** give one detailed model and the editor makes the two lighter levels of detail itself, down to about half and a sixth of the triangles, keeping the outline, the doors, the bogies and the lamps.
- **No restart:** export while the game runs. The add-on notices the changed files and shows the new model a few seconds later.

## More

<table>
<tr><td width="24%" valign="top">🧍 <b>Your figure</b></td><td valign="top">Nimby3D-chan v2 is the default. Choose your own VRM under <i>Player figure</i> or remove the figure. Updates keep your choice. Your VRM stays on your machine.</td></tr>
<tr><td width="24%" valign="top">✨ <b>Shader packs</b></td><td valign="top">Experimental, NVIDIA only, off by default. The <i>Shader packs</i> page manages the Iris / OptiFine packs in <code>%APPDATA%\.minecraft\shaderpacks</code>: add one, choose it, set its options, or move it to the Recycle Bin.</td></tr>
<tr><td width="24%" valign="top">⚙️ <b>Add-on settings</b></td><td valign="top">Every setting of the in-game panel, kept in <code>nimby3d.ini</code> in the game folder, with presets from Ultra to Minimal for slower PCs.</td></tr>
<tr><td width="24%" valign="top">🎨 <b>Appearance</b></td><td valign="top">The palette button at the top right picks a look for Nimby3D (Classic, Lazy Afternoon, Sleepy, Night Shift). Each can take a picture of your own.</td></tr>
<tr><td width="24%" valign="top">🩺 <b>Check-up</b></td><td valign="top">On the Home page: which mods, train lists and 3D models the add-on read in your last game, how many cars got their own model, and every file it refused, with the reason. <i>Copy report</i> gives a text for a bug report, without folder paths or your user name.</td></tr>
<tr><td width="24%" valign="top">🔔 <b>New versions</b></td><td valign="top">A notice on the Home page when a newer release is on GitHub. Nimby3D asks at most once in 12 hours and sends nothing about you or your PC; <i>Check for new versions</i> on the <i>Add-on settings</i> page switches it off.</td></tr>
<tr><td width="24%" valign="top">🌐 <b>Language</b></td><td valign="top">English and 简体中文, following Windows until you pick one.</td></tr>
</table>

## FAQ

<details>
<summary><b>Does Nimby3D change my saves or the game?</b></summary>
<br>
Nimby3D reads saves without writing to them. Installation adds ReShade’s <code>dxgi.dll</code>, the add-on and its data alongside the game. It leaves the game executable intact. ReShade installs graphics hooks inside the game process. The add-on reads live train data from memory and changes the displayed frame. See <a href="CHANGELOG.md#how-it-runs">How it runs</a>.
</details>

<details>
<summary><b>Windows or my antivirus warns about it</b></summary>
<br>
Nimby3D is not code-signed, so SmartScreen asks first: <b>More info → Run anyway</b>. The add-on is loaded by <a href="https://reshade.me">ReShade</a> through its official add-on build of <code>dxgi.dll</code>, which some antivirus programs flag only because it is loaded by the game.
</details>

<details>
<summary><b>My trains are plain boxes</b></summary>
<br>
A train looks like its real self when its mod carries a 3D model in a <code>nimby3d</code> folder. Without one it is drawn as a car of the right length. You can make the model with the <b>Train editor</b>. If the mod has a model and the train is still a box, the <b>Check-up</b> on the Home page says why: a file was refused, a limit was reached, or the game has not told Nimby3D yet which train it is.
</details>

<details>
<summary><b>The station signs have no icons</b></summary>
<br>
Icons need a save of NIMBY Rails 1.20 and icons that are PNG files. A station's own icon comes first; without one the sign shows the icons of the lines that stop there, up to nine. The icons are read when the save's data is refreshed, so keep the icon mod installed (local or Workshop), and after changing an icon in the game, save and click <b>Refresh save data</b>. Older saves, SVG icons and stations without an icon keep a sign with the name alone.
</details>

<details>
<summary><b>It runs slowly</b></summary>
<br>
Press <kbd>F10</kbd> in the game and pick a lower preset (High, Medium, Low or Minimal), or lower the building range, shadows and clouds one by one. The panel shows what costs the most time on your graphics card.
</details>

<details>
<summary><b>Something does not show up</b></summary>
<br>
Click <b>Refresh save data</b> after building new track, or turn on <b>Auto-sync saves</b>. The small square at the bottom left of the game shows the state: red = finding the place, green = found, cyan = 3D, orange = 3D but the place is unknown. The <b>Add-on log</b> and <b>ReShade log</b> tabs in Nimby3D show what happened.
</details>

<details>
<summary><b>How do I remove it?</b></summary>
<br>
Close the game, open Nimby3D and click <b>Uninstall &amp; delete</b>. It shows the list first. Then delete the Nimby3D folder. Nimby3D's own settings are in <code>%LOCALAPPDATA%\Nimby3D</code>.
</details>

## Source and technology stack

| Component | Implementation | Source |
| --- | --- | --- |
| In-game renderer | C++20 ReShade add-on for Direct3D 11. HLSL draws terrain, railway geometry, trains and foliage. | [Add-on entry point](src/addon.cpp) · [Scene shaders](src/scene_hlsl.h) |
| Shader packs | The optional backend reads Iris/OptiFine-format packs, runs GLSL passes in OpenGL and shares GPU resources with Direct3D through WGL interop. | [Render bridge](src/iris/bridge.h) · [Pack runtime](src/iris/runtime.h) |
| Map and geometry | A background tile loader reads PMTiles elevation and vector data. Clipper2 handles polygon clipping for buildings along tracks. | [Tile loader](src/loader.h) · [Decoders](src/tiles.h) · [Rail clearance](src/railcut.h) |
| Desktop manager | A C# Windows launcher starts the Python manager. Its HTML, CSS and JavaScript interface runs in pywebview with WebView2. | [Launcher](release/Nimby3DLauncher.cs) · [Manager](manager/app.py) · [Interface](manager/ui/) |
| Models | The train editor imports GLB and exports GOV2 meshes with rig metadata. A separate Python generator builds ambient road vehicles and boats. | [Train editor](manager/trainmodel/) · [Traffic models](tools/make_ambient_models.py) |

### Build from source

From the repository root on 64-bit Windows, use Python 3.10 or newer and Zig's bundled Clang. The checkout includes the ReShade headers and Clipper2 sources used by the build.

```powershell
python -m venv .venv
.\.venv\Scripts\python.exe -m pip install ziglang==0.16.0
.\.venv\Scripts\python.exe build.py --test
.\.venv\Scripts\python.exe tests/test_trains.py
```

The build writes the add-on (`nimby3d.addon64`), the shader-pack inspector and the settings schema to `build/`. The native checks cover train identification, ambient GLB loading and HLSL compilation. The editor tests also support comparison with a local GO model pack via `N3D_GO_REFERENCE`, set to its `nimby3d` directory. For a ready-to-play installation, use the [Windows release](https://github.com/adaihappyjan/NIMBY-3D/releases/latest).

## Credits

- The portrait on the About page is art by **PoLa** ([pixiv](https://www.pixiv.net/users/26489227)), cropped from “水着ルビー” ([artwork](https://www.pixiv.net/artworks/110183004)) and used as the author's avatar. The character, 星野ルビー (Hoshino Ruby) from 【推しの子】, belongs to its rights holders. The portrait is not covered by Nimby3D's licence.
- Nimby3D includes ReShade, Python and other components under their own licences: see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Licence

Nimby3D is released under the [MIT licence](LICENSE). It is a fan project and is not affiliated with Weird and Wry (NIMBY Rails) or with ReShade.

<br>

<div align="center">
<img src="docs/images/logo.png" alt="" width="56"><br>
<sub>Made for the NIMBY Rails community by <a href="https://github.com/adaihappyjan">adaihappyjan</a> · also by the author: <a href="https://github.com/adaihappyjan/NIMBY-Timetable-Toolkit">NIMBY Timetable Toolkit</a></sub>
</div>
