// True netplay: the memory shared by our mod (in the game) and our wrapper core (in VEmu's emulator process).
//
// VEmu's emulator process loads our wrapper instead of the real SNES core. The wrapper passes everything on to the
// real core, but decides when a frame runs and with which buttons:
//   owner  - the player whose console it is. Each frame's buttons are written here as a "line"; our mod sends the
//            lines to the other players.
//   guest  - runs a frame only when its line has arrived, so every PC runs the same frames with the same buttons.
// A guest starts from the owner's saved state. Every 60 frames both sides hash their state to notice a difference.
#pragma once
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>

namespace netplay {
constexpr uint32_t Magic = 0x32504E56; // "VNP2"
constexpr int64_t LineCount = 4096;    // about 68 s of frames
constexpr uint32_t StateMax = 24 * 1024 * 1024; // bsnes2014 states are 0.38 MB, parallel_n64's 16.8 MB
constexpr int64_t CheckEvery = 60, CheckCount = 64;
enum Role : int32_t { Off = 0, Owner = 1, Guest = 2 };

// One frame's controls: the buttons of players 1 to 4, and their analog sticks (left x, left y, right x, right y) in
// steps of 256. Every PC, the owner's too, gives the core these rounded values, so all see the same.
constexpr unsigned Ports = 4;
struct Line { uint16_t pad[Ports]; uint8_t epoch; uint8_t spare; int8_t stick[Ports][4]; };
struct Check { int64_t frame; uint64_t hash; uint32_t epoch; uint32_t spare; };

struct Block {
    uint32_t magic, size;
    // set by the mod. The role may change while a game runs (Off <-> Owner starts and ends a netplay game without a
    // reload); a guest's game is loaded as a guest.
    std::atomic<int32_t> role;
    wchar_t realCore[512];
    // Each game the wrapper loads takes the next number; the role counts for the newest only (wrapper).
    std::atomic<uint32_t> loads, current; // current: 0 when that game was unloaded
    // "epoch" goes up whenever the owner's game stops being a continuation of the frames before: a cartridge load,
    // a reset, the owner loading a saved state. A guest needs a state of the current epoch to go on.
    std::atomic<uint32_t> epoch; // owner: written by the wrapper. guest: the epoch of the state it loaded
    std::atomic<int64_t> head;   // lines [.., head) are valid. owner: the wrapper writes. guest: the mod writes
    std::atomic<int64_t> frame;  // the frame the real core runs next (wrapper)
    std::atomic<int64_t> checked; // checks written so far; check n is in checks[n % CheckCount] (wrapper)
    // one state at a time. owner: the mod sets stateAsk, the wrapper saves into `state` and counts stateDone.
    // guest: the mod fills `state`, sets stateAsk, the wrapper loads it, sets frame and head, counts stateDone.
    std::atomic<int32_t> stateAsk, stateDone;
    uint32_t stateEpoch, stateSize;
    int64_t stateFrame;
    // for the menu and the tests (wrapper)
    std::atomic<int64_t> runs, stalls, extra; // calls since the game was loaded; calls with no line to run; frames run to catch up
    std::atomic<int64_t> restores;            // saved states the frontend loaded into the real core, ever
    Line lines[LineCount];
    Check checks[CheckCount];
    uint8_t state[StateMax];
};

// One per game process. shortcut: one netplay console per PC at a time; name the block per console for more.
inline std::wstring BlockName(unsigned long gamePid) { return L"Local\\votv_netplay_" + std::to_wstring(gamePid); }

inline Block* CreateBlock(const std::wstring& name, HANDLE* handle = nullptr) { // the mod's side
    HANDLE map = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Block), name.c_str());
    if (!map) return nullptr;
    auto* block = static_cast<Block*>(MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Block)));
    if (!block) { CloseHandle(map); return nullptr; }
    if (handle) *handle = map;
    if (block->magic != Magic) { block->size = sizeof(Block); block->magic = Magic; } // new memory is zero
    return block;
}
inline Block* OpenBlock(const std::wstring& name) { // the wrapper's side
    HANDLE map = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name.c_str());
    if (!map) return nullptr;
    auto* block = static_cast<Block*>(MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Block)));
    CloseHandle(map); // the view keeps the memory
    if (block && (block->magic != Magic || block->size != sizeof(Block))) { UnmapViewOfFile(block); block = nullptr; }
    return block;
}
inline uint64_t HashBytes(const uint8_t* data, size_t size) { // FNV-1a over 8-byte words: only equality matters
    uint64_t hash = 14695981039346656037ull;
    size_t i = 0;
    for (; i + 8 <= size; i += 8) { uint64_t word; memcpy(&word, data + i, 8); hash = (hash ^ word) * 1099511628211ull; }
    for (; i < size; ++i) hash = (hash ^ data[i]) * 1099511628211ull;
    return hash;
}
// The core options every PC uses in a netplay game where the core's own default will not do; any other option is the
// core's default. The N64 core draws with the graphics card by default: angrylion draws on the processor, the same on
// every PC, and needs a low-level RSP; its highest sync level keeps the drawing threads from racing the game's own
// reads of its picture.
inline const char* NetplayOption(const char* key) {
    static const char* const forced[][2] = {
        {"mupen64plus-rdp-plugin", "angrylion"},
        {"mupen64plus-rsp-plugin", "cxd4"},
        {"mupen64plus-angrylion-sync", "High"},
        {"parallel-n64-gfxplugin", "angrylion"},
        {"parallel-n64-rspplugin", "cxd4"},
        {"parallel-n64-angrylion-sync", "High"},
    };
    for (const auto& option : forced) if (key && !strcmp(option[0], key)) return option[1];
    return nullptr;
}
// What two PCs compare: the game's work RAM when the core shows it, else its whole saved state. Some cores save more
// than the game: mGBA's sound timers come out different after a loaded state while the game is in step
// ("netplay-test replay"). Work RAM only: cores keep its size right (achievement tools read it), while mGBA gives a
// Game Boy game's video RAM the GBA's size, and reading that crashed. Save RAM stays out: not every core keeps it in
// its state, and the owner's comes from a save file the guest never reads.
inline uint64_t GameHash(void* (*memory)(unsigned), size_t (*memorySize)(unsigned), const void* state, size_t stateSize) {
    const auto* ram = static_cast<const uint8_t*>(memory(2 /* RETRO_MEMORY_SYSTEM_RAM */));
    const size_t ramSize = ram ? memorySize(2) : 0;
    if (ramSize) __try { return HashBytes(ram, ramSize); } __except (EXCEPTION_EXECUTE_HANDLER) {} // a wrong size: the state, not a crash
    return HashBytes(static_cast<const uint8_t*>(state), stateSize);
}
}
