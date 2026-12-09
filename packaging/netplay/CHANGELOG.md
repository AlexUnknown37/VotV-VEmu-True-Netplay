# Changes

## 0.1.0 — test 1

The first build of true netplay as a mod of its own. Until now it was part of VotV Folder Sync 0.5.0 test 2 (never released); how it came to be and what was tested then is in that mod's change list.

- **Split from Folder Sync.** This mod holds the rules of a netplay game, the emulator a guest's PC runs and the small core file VEmu loads in place of the SNES core. Folder Sync keeps the connection, the TV's picture, the sound output and the game script, and lends them to this mod.
- **Folder Sync finds this mod by itself.** It looks through the mod folders beside its own for `netplay\true-netplay.dll`, whatever the folder is called, and loads it. The mod loader does not start this mod.
- **The two mods check each other.** They must come from the same release. If they do not, Folder Sync writes "update both mods" to its log and everyone plays through the video.
- **Players with and without this mod can play together.** A guest without it stays on the video in a game whose owner has true netplay on, and the owner's game does not count that guest as a netplay player.
- **Tested after the split**, two real stock-b292 games on one PC with VEmu 1.1.1:
  - Both games with this mod: 15 of 15 checks. Each Folder Sync found and loaded the mod; the owner's game came up through the core file and went on where it was; the guest's own emulator took the game over; 80 once-a-second comparisons equal, no repairs, no sound gaps, 577 pictures in 10 seconds on the guest's TV; the guest's button reached the owner's game; leaving the controller returned to the video; without the game file the guest stayed on the video.
  - The guest without this mod: 8 of 8 checks. No emulator started on the guest's PC, the owner did not count it as a netplay player, the video went on at 29 pictures a second, and the guest's button reached the owner's VEmu as player 2.
  - Without a game: the DLL refuses another version of the line, and an idle mod answers every call (6 of 6).
- **Fixed after a code review.** None of these was seen in play:
  - If the look through VEmu's saves folder stopped half-way, slot 9 could count as free and a state of the player's there be overwritten. A slot now counts as free only when the whole folder was looked through.
  - A piece of the owner's saved state that does not belong to the state being received is refused and the state asked for again. Before, a stray piece could hand the core an empty state.
  - Quitting the game while the guest's own emulator ran could hang on exit, waiting for the emulator's thread while Windows unloads the mod.
  - Run again with these fixes and Folder Sync's: the owner's game came up through the core file and went on where it was, the guest's own emulator took over with 80 comparisons equal, no repairs and no sound gaps, leaving the controller went back to the video, and a guest without the game file stayed on the video with its button reaching the owner. No crash reports.
  - Not run again after the split: a Steam Deck, three players, the one-hour run, saving and loading a VotV game with true netplay on. An install through a mod manager has not been tried.
