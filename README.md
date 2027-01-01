<img src="docs/readme/header.en.svg" alt="The Forest: the PC game, native on iPhone. Unofficial port." width="100%">

<p align="center"><b>English</b> · <a href="README.ru.md">Русский</a></p>

<p align="center">
  <img alt="iOS 17+" src="https://img.shields.io/badge/iOS-17%2B-22302d?style=for-the-badge&labelColor=0b1413&color=22302d">
  <img alt="Version 0.38" src="https://img.shields.io/badge/version-0.38-22302d?style=for-the-badge&labelColor=0b1413&color=22302d">
  <img alt="Status: beta" src="https://img.shields.io/badge/status-beta-22302d?style=for-the-badge&labelColor=0b1413&color=22302d">
  <img alt="Metal" src="https://img.shields.io/badge/graphics-Metal-22302d?style=for-the-badge&labelColor=0b1413&color=22302d">
</p>

<br>

<p align="center">An unofficial port of the PC version of The Forest to iPhone, with its own launcher and touch controls.<br>Built on <a href="https://github.com/VinTeRuS/mafia2-re">mafia2-re</a> by <b>VinTeRuS</b>.</p>

<h3 align="center">The game's own code, <b>translated to C</b> and built for the iPhone's processor.<br>You bring <b>your own copy</b>. There are <b>no game files</b> here.</h3>

<br>

## What it does

<table>
<tr><td width="42%" align="center"><img src="docs/readme/phone-installed.png" alt="The launcher with the game installed" width="270"></td><td width="58%" valign="middle"><sub><code>01 / 06</code></sub><h3>A launcher of its own</h3><p>Sign in to Steam, download, play. The hill on the screen lights up as the download climbs.</p><ul><li>Checks that your account owns the game</li><li>The password goes only to Steam and is never stored</li><li>The sign-in key stays in this iPhone's Keychain</li></ul></td></tr>
<tr><td width="58%" valign="middle"><sub><code>02 / 06</code></sub><h3>Your copy, straight from Steam</h3><p>2.1 GB to download, 6 GB on the phone. No computer needed for the game files.</p><ul><li>Pause and resume at any time</li><li>Every piece is checked before it is written</li><li>Damaged files are found and downloaded again</li></ul></td><td width="42%" align="center"><img src="docs/readme/phone-download.png" alt="The download at 43 %" width="270"></td></tr>
<tr><td width="42%" align="center"><img src="docs/readme/phone-settings.png" alt="Graphics settings with three presets" width="270"></td><td width="58%" valign="middle"><sub><code>03 / 06</code></sub><h3>Three presets, or your own</h3><p>Fast, Balanced and Beautiful, and eleven settings below them, from 450 to 1080 lines.</p><ul><li>Steady pace: the game holds 60, 40 or 30</li><li>Smart upscaling, also with MetalFX</li><li>Shadows, grass, light, textures, physics</li></ul></td></tr>
<tr><td width="46%" valign="middle"><sub><code>04 / 06</code></sub><h3>Touch controls made for it</h3><p>Stick on the left, camera on the right, and separate sets for the world, the bag, the book and menus.</p><ul><li>Aim while you strike</li><li>Move and resize every button</li><li>Left-handed layout</li></ul></td><td width="54%" align="center"><img src="docs/readme/controls.jpg" alt="Touch controls over the forest" width="460"></td></tr>
<tr><td width="54%" align="center"><img src="docs/readme/book.jpg" alt="The survival book" width="460"></td><td width="46%" valign="middle"><sub><code>05 / 06</code></sub><h3>The game's own screens, made larger</h3><p>Menus, options and the gauge are laid out for the phone while the game runs. Its files stay as they are.</p><ul><li>The gauge sits clear of the buttons</li><li>The picture stays clear of the Dynamic Island</li><li>The game's own languages, Russian included</li></ul></td></tr>
<tr><td width="46%" valign="middle"><sub><code>06 / 06</code></sub><h3>The single-player game</h3><p>Forest, caves, building, crafting, cannibals, saves and sound.</p><ul><li>Direct3D 9 drawn through Metal</li><li>FMOD sound recompiled too</li><li>Far models drawn with fewer triangles</li></ul></td><td width="54%" align="center"><img src="docs/readme/village.jpg" alt="A village in the forest" width="460"></td></tr>
</table>

<sub>The launcher and controls are drawn by the app's own code. Game pictures were taken on a Mac with the same port; the touch controls are laid over one of them.</sub>

## How it works

<img src="docs/readme/pipeline.en.svg" alt="Game: TheForest32.exe to C to arm64. Scripts: C# compiled by the game's Mono, then C or an interpreter. Picture: Direct3D 9 to DXVK to MoltenVK to Metal." width="100%">

The program and its libraries are translated from x86 to C ahead of time. The game's C# is compiled by its own Mono as on Windows; the result is never executed as it is, but runs as C prepared earlier or in the interpreter. So the app needs no JIT. Around it stands a small Windows of its own: memory, threads, files, window and input.

More: [how the port works](docs/PORT.md) · [developer notes](docs/RESUME.md) · [launcher](ios/launcher/README.md) · [touch controls](ios/controls/README.md)

## Where it stands

| | |
| --- | --- |
| **Works** | The single-player game with graphics, sound, saves and touch controls |
| **Tested** | 0.38 on a Mac. Earlier versions on an iPhone 16 Pro Max; 0.38 has not been confirmed on the phone yet |
| **Still open** | Frame rate once the phone is hot, and short freezes |
| **Missing** | Multiplayer, Steam features, VR |

> [!NOTE]
> The launcher is in Russian for now. The touch controls are in Russian and English.

## Build your own

There is no ready app to download, and there will not be one: it would contain code made from the game. You build it on your Mac from your own copy.

<table><tr>
<td width="33%" valign="top"><h1>01</h1><b>Prepare</b><br><sub>A Mac with Apple silicon, Xcode, Python with pefile and capstone, Ghidra, and the Windows version of the game you own.</sub></td>
<td width="33%" valign="top"><h1>02</h1><b>Translate</b><br><sub>Export the function lists with <a href='tools/ghidra/ExportFunctions.java'>Ghidra</a>, then <code>tools/regen.sh</code> writes the C code into <code>build/</code>. It never goes into git.</sub></td>
<td width="33%" valign="top"><h1>03</h1><b>Build and install</b><br><sub><code>tools/launcher-app.sh</code> makes the IPA. Install it with your own signing tool or LiveContainer.</sub></td>
</tr></table>

```bash
FOREST_GAME="$HOME/TheForest-data/game" tools/regen.sh
```

```bash
sh tools/launcher-app.sh ios
```

> [!IMPORTANT]
> This is not a one-button build yet. SDL, MoltenVK and DXVK are built first, as in [mafia2-ios](https://github.com/dedsec-reth0/mafia2-ios), with [this patch](tools/patches/dxvk-forest.patch) on DXVK. The translation fits one exact build of the game. For full speed, scripts must also be recorded on the Mac: see the [notes](docs/RESUME.md).

## Questions

<details><summary><b>Is it an emulator?</b></summary>

No. The program is translated to C ahead of time and compiled for the iPhone. A small interpreter runs only the scripts that were not translated.

</details>
<details><summary><b>Do I need a jailbreak or JIT?</b></summary>

No. The app does need the increased memory limit, so the signing tool has to keep its entitlements.

</details>
<details><summary><b>Which iPhone?</b></summary>

It is developed for the iPhone 16 Pro Max with 8 GB of memory. Other models have not been tested.

</details>
<details><summary><b>Can I send the built app to a friend?</b></summary>

Please don't. It contains code made from the game. Everyone builds from their own copy.

</details>
<details><summary><b>Is the Steam sign-in safe?</b></summary>

The password is encrypted with Steam's key and sent only to Steam. The code is in <a href='ios/launcher/Launcher/Steam'>ios/launcher/Launcher/Steam</a>. Valve has no official way for other apps to download games, so this can stop working.

</details>

## Credits

- **[VinTeRuS](https://github.com/VinTeRuS)**, author of [mafia2-re](https://github.com/VinTeRuS/mafia2-re): the x86 recompiler, the Windows layer and the Direct3D 9 bridge this port grew from.
- **[dedsec](https://github.com/dedsec-reth0)**: this port, built on [mafia2-ios](https://github.com/dedsec-reth0/mafia2-ios). New here are the x86 interpreter, C# without JIT, the Unity and FMOD work, the launcher, the touch controls and the work on speed.
- [DXVK](https://github.com/doitsujin/dxvk), [MoltenVK](https://github.com/KhronosGroup/MoltenVK) and [SDL](https://libsdl.org).

If you use this code, keep VinTeRuS's [conditions](https://github.com/VinTeRuS/mafia2-re#credits-and-forks): credit the author with a link, say which changes are yours, do not sell builds, and do not publish game files or code made from them. mafia2-re has no standard open-source licence, so this repository does not claim one either.

---

<p align="center"><img src="docs/readme/icon.png" width="64" alt="App icon"></p>

<p align="center"><sub>A fan project, not affiliated with Endnight Games or Valve. The Forest and the game art in the screenshots belong to Endnight Games.<br>This repository contains no game files and no code generated from them.</sub></p>
