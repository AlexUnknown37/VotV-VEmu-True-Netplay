# VotV True Netplay — 0.1.0 test 1

An add-on for **VotV Folder Sync 0.5.0 test 2**. With the **VEmu** mod, a friend who plays along at your console runs the game **on their own PC** and only the button presses travel. The picture is sharp and smooth (60 pictures a second instead of about 25) and a slow connection is enough (a few KB/s instead of 450 kbit/s).

This mod does nothing by itself. Folder Sync finds it, loads it and shows its two switches in the F8 menu. Without it Folder Sync still shows a friend's console game on your TV as a live video and lets you play along through that video.

For **VotV 0.9.0n**, **DirectX 11**, **VEmu 1.1.1**. It is an early test build.

## Which games

Any console game whose VEmu core can save the game's state and draws without the graphics card. These cores were tested:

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

Other cores are tried: if the two games ever differ three times, everyone goes back to the video. With a core that does not work, the F8 menu says why and the game is shared as video.

## What you need

- **VotV Folder Sync 0.5.0 test 2**, installed and working. Both mods must come from the same release: if one is newer, Folder Sync writes "update both mods" to its log and plays through the video.
- **VEmu 1.1.1** with the core for the game's system. VEmu 0.9.9 worked with earlier builds and was not tested again.
- **The same core file** on both PCs: the same build, in VEmu's `cores` folder under the same name. Get it from the same place (the libretro buildbot, or let Folder Sync's Emulation option copy the host's). A different build is refused and that player stays on the video.
- **The same game file** on both PCs. Folder Sync's ROM offer can send it.
- **The same BIOS files**, for a system whose core reads one (not tested).
- Only the players who want true netplay need this mod. A player without it watches and plays through the video as before, also in a game whose owner has it.

## How to use it

- **The console's owner** ticks **True netplay** in F8. The game is loaded again once (about 8 seconds; players holding a controller press F9 again) and goes on where it was. For that, VEmu saves a state into a free state slot (9 down to 3, one that holds no state of yours for this game), loads it back and the file is deleted; if all seven are taken, the game starts from the beginning.
- **A player who takes a controller** with F9 and has this mod, the same game file and the same core switches to their own emulator by itself. Joining copies the owner's running game over, with its save memory, packed (under 0.5 MB for most systems, a few seconds, during which the TV stands still; N64 longer, see Limits). Leaving the controller returns to the video.
- **Both ways stay.** Untick **Run the game on my own PC when I play along** in F8 to keep playing through the video.
- The two games are compared once a second. If they ever differ, the owner's game is copied over again; after three differences that player goes back to the video. The same happens when nothing arrives from the owner's game for 30 seconds.
- **Saving and loading your VotV game** works as without the mod: VEmu 1.x puts the console's game back where it was, on VEmu's own core, and the save never names a file of this mod. If true netplay is still ticked, the game is loaded again through it ten seconds later. The tick is not remembered when you quit the game.
- **Rewind and quick save.** While another player runs your game on their own PC, VEmu's rewind goes back in steps of one second and a quick save can be up to one second old. During a rewind the other player's picture stands still, and it catches up a few seconds after you let go. After a rewind held for about 25 seconds or longer the other player is put back on the video and takes the controller again with F9. This was not tried by hand.

## Limits

- Players 1 to 4, analog sticks included. A guest's sticks travel only with Folder Sync 0.5.0 test 2 from this build on; an older Folder Sync sends a guest's twelve SNES buttons only, so on the N64 that guest could neither steer nor press Z.
- Turbo buttons that the core itself offers (for example mGBA's and FCEUmm's "Turbo A") do nothing while true netplay is ticked: their timing is not part of the game's saved state, so two PCs would press them at different moments.
- **N64:** joining copies about 1.5 MB packed (16.8 MB unpacked), so it takes longer than for the other systems: 15 to 25 seconds in the test without the game, a few seconds between two games on one PC, with up to three short gaps in the guest's sound while it catches up. The owner's game pauses for about a tenth of a second each time a player joins, after a load or a reset, and after a repair, while the core is started afresh on every PC (its software renderer keeps something no saved state holds).
- While true netplay is ticked, the core runs with its own default options on every PC (`parallel_n64`: with its software renderer, angrylion). Options you changed for that core in VEmu count again once you untick it and start the game again (unticking alone leaves the running game on the netplay core).
- The owner's presses are instant. A guest's press shows after one trip to the owner and back, on both screens at the same moment.
- The two F8 switches are not remembered after a restart.
- VEmu's "Resume delay" setting above about 8 seconds: with true netplay ticked, a game loaded from a VotV save then starts from the beginning.

## How it works

The mod holds two files in its `netplay` folder:

- `true-netplay.dll`: the rules of a netplay game and the emulator a guest's PC runs. The mod loader does not start it; Folder Sync loads it. It borrows Folder Sync's connection, TV picture and sound output.
- `bsnes2014_balanced_libretro.dll`: a small core file. It is not an emulator. VEmu loads it in place of your real core and it passes everything on to that core, noting each frame's buttons. For a game on another core the mod makes a copy of it in the same folder, named after that core (for example `fceumm_libretro.dll`), the first time: VEmu finds a core's settings by its file name.

Nothing in VEmu's, Multivoid's or Folder Sync's folders is changed.

## Install

Close VotV first.

**Gale:** in your Voices of the Void profile, use the local mod/ZIP import option and select this ZIP. Keep VotV Folder Sync, VEmu, unreal-shimloader and Multivoid enabled.

**Manual:** create `VotV-TrueNetplay` in the same mod folder that holds Folder Sync's folder (in a Gale profile that is `shimloader/mod`). Extract this ZIP somewhere else and copy what is inside its `mod` folder into `VotV-TrueNetplay`, so the result is `VotV-TrueNetplay/netplay/true-netplay.dll` and `VotV-TrueNetplay/netplay/bsnes2014_balanced_libretro.dll`. The folder's name does not matter; it must sit beside Folder Sync's folder, not inside it.

Start the game. Folder Sync's log (`%LOCALAPPDATA%\VotV\FolderSync\addon.log`) says `True netplay mod loaded from ...` when it found this mod, and `True netplay mod not installed` when it did not. Lines of a netplay game start with `netplay:` in the same log.

To uninstall: close VotV and remove this mod's folder. Folder Sync goes on without it.

## Evidence

Before this mod was split from Folder Sync, the same code ran: one hour of true netplay between a Windows PC and a Steam Deck with 3194 once-a-second comparisons equal, no repairs and no sound gaps; three players at once; and saving and loading a VotV game with true netplay on. Those runs are described in Folder Sync's change list. What was run again after the split is in this mod's change list.

## Credits

Built with AI assistance (Anthropic Claude). Uses miniz, nlohmann/json and the libretro interface header; see `licenses/`. No game files, emulator cores or ROMs are included.
