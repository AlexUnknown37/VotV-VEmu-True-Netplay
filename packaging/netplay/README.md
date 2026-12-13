# VotV True Netplay 0.2.0 test 1 (beta)

Full multiplayer **VEmu** console support for **Voices of the Void 0.9.0n** over stock **Multivoid**:

- **Live console streaming (built in):** walk up to a TV plugged into a friend's VEmu console to watch and hear their game live (H.264 video + Opus audio). No ROM needed to watch.
- **Play along (P2–P4):** take a controller with **F9** using your own VEmu keymaps and XInput/Steam Input gamepad.
- **True Netplay (60 fps local execution):** when you have the same game, core, and BIOS/system files as the console's owner, your PC runs the game itself at full speed and only button presses travel.
- **Standalone OR paired:** works completely **standalone** (with just unreal-shimloader, Multivoid, and VEmu), or **automatically pairs** with **[VotV Folder Sync](https://github.com/AlexUnknown37/VotV-MP-Custom-Folder-Sync) 0.6.0+** (recommended).

## Related Mods

- **Recommended companion — [VotV Folder Sync](https://github.com/AlexUnknown37/VotV-MP-Custom-Folder-Sync) (0.6.0+):** automatically pairs with True Netplay so both share one Multivoid hook, one F8 menu, Custom asset/wall/TV/radio sync, and **one-click exact ROM, core, and BIOS/system sync prompts** (with backups) whenever True Netplay detects a missing or mismatched file.
- **Only want live video streaming? — [VEmu MP Video Streaming](https://github.com/AlexUnknown37/VotV-VEmu-MP-Video-Streaming) (standalone):** if you only want live H.264/Opus console streaming and P2–P4 play without local True Netplay execution, use the standalone **VEmu MP Video Streaming** mod instead. **VotV True Netplay already includes VEmu video streaming** — do not install both together (if both are installed by mistake, VEmu MP Video Streaming automatically stands down and True Netplay displays a reminder in F8). Players using either mod cross-play cleanly on the same console.

## You need

- Voices of the Void **0.9.0n**, running in **DirectX 11**.
- **Multivoid** b292 (b208 also works) with **unreal-shimloader**.
- **VEmu 1.1.1** (needs ReFusion; in VEmu's settings set **RHI Mode** to 0 / D3D11).
- **Recommended:** **[VotV Folder Sync](https://github.com/AlexUnknown37/VotV-MP-Custom-Folder-Sync) 0.6.0+** for automatic Custom asset sync and one-click exact ROM/core/BIOS sync prompts in F8.

## Install

Close the game first.

- **Gale or r2modman:** import this ZIP as a local mod. Keep unreal-shimloader, Multivoid, and VEmu turned on (plus VotV Folder Sync if you use it).
- **By hand:** make a folder named `VotV-TrueNetplay` in your shimloader mod folder (in Gale: `shimloader/mod`) and copy everything from this ZIP's `mod` folder into it. You should end up with `VotV-TrueNetplay/dlls/main.dll`, `VotV-TrueNetplay/Scripts/main.lua`, `VotV-TrueNetplay/enabled.txt`, and `VotV-TrueNetplay/netplay/bsnes2014_balanced_libretro.dll`. (If updating from 0.1.0, delete any old `netplay/true-netplay.dll`.)

To check how it started:
- **Paired with Folder Sync:** `%LOCALAPPDATA%\VotV\FolderSync\addon.log` says `Paired with VotV Folder Sync`.
- **Standalone:** `%LOCALAPPDATA%\VotV\VEmuNetplay\netplay.log` says `VotV True Netplay 0.2.0 starting in standalone mode`.

## Default keys

| Key | What it does |
|---|---|
| **F8** | Opens and closes the settings menu (shared with Folder Sync when paired, or True Netplay's own menu when standalone). |
| **F9** | At a TV showing a friend's console game: take a controller. Press again to give it back. |

Change keys and your gamepad choice in **F8 > Keys** (combinations such as Ctrl+F8 work too). When standalone, keys are stored in `%LOCALAPPDATA%\VotV\VEmuNetplay\keys.json` (when paired, in `FolderSync\keys.json`). While this mod is on, F8 no longer resets a VEmu game.

## How to use it

- **Watch:** walk up to the TV a friend's VEmu console is plugged into. You see and hear their game. You don't need to have the game.
- **Play along:** the owner ticks **Let other players join my game as player 2 to 4** in F8. At the TV press **F9** to take a controller (player 2, then 3, then 4). You can't walk while holding a controller.
- **Your controls** are the ones you set in your own VEmu for that console (VEmu's F9 menu > Controls). Pick your gamepad in **F8 > Keys**. Without a VEmu keymap, defaults are:
  - arrows = D-pad, Z X A S = B A Y X, Q W = L R, D C = L2 R2, Enter = Start, Right Shift = Select;
  - N64: arrows = D-pad, W A S D = control stick, Left Shift = Z, Enter = Start.
- **True Netplay:** the console's owner ticks **True netplay** in F8. The game reloads once (about 8 seconds) and carries on where it was. Anyone holding a controller presses F9 again. If you have the exact same game, core, and BIOS/system files, your PC takes over running the game locally.
  - **Paired with Folder Sync:** if any core, BIOS, or ROM file is missing or differs, F8 offers one-click **Sync exact file** prompts (with backups) and retries automatically.
  - **Standalone:** if files are missing or differ, F8 names what is missing and stays on the live video stream. You can place the matching files manually (or install VotV Folder Sync to sync them).
  - **Advanced users:** tick **Force join: ignore file checks (Advanced User - may desync)** in F8 to skip hash checks and match ROMs by filename/stem.

## Which consoles (True Netplay)

Live video streaming and P2–P4 play work on VEmu consoles in general. True Netplay local execution supports:

| Console | Core | |
|---|---|---|
| SNES | `bsnes2014_balanced` | works |
| NES | `fceumm` | works |
| Nintendo 64 | `parallel_n64` | works |
| Game Boy, Game Boy Color, Game Boy Advance | `mgba` | works (not yet tried in the game) |
| PC Engine | `mednafen_pce_fast` | works (not yet tried in the game) |
| Game Boy, Game Boy Color | `gambatte` | doesn't work: played through the video |
| Nintendo 64 | `mupen64plus_next` | doesn't work: use `parallel_n64` |

Other cores are tried automatically. If one doesn't work, F8 says why and everyone plays through the live video.

## Steam Deck, Linux, and Windows N

- **No video on the TV, only sound:** Steam Deck, Linux (Proton), and Windows N lack a usable Windows H.264 codec. Download `openh264-2.7.0-win64.dll.bz2` from `ciscobinary.openh264.org`, unpack it, and put `openh264-2.7.0-win64.dll` in `%LOCALAPPDATA%\VotV\VEmuNetplay` (or `%LOCALAPPDATA%\VotV\FolderSync` — both are checked). It is not in this ZIP because Cisco's licence only covers copies each player downloads from Cisco. *OpenH264 Video Codec provided by Cisco Systems, Inc.*

## Known limits & SmartTV+

- **SmartTV+ (1.1.0):** console streaming works on vanilla TVs (including TVs playing a SmartTV+ channel — this mod tags the TV `VEmu.AVInput` while watching and restores the channel when you walk away). SmartTV+'s phone and projector props are not synced by Multivoid, so other players cannot watch a console plugged into them (F8 tells you when this happens).
- While true netplay is on, the core uses its default settings on every PC (N64 runs in software). Turbo buttons built into a core do nothing during true netplay, and VEmu's rewind steps back one second at a time.
- The F8 switches are off again after you quit the game.

## Uninstall

Close the game and remove this mod's folder. Folder Sync (if installed) carries on without it.

What changed in each version: `CHANGELOG.md`.

## Credits

Built with AI assistance (Anthropic Claude, OpenAI Codex, and Google Gemini). Uses Dear ImGui, MinHook, Opus, miniz, nlohmann/json, the libretro interface header, the public GameNetworkingSockets interface headers, and the OpenH264 interface headers (the OpenH264 library itself is not included). Multivoid and unreal-shimloader provide the existing game/network and loader environment. See LICENSE and licenses/ for notices. No game files, emulator cores, ROMs or replacement Multivoid DLL are included.
