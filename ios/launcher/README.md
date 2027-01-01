# iPhone launcher

One screen: sign in to Steam, download your own copy of The Forest for Windows, start the port. For personal use on a
sideloaded iPhone. Not made or supported by Valve or Endnight; Valve offers no official way for other programs to download
games, so this can stop working. The base port is [mafia2-re](https://github.com/VinTeRuS/mafia2-re) by **VinTeRuS**.

- Sign-in: Steam's own sign-in by name and password, approved in the Steam app or with a Steam Guard code; or the QR code, for a
  Steam app on another phone. The password is encrypted with the RSA key Steam gives for that attempt, sent only to Steam and never
  stored or logged. The session token is kept only in this device's Keychain (`Vault.swift`), never in files or backups.
- Purchase check: Steam's ownership ticket for app 242760, and Steam's refusal to give the depot key to accounts without the
  game. There is no other way in. "Play" needs a check that passed for the signed-in account.
- Download: depot 242761 at the build the port's code was made from (`GameCatalog.portBuild`, change it with `tools/regen.sh`).
  Each chunk is checked before it is written; a stopped download goes on where it was.
- No game files, art or code generated from them are in this folder.

`Launcher/Steam` and `Launcher/Codec` are written for this project with Apple's frameworks only. SteamKit2 (LGPL-2.1) and
DepotDownloader (GPL-2.0) are .NET programs and are not used; SteamKit's sources and SteamDatabase/Protobufs served as the
description of the protocol.

## Where the port plugs in

`tools/launcher-app.sh ios` builds this app with the port inside (it needs `build/recomp`, made from your own game by
`tools/regen.sh`) and writes a new `build/launcher-out.<x>/ForestLauncher.ipa`. "Play" calls
`int forest_ios_run(const char *game_folder, const char *save_folder)` (`GameEntry.swift`, `src/host/ios_app.mm`): it returns at
once and the game starts on the next turn of the main run loop, in a window above the launcher's. The log is
`Documents/forest.log`; "Отправить журнал запуска" shares it with the one before. Built from Xcode alone the app has no port and says so.
In the Simulator `FOREST_TEST_PLAY=<game folder>` starts the port without Steam.

## Build and test

    open ForestLauncher.xcodeproj
    tests/run.sh                 # Steam module on macOS, without an account
    tests/run.sh <empty folder>  # also downloads 68 MB of free Steam files: stop, resume, damage, repair
    tests/settings.sh            # the game's settings: key names, presets, what stays after a restart
    tests/shots.sh <folder>      # pictures of every screen at the iPhone 16 Pro Max size, from a Mac build of the same views
    tests/zstd_test.c            # decoder check: packed file, original file

`FOREST_DEMO=ready|download|paused|installed` shows a screen without Steam (Debug builds only).
Sign-in, the whole download and "Play" worked on a real iPhone 16 Pro Max (December 2026).

The bundle id stays `com.dedsec.forest.launcher`: a new version installed over the old one keeps the game and the sign-in.

## Game settings

`Launcher/GameSettings.swift` holds the whole list: keys, values, names and presets. The screen draws whatever is there. The
values are kept in `UserDefaults.standard` as Int (`gfxLines`, `gfxUpscale`, `gfxFps`, `gfxShadows`, `gfxDistance`, `gfxGrass`, `gfxTextures`,
`gfxLight`, `gfxEffects`, `gfxPhysics`), and the port applies them when the game starts. `gfxPreset` is only for the launcher.
