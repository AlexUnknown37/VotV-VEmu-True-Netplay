# VotV True Netplay

Full multiplayer **VEmu** console support for **Voices of the Void 0.9.0n** over stock **Multivoid** (0.9.292 / 0.9.208):

- **Live console streaming (built in):** walk up to a TV plugged into a friend's VEmu console to watch and hear their game live (H.264 video + Opus audio). No ROM needed to watch.
- **Play along (P2–P4):** press **F9** at the TV to take a controller (keyboard or gamepad, using your own VEmu keymaps).
- **True Netplay (60 fps local execution):** when you have the same game, core, and BIOS/system files as the console's owner, your PC runs the game locally at full speed and only button presses travel.
- **Works completely standalone OR paired:** install standalone with just `unreal-shimloader`, Multivoid, and VEmu, or pair with **[VotV Folder Sync](https://github.com/AlexUnknown37/VotV-MP-Custom-Folder-Sync)** (recommended).

## Related Mods

- **Recommended companion — [VotV Folder Sync](https://github.com/AlexUnknown37/VotV-MP-Custom-Folder-Sync) (0.6.0+):** automatically pairs with True Netplay regardless of load order so both mods share a single Multivoid hook, a single F8 menu, Custom/wall/TV/radio sync, and **one-click exact ROM, core, and BIOS/system sync prompts** (with backups) whenever a guest needs matching files for True Netplay.
- **Only want live video streaming? — [VEmu MP Video Streaming](https://github.com/AlexUnknown37/VotV-VEmu-MP-Video-Streaming) (standalone):** if you only want live H.264/Opus video streaming and P2–P4 controls without local True Netplay execution, install the standalone **VEmu MP Video Streaming** mod instead. **VotV True Netplay already includes VEmu video streaming** — do not install both together (if both are installed by mistake, VEmu MP Video Streaming detects True Netplay, stands down cleanly with zero duplicate hooks, and True Netplay displays a reminder in F8). Players using either mod cross-play cleanly on the same console.

Tested True Netplay systems: SNES, NES, PC Engine, Game Boy, Game Boy Color, Game Boy Advance and Nintendo 64 (`parallel_n64`, in software). The full compatibility table and install guide: [packaging/netplay/README.md](packaging/netplay/README.md). Changes: [packaging/netplay/CHANGELOG.md](packaging/netplay/CHANGELOG.md). Full rules, limits and inner workings: [packaging/netplay/DETAILS.md](packaging/netplay/DETAILS.md).

## Default keys

| Key | What it does |
|---|---|
| **F8** | Opens and closes the settings menu (shared with Folder Sync when paired, or True Netplay's own menu when standalone). |
| **F9** | At the TV: takes a controller (player 2 to 4), F9 again gives it back. With the same game, core, and BIOS files, your own PC then runs the game locally. |

Both keys and your gamepad choice (`Any gamepad`, `Gamepad 1` to `4`, or `Keyboard only`; Xbox-style XInput pads or Steam Input) can be changed in **F8 > Keys**. **The owner** plays with VEmu's own controls. **A guest** plays with the controls set in their own VEmu for that console (VEmu's F9 menu > Controls, in VEmu's `keymaps` folder). Without a layout for that console, the mod uses these RetroPad defaults:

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

- `native/netplay/mod_entry.cpp`, `emu_core.cpp`, `emu_bridge.cpp`, `standalone_net.cpp`, `standalone_overlay.cpp`, `vemu_guard.cpp`, `media_*.cpp`, `mod.cpp`: the unified UE4SS mod DLL (`dlls/main.dll`), exporting `start_mod`, `uninstall_mod`, `netplay_connect`, `votv_true_netplay_active`, and `votv_true_netplay_warn_duplicate`. Automatically discovers Folder Sync's `folder_sync_host_connect` export when installed, or starts its own Multivoid GNS hook and DX11/ImGui overlay when standalone.
- `native/lua/VotV-TrueNetplay/Scripts/main.lua`: the game-side UE4SS Lua script (console detection, TV render targets, SmartTV+ `VEmu.AVInput` tagging, cartridge reload).
- `native/netplay/wrapper.cpp`: `netplay/bsnes2014_balanced_libretro.dll`, a small wrapper core (not an emulator) that VEmu loads in place of the real core during True Netplay.
- `native/netplay/session.h`, `runner.h`, `rom.h`, `options.h`, `netplay_block.h`, `netplay_api.h`: the netplay session, isolated guest runner, ROM/BIOS verification, and shared memory block.
- `native/include/folder_sync/`: shared wire envelope (`addon_wire.h`), VEmu keymap reader (`keymap.h`), and host/plugin pairing ABI + shared UI (`emu_host_api.h`, `emu_ui.h`).
- `native/netplay/test.cpp`: `netplay-test.exe`. `netplay-test connect <main.dll>` checks the DLL without the game; `netplay-test run <wrapper> <core> <rom> <system dir> 10000 runner <rom>` plays an owner and guest side by side.
- `native/include/nlohmann`, `native/third_party/openh264`, `tools/core-step-test/libretro.h`: header-only dependencies (Cisco's OpenH264 DLL itself is never shipped).

## Build

Windows, Visual Studio 2022 or newer, CMake 3.20 or newer. MinHook, Dear ImGui, Opus, GameNetworkingSockets headers, and miniz come from a Multivoid checkout:

```
git clone https://github.com/VOTV-MP/Multivoid work/Multivoid
git -C work/Multivoid checkout a9ae81c
git -C work/Multivoid submodule update --init src/votv-coop/third_party/minhook src/votv-coop/third_party/imgui src/votv-coop/third_party/opus src/votv-coop/third_party/GameNetworkingSockets

cmake -S native/netplay -B build/netplay -A x64
cmake --build build/netplay --config Release
build\netplay\Release\netplay-test.exe connect "$PWD\build\netplay\Release\main.dll"
```

(PowerShell. `connect` needs the DLL's full path.)

With Multivoid somewhere else, add `-DMULTIVOID_DEPS=<Multivoid>/src/votv-coop/third_party`.

The mod manager ZIP holds `manifest.json`, `README.md`, `CHANGELOG.md`, `LICENSE` and `icon.png` at the top, and under `mod/`: `dlls/main.dll`, `Scripts/main.lua`, `enabled.txt`, `netplay/bsnes2014_balanced_libretro.dll`, and the third-party licences.

Not in this repository: game files, Multivoid's DLLs, emulator cores, ROMs, BIOS/coprocessor files, or Cisco's OpenH264 binary. Each player's own VEmu supplies the cores and games.

Built with AI assistance (Anthropic Claude, OpenAI Codex, and Google Gemini).
