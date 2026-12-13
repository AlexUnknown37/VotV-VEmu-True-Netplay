# VotV True Netplay: details

The full rules, limits and inner workings, moved here from the README. What changed in each build: CHANGELOG.md.

## Which games

Live video streaming and P2–P4 play work on VEmu consoles in general. True Netplay local execution works with any VEmu core that can save the game's state and draws without the graphics card. These cores were tested:

| System | Core | Result |
|---|---|---|
| SNES | `bsnes2014_balanced` | works, also in the game |
| NES | `fceumm` | works, also in the game |
| PC Engine / TurboGrafx-16 | `mednafen_pce_fast` | works (tested without the game) |
| Game Boy Advance | `mgba` | works (tested without the game) |
| Game Boy, Game Boy Color | `mgba` | works (tested without the game) |
| Game Boy, Game Boy Color | `gambatte` | does not: a loaded game goes another way on the other PC. Shared as video |
| Nintendo 64 | `parallel_n64` | works, also in the game (Super Mario 64). Runs in software while true netplay is ticked |
| Nintendo 64 | `mupen64plus_next` | does not: it draws with the graphics card. Use `parallel_n64` |

Other cores are tried automatically: if the two games ever differ three times, everyone goes back to the live video stream. With a core that does not work, the F8 menu says why and the game stays on live video.

## What you need

- **Voices of the Void 0.9.0n** (DirectX 11), **Multivoid** b292 (or b208) with **unreal-shimloader**, and **VEmu 1.1.1** (with ReFusion; set RHI Mode to 0 / D3D11).
- **Recommended companion:** **VotV Folder Sync 0.6.0+** ([VotV-MP-Custom-Folder-Sync](https://github.com/AlexUnknown37/VotV-MP-Custom-Folder-Sync)). True Netplay works completely standalone without it, but when paired with Folder Sync both mods share one Multivoid hook, one F8 menu, Custom/media/wall sync, and one-click exact ROM/core/BIOS sync prompts.
- **Want video streaming only?** If a player only wants live H.264/Opus console streaming and P2–P4 play without local execution, they can install the standalone **VEmu MP Video Streaming** ([VotV-VEmu-MP-Video-Streaming](https://github.com/AlexUnknown37/VotV-VEmu-MP-Video-Streaming)) mod instead. Both mods cross-play cleanly, and if both are accidentally installed together, VEmu MP Video Streaming detects True Netplay and stands down automatically.
- **For True Netplay local execution:** the same core file (in VEmu's `cores` folder under the same name), the same game file (ROM), and the same BIOS/system files the owner uses for that core (listed in the core's `.info` file). True Netplay pins their hashes in the offer, isolates the guest's `system` folder in a temporary directory so stray guest BIOS files cannot cause desyncs, and asks Folder Sync (when paired) to prompt you in F8 if any exact file is missing or differs. Advanced users can bypass these checks with **Force join: ignore file checks** in F8.

## How it is used

- **The console's owner** ticks **Let other players join my game as player 2 to 4** and **True netplay** in F8. The game is loaded again once (about 8 seconds; players holding a controller press F9 again) and goes on where it was. For that, VEmu saves a state into a free state slot (9 down to 3, one that holds no state of yours for this game), loads it back and the file is deleted; if all seven are taken, the game starts from the beginning.
- **A player who takes a controller** with F9 and has this mod, the same game file, the same core, and matching BIOS/system files switches to their own emulator automatically. Joining copies the owner's running game over, with its save memory, packed (under 0.5 MB for most systems, a few seconds, during which the TV stands still; N64 longer, see Limits). Leaving the controller returns to the live video stream.
- **Both ways stay.** Untick **Run the game on my own PC when I play along** in F8 to keep playing through the live video stream.
- The two games are compared once a second. If they ever differ, the owner's game is copied over again; after three differences that player goes back to the video. The same happens when nothing arrives from the owner's game for 30 seconds.
- **Saving and loading your VotV game** works as without the mod: VEmu 1.x puts the console's game back where it was, on VEmu's own core, and the save never names a file of this mod. If true netplay is still ticked, the game is loaded again through it ten seconds later. The tick is not remembered when you quit the game.
- **Rewind and quick save.** While another player runs your game on their own PC, VEmu's rewind goes back in steps of one second and a quick save can be up to one second old. During a rewind the other player's picture stands still, and it catches up a few seconds after you let go. After a rewind held for about 25 seconds or longer the other player is put back on the video and takes the controller again with F9. This was not tried by hand.

## Limits

- Players 1 to 4, analog sticks included (L2/R2/L3/R3 + both sticks).
- Turbo buttons that the core itself offers (for example mGBA's and FCEUmm's "Turbo A") do nothing while true netplay is ticked: their timing is not part of the game's saved state, so two PCs would press them at different moments.
- **N64:** joining copies about 1.5 MB packed (16.8 MB unpacked), so it takes longer than for the other systems: 15 to 25 seconds in the test without the game, a few seconds between two games on one PC, with up to three short gaps in the guest's sound while it catches up. The owner's game pauses for about a tenth of a second each time a player joins, after a load or a reset, and after a repair, while the core is started afresh on every PC (its software renderer keeps something no saved state holds).
- While true netplay is ticked, the core runs with its own default options on every PC (`parallel_n64`: with its software renderer, angrylion). Options you changed for that core in VEmu count again once you untick it and start the game again (unticking alone leaves the running game on the netplay core).
- The owner's presses are instant. A guest's press shows after one trip to the owner and back, on both screens at the same moment.
- The F8 switches are not remembered after a restart.
- VEmu's "Resume delay" setting above about 8 seconds: with true netplay ticked, a game loaded from a VotV save then starts from the beginning.

## How it works

The mod installs as a standard UE4SS mod folder (`VotV-TrueNetplay`):

- `dlls/main.dll`: unified C++ mod exporting `start_mod`, `uninstall_mod`, `netplay_connect`, `votv_true_netplay_active`, and `votv_true_netplay_warn_duplicate`. Owns the H.264/OpenH264 video encoder/decoder, Opus audio, P2–P4 input + VEmu keymap reader, in-memory VEmu crash/port guards, and the in-process True Netplay session & isolated guest runner. At startup it polls loaded modules (up to 2.5 s) for Folder Sync's `folder_sync_host_connect` export (ABI version 1):
  - **Paired mode:** registers its plain-C `emu_host_api::Plugin` table with Folder Sync and shares Folder Sync's Multivoid GNS hook, 8 KiB headroom pacing, DX11/ImGui F8 menu, and exact-file sync prompts.
  - **Standalone mode:** hooks stock Multivoid's `ISteamNetworkingSockets` directly, opens its own DX11/ImGui F8/F9 overlay (`%LOCALAPPDATA%\VotV\VEmuNetplay\keys.json`), and sends `{"op":"caps","sync":false}` on `Kind::Emu` so paired Folder Sync peers skip file sync cleanly.
- `Scripts/main.lua`: game-side UE4SS Lua script communicating via `%LOCALAPPDATA%\VotV\VEmuNetplay\emu-{in,out}.jsonl`. Tracks running consoles, manages TV `TextureRenderTarget2D` materials (with SmartTV+ `VEmu.AVInput` tagging), and handles cartridge reload for True Netplay.
- `netplay/bsnes2014_balanced_libretro.dll`: small wrapper core (not an emulator). VEmu loads it in place of your real core and it passes everything on to that core, noting each frame's buttons. For other cores, True Netplay copies it under that core's name (for example `fceumm_libretro.dll`) on first use so VEmu keeps per-core settings.

Nothing in VEmu's, Multivoid's or Folder Sync's folders is modified. In paired mode, logs go to `%LOCALAPPDATA%\VotV\FolderSync\addon.log` (`Paired with VotV Folder Sync`); in standalone mode, logs go to `%LOCALAPPDATA%\VotV\VEmuNetplay\netplay.log` (`VotV True Netplay 0.2.0 starting in standalone mode`).

## Evidence

- **0.2.0 test 1:** 11/11 `netplay-test connect` checks on `dlls/main.dll`; live two-game standalone lab run (17/17 PASS, 3,003 frames, 50/50 state checks equal, 0 repairs, ~48–50 TV paints/s); paired lab run with Folder Sync 0.6.0 (3,001 frames, 50/50 checks equal, 0 repairs, exact-ROM sync prompt across ABI); mixed paired-host ↔ standalone-client cross-play (2,844 frames, 47/47 checks equal, 0 repairs); and duplicate-mod guard verification with VEmu MP Video Streaming installed alongside True Netplay.
- Earlier runs (before the 0.2.0 standalone split): one hour of true netplay between a Windows PC and a Steam Deck with 3,194 once-a-second comparisons equal, 0 repairs, 0 sound gaps; N64 (`parallel_n64`) and NES (`fceumm`) in-game lab runs; SmartTV+ 1.1.0 compatibility; three players at once; and saving/loading a VotV game with true netplay active. Full history is in `CHANGELOG.md`.
