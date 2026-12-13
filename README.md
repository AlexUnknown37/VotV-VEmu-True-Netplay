# VotV True Netplay

True netplay for **VEmu**'s console games in **Voices of the Void** co-op. A friend who plays along at your console runs the game on their own PC and only the button presses travel, instead of watching a video of yours.

Without this mod, Folder Sync already lets everyone watch a console game as a live video on the TV and join it as player 2 to 4 (F9 takes a controller; the game runs on the owner's PC). This mod adds the other way: a player who has the same game and core runs it on their own PC. Players with and without it can share one console.

Tested systems: SNES, NES, PC Engine, Game Boy, Game Boy Color, Game Boy Advance and Nintendo 64 (`parallel_n64`, in software). The list with each core: [packaging/netplay/README.md](packaging/netplay/README.md).

This mod does nothing by itself. It is an add-on for **VotV Folder Sync** (0.5.0 test 4, interface version 3), which runs on the **Multivoid** co-op mod; Folder Sync finds this one, loads it and lends it its connection, TV picture and sound. Before starting, True Netplay verifies the exact core, BIOS/system files and ROM against the console's owner (isolating the guest's `system` folder so stray BIOS files cannot desync) and asks Folder Sync to prompt you in F8 if anything needs syncing; advanced users can bypass file checks with **Force join: ignore file checks** in F8. What it does for players, its limits and how to install it: [packaging/netplay/README.md](packaging/netplay/README.md). Changes: [packaging/netplay/CHANGELOG.md](packaging/netplay/CHANGELOG.md). Full rules, limits and inner workings: [packaging/netplay/DETAILS.md](packaging/netplay/DETAILS.md).

## Default keys

This mod adds no keys of its own; it uses Folder Sync's.

| Key | What it does |
|---|---|
| **F8** | Folder Sync's menu. The console's owner ticks **True netplay: a player who has this game runs it on their own PC** there; a player who plays along keeps **Run the game on my own PC when I play along** ticked. |
| **F9** | At the TV: takes a controller (player 2 to 4), F9 again gives it back. With the same game file, your own PC then runs the game. |

Both keys can be changed in Folder Sync's F8 > **Keys**. **The owner** plays with VEmu's own controls. **A guest** plays with the controls they set in their own VEmu for that kind of console (VEmu's F9 menu > Controls, in VEmu's `keymaps` folder), on the gamepad picked in F8 > Keys > **Controller when you play along at a console** (any, 1 to 4, or keyboard only; Xbox-type pads). Analog sticks need Folder Sync 0.5.0 test 2 or newer. When their VEmu has no layout for that console, Folder Sync uses these (RetroPad names, as VEmu shows them):

| Most consoles | Keyboard | Gamepad |
|---|---|---|
| D-pad | Arrow keys | D-pad, also the left stick |
| B / A / Y / X | Z / X / A / S | bottom / right / left / top face button |
| L / R | Q / W | left / right shoulder |
| L2 / R2 | D / C | left / right trigger |
| Select / Start | Right Shift / Enter | Back / Start |
| L3 / R3 | none | left / right stick click |

| N64 (VEmu 1.1.1's own layout) | Keyboard | Gamepad |
|---|---|---|
| Left stick: the control stick | W A S D | left stick |
| Right stick: the C buttons | none | right stick |
| L2: Z | Left Shift | left trigger |
| R2 | E | right shoulder |
| B / A / Y / X | Z / K / X / I | bottom / right / left / top face button |
| L / R | J / L | none |
| Select / Start | Q / Enter | left shoulder / Start |
| D-pad | Arrow keys | D-pad |

## Layout

- `native/netplay/mod.cpp`: the mod's DLL (`true-netplay.dll`). The session rules and the guest's emulator.
- `native/netplay/wrapper.cpp`: `bsnes2014_balanced_libretro.dll`, a small core file. It is not an emulator. VEmu loads it in place of the player's real core (bsnes, fceumm, mgba...) and it passes everything on to that core, noting each frame's controls. For other cores the mod copies it under that core's name.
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
