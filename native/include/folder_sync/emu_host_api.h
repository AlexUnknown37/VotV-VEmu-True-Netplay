// Shared plain-C ABI between VotV Folder Sync (host) and VotV True Netplay (plugin) when both mods are installed.
// When Folder Sync is present, True Netplay discovers Folder Sync's `folder_sync_host_connect` export in-process and
// plugs into its single Multivoid GNS hook, single DX11/ImGui F8 menu, shared 8 KB bandwidth budget, and exact-file
// sync prompts. When Folder Sync is NOT present, True Netplay runs completely standalone with its own GNS hook and UI.
// Each DLL carries its own C++ runtime, so only plain C types cross this boundary: no std::string, no exceptions, no
// cross-DLL heap frees, and no cross-DLL ImGui calls.
#pragma once
#include <cstddef>
#include <cstdint>

namespace emu_host_api {
constexpr int Version = 1;
constexpr const char* ConnectExport = "folder_sync_host_connect";

enum UiAction : int {
    UiSetMineJoin = 1,     // arg: 0/1
    UiSetOwnerWanted = 2,  // arg: 0/1
    UiSetSeatAsk = 3,      // arg: +1 (join) / -1 (leave)
    UiSetUseLocal = 4,     // arg: 0/1
    UiSetIgnoreChecks = 5, // arg: 0/1
};

struct UiPeer {
    int active;        // 1 if peer has a console on
    int subscribed;    // 1 if local player is watching this TV
    int missingTv;     // 1 if console's TV is not in local world (e.g. unkeyed SmartTV+ prop)
    int hasTv;         // 1 if console is bound to a TV
    int join;          // 1 if owner allows P2..P4
    int port;          // 0 if not seated, else 1..3 (display as port + 1 => Player 2..4)
    int gotPictures;
    int netOffered;    // 1 if owner offers True Netplay
    int useLocal;      // 1 if local guest wants True Netplay
    int ignoreChecks;  // 1 if Advanced force-join toggle is enabled
    int padInUse;      // -1 if none/keyboard, else 0..3
    char system[32];
    char controlsFrom[128];
    char guestLine[512];
};

struct UiState {
    int any;
    int videoOnly;         // 1 when running VEmu MP Video Streaming (no True Netplay local execution)
    int duplicateVideoMod; // 1 when True Netplay detected VEmu MP Video Streaming also installed and skipped it
    int layoutBad;
    int noCodec;
    int usedOpenH264;
    int mineOn;
    int mineNeed;
    int sentPictures;
    int sentKbit;
    int mineJoin;
    int ownerWanted;
    char ownerLine[512];
    int seats[3]; // -1 or peer slot 0..3
    UiPeer peers[4];
};

// Folder Sync's part (implemented by Folder Sync when paired). None throws.
struct Host {
    void (*log)(const char* text);
    size_t (*stateDir)(wchar_t* out, size_t count);     // Folder Sync data dir (also checked for openh264 DLL)
    size_t (*emulationDir)(wchar_t* out, size_t count); // VEmu user data dir from Folder Sync settings
    bool (*hash)(const wchar_t* file, char* out65);     // SHA-256 hex (64 chars + NUL)
    bool (*send)(int slot, bool live, const uint8_t* data, size_t size, bool reliable); // network thread only
    int (*pending)(int slot);                           // network thread only
    size_t (*linkStatus)(char* out, size_t count);
    int (*menuKey)();
    int (*seatKey)();
    int (*padChoice)();
    size_t (*keyName)(int combo, char* out, size_t count);
    bool (*keyHeld)(int combo, bool now);
    void (*playingRom)(const char* absolutePath);       // tells Folder Sync to offer the playing ROM
    void (*answerRom)(const char* hash, bool download); // lab selftest helper
    void (*needSync)(int owner, const char* kind, const char* pathHint, const char* hash, uint64_t size);
    void (*clearNeeds)();
};

// True Netplay's part (registered with Folder Sync when paired). None throws.
struct Plugin {
    void (*receive)(int slot, bool live, const uint8_t* data, size_t size); // network thread
    void (*tick)(bool host, const int* peers, int peerCount);               // network thread
    void (*present)(void* d3d11DeviceContext);                              // render thread
    size_t (*notice)(char* out, size_t count);
    bool (*seatKey)();                                                      // any thread (WndProc)
    bool (*padKey)(int vk);
    bool (*busy)();
    bool (*hasPendingVideo)(int slot);                                      // network thread
    bool (*fromLua)(const char* line);                                      // network thread (lab selftest forwarding)
    void (*rescanRoms)();                                                   // any thread (Synced Roms/... notification)
    void (*retryNetplay)();                                                 // any thread (Netplay sync ready)
    void (*uiState)(UiState* out);                                          // render thread (F8 menu)
    void (*uiAction)(int action, int arg);                                  // render thread (F8 menu)
};

using Connect = int (*)(int version, const Plugin* plugin, Host* host);
}
