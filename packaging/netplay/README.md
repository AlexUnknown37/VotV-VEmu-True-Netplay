# VotV True Netplay 0.1.0 test 3 (beta)

An add-on for **VotV Folder Sync 0.5.0 test 4**. When you play along at a friend's VEmu console and have the same game, the game runs **on your own PC** and only the button presses travel. The picture is sharp and smooth (60 pictures a second instead of about 25), and a slow connection is enough.

Without this mod, Folder Sync still lets you watch a friend's console game and play along through a live video. Players with and without this mod can share one console.

## You need

- **VotV Folder Sync 0.5.0 test 4**, installed and working. Both mods must come from the same release (interface version 3).
- **VEmu 1.1.1** with the core for the game's console.
- **The same game file, core file, and any BIOS/system files the owner uses** for that core. If anything is missing or differs, Folder Sync asks you in F8 to sync the exact file(s) (with backups if replacing) and retries once finished. Advanced users who know their files differ can tick **Force join: ignore file checks** in F8.
- Only the players who want true netplay need this mod.

## Which consoles

| Console | Core | |
|---|---|---|
| SNES | `bsnes2014_balanced` | works |
| NES | `fceumm` | works |
| Nintendo 64 | `parallel_n64` | works |
| Game Boy, Game Boy Color, Game Boy Advance | `mgba` | works (not yet tried in the game) |
| PC Engine | `mednafen_pce_fast` | works (not yet tried in the game) |
| Game Boy, Game Boy Color | `gambatte` | doesn't work: played through the video |
| Nintendo 64 | `mupen64plus_next` | doesn't work: use `parallel_n64` |

Other cores are tried. If one doesn't work, F8 says why and everyone plays through the video.

## Install

Install Folder Sync first, and close the game.

- **Gale or r2modman:** import this ZIP as a local mod. Keep Folder Sync, VEmu, unreal-shimloader and Multivoid turned on.
- **By hand:** make a folder named `VotV-TrueNetplay` next to Folder Sync's folder (in Gale: `shimloader/mod`), not inside it, and copy everything from this ZIP's `mod` folder into it. You should end up with `VotV-TrueNetplay/netplay/true-netplay.dll` and `VotV-TrueNetplay/netplay/bsnes2014_balanced_libretro.dll`.

To check that it loaded: Folder Sync's log (`%LOCALAPPDATA%\VotV\FolderSync\addon.log`) says `True netplay mod loaded`.

## How to use it

- **The console's owner** ticks **True netplay** in F8. The game reloads once (about 8 seconds) and carries on where it was. Anyone holding a controller presses F9 again.
- **Other players** press **F9** at the TV as usual. With the same game and core, your PC takes over running the game by itself: a few seconds, or 15 to 25 seconds for the N64. Give the controller back and you are on the video again.
- To keep playing through the video instead, untick **Run the game on my own PC when I play along** in F8.
- If the two games ever get out of step, the owner's game is copied over again. If it keeps happening, that player goes back to the video.

**Controls** are the same as in Folder Sync: you play with your own VEmu controls for that console, and pick your gamepad in F8 > Keys.

## Good to know

- While true netplay is on, the core uses its default settings on every PC (the N64 runs in software). Your own VEmu settings for that core come back when you untick it and start the game again.
- Turbo buttons built into a core do nothing during true netplay.
- With another player in your game, VEmu's rewind goes back in one-second steps.
- The F8 switches are off again after you quit the game.
- A guest's analog sticks need Folder Sync 0.5.0 test 2 or newer on the guest's PC.

## Uninstall

Close the game and remove this mod's folder. Folder Sync carries on without it.

What changed in each version: `CHANGELOG.md`.

## Credits

Built with AI assistance (Anthropic Claude). Uses miniz, nlohmann/json and the libretro interface header; see `licenses/`. No game files, emulator cores or ROMs are included.
