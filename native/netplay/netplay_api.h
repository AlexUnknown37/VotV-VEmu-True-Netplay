// The line between Folder Sync and the true netplay mod (mod.cpp, built as true-netplay.dll). Folder Sync looks for
// that file in the other mods' folders and loads it; without it there is no true netplay and nothing else changes.
// Each DLL carries its own C++ runtime, so only plain C types cross: no std::string, no exception, nothing
// allocated on one side and freed on the other.
#pragma once
#include <cstddef>
#include <cstdint>

namespace netplay_api {
constexpr int Version = 3;                         // both mods must be built for the same one
constexpr wchar_t ModFile[] = L"true-netplay.dll"; // in <the netplay mod's folder>\netplay, beside the wrapper core
// What a guest must have to run the owner's game itself: the game file and the core by SHA-256 (hex text), the
// game file's size, the core's file name in VEmu's cores folder ("fceumm_libretro.dll"), any firmware/BIOS files
// present on the owner for this core ("relPath=sha256\n..."), and the owner's bare ROM filename (for advanced
// force-join fallback). An empty rom: no offer.
struct Offer { char rom[65], core[65]; uint64_t size; char coreFile[65]; char bios[2048]; char romName[128]; };

struct Host { // Folder Sync's part. Any thread unless said; none of them throws.
    void (*log)(const char* text);
    size_t (*emulation)(wchar_t* out, size_t count);  // VEmu's data folder: its length, 0 when it does not fit
    bool (*hash)(const wchar_t* file, char* out);     // SHA-256 of a file as 64 hex characters and a 0
    bool (*ownerWanted)();                            // the "True netplay" box of the F8 menu
    void (*toLua)(const char* json);                  // a line for Folder Sync's game script
    void (*show)(int owner, const uint8_t* bgra, int width, int height); // a picture for the TV showing that player's game
    int (*painted)();                                 // pictures put on that TV so far
    void (*sound)(const int16_t* stereo, size_t frames, double rate);    // the game's sound; one thread at a time
    void (*soundEnd)();                               // that thread: the game here ended
    void (*soundStats)(int* waitingMs, int* gaps);
    bool (*toGuest)(int slot, const uint8_t* message, size_t size);      // inside Mod::tick only
    bool (*toOwner)(const uint8_t* message, size_t size);                // inside Mod::tick only
    // Ask Folder Sync to prompt the user to sync an exact file ("core", "bios", or "rom") from `owner`.
    void (*needSync)(int owner, const char* kind, const char* pathHint, const char* hash, uint64_t size);
    void (*clearNeeds)(); // no longer waiting on exact files (left seat, started, or session ended)
    bool (*ignoreChecks)(); // Advanced User toggle: skip core/BIOS/ROM hash checks and match ROM by name if needed
};
struct Mod { // the netplay mod's part. Folder Sync's network thread only, but for showing and line; none throws.
    void (*console)(const char* rom, const char* core); // what my console runs now (empty: nothing)
    bool (*mine)(Offer* out);                           // true while my console runs ready for netplay
    void (*guest)(int slot, bool on);                   // that player runs my game on their own emulator
    void (*reset)();                                    // the session ended: nobody does
    void (*play)(int owner, const Offer* offer);        // run that player's game here (owner -1: stop)
    bool (*live)();                                     // my own emulator has that game loaded
    bool (*showing)();                                  // any thread: ... and shows it
    bool (*busy)();
    void (*fromGuest)(int slot, const uint8_t* message, size_t size);
    void (*fromOwner)(const uint8_t* message, size_t size);
    void (*tick)();
    size_t (*line)(bool mine, char* out, size_t count); // any thread: a status line for the F8 menu, cut to fit
    void (*retry)();                                    // exact files were synced: try starting again
};
// The DLL's one export, "netplay_connect". It returns its own Version and fills `mod` only when that equals
// `version`. `host` must stay valid for the rest of the process.
using Connect = int (*)(int version, const Host* host, Mod* mod);
}
