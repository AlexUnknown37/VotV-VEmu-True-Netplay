# VotV True Netplay

True netplay for **VEmu**'s console games in **Voices of the Void** co-op. A friend who plays along at your console runs the game on their own PC and only the button presses travel, instead of watching a video of yours.

This mod does nothing by itself. It is an add-on for the **VotV Folder Sync** mod, which runs on the **Multivoid** co-op mod; Folder Sync finds this one, loads it and lends it its connection, TV picture and sound. What it does for players, its limits and how to install it: [packaging/netplay/README.md](packaging/netplay/README.md). Changes: [packaging/netplay/CHANGELOG.md](packaging/netplay/CHANGELOG.md).

## Layout

- `native/netplay/mod.cpp`: the mod's DLL (`true-netplay.dll`). The session rules and the guest's emulator.
- `native/netplay/wrapper.cpp`: `bsnes2014_balanced_libretro.dll`, a small core file. It is not an emulator. VEmu loads it in place of the player's real core (bsnes, fceumm, mgba...) and it passes everything on to that core, noting each frame's buttons. For other cores the mod copies it under that core's name.
- `native/netplay/session.h`, `runner.h`, `rom.h`, `netplay_block.h`: the netplay session, the guest's emulator loop, game files, and the memory shared with the wrapper.
- `native/netplay/netplay_api.h`: the only line to Folder Sync: plain C tables, version-checked. Folder Sync carries a copy; the two `Version`s must match.
- `native/netplay/test.cpp`: `netplay-test.exe`. `netplay-test connect <true-netplay.dll>` checks the DLL without the game; `netplay-test run <wrapper> <core> <rom> <system dir> 10000 runner <rom>` plays an owner and a guest side by side and compares them; `netplay-test replay <core> <rom> <system dir>` checks that a core plays a loaded state on the same way.
- `native/include/nlohmann`: nlohmann/json (MIT). `tools/core-step-test/libretro.h`: the libretro API header (MIT).

## Build

Windows, Visual Studio 2022 or newer, CMake 3.20 or newer. miniz comes from a Multivoid checkout (no submodules needed):

```
git clone https://github.com/VOTV-MP/Multivoid work/Multivoid
git -C work/Multivoid checkout a9ae81c

cmake -S native/netplay -B build/netplay -A x64
cmake --build build/netplay --config Release
build\netplay\Release\netplay-test.exe connect "$PWD\build\netplay\Release\true-netplay.dll"
```

(PowerShell. `connect` needs the DLL's full path.)

With Multivoid somewhere else, add `-DMULTIVOID_DEPS=<Multivoid>/src/votv-coop/third_party`.

The mod manager ZIP holds `manifest.json`, `README.md`, `CHANGELOG.md`, `LICENSE` and `icon.png` at the top, and under `mod/`: `netplay/true-netplay.dll`, `netplay/bsnes2014_balanced_libretro.dll` and the third-party licences.

Not in this repository: game files, emulator cores, ROMs, BIOS or coprocessor files. Each player's own VEmu supplies the core and the games.

Built with AI assistance (Anthropic Claude).
