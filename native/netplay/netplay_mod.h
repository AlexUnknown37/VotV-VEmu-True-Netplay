#pragma once
#include "folder_sync/emu_host_api.h"
#include "netplay_api.h"
#include <atomic>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <vector>

struct ID3D11DeviceContext;
namespace netplay_mod {
namespace fs = std::filesystem;

extern std::atomic<bool> enabled;
extern std::atomic<bool> paired;
extern std::atomic<bool> duplicateVideoMod;

#ifdef VOTV_VIDEO_ONLY
inline constexpr bool kVideoOnly = true;
#else
inline constexpr bool kVideoOnly = false;
#endif

fs::path StateDirectory();           // %LOCALAPPDATA%\VotV\VEmuNetplay (or VOTV_NETPLAY_DATA)
fs::path FolderSyncDirectory();      // paired Folder Sync state dir, or fallback %LOCALAPPDATA%\VotV\FolderSync
fs::path EmulationDirectory();       // VEmu user data dir (paired settings, or VEmu settings.ini / %LOCALAPPDATA%\VEmu)
std::string Utf8(const fs::path& path);
fs::path Path(const std::string& text);
std::string HashFile(const fs::path& path, bool allowLinks = false);

void Log(const std::string& message);
void SetAdapterStatus(const std::string& message);
std::string AdapterStatus();

// Host services (automatically route to paired Folder Sync OR standalone GNS/overlay):
bool SendPacket(int slot, bool live, std::span<const uint8_t> body, bool reliable);
int PendingBytes(int slot);
std::string LinkStatus();
void NotifyPlayingRom(const std::string& absPath);
void NotifyAnswerRom(const std::string& hash, bool download);
void RequestSync(int owner, const char* kind, const char* pathHint, const char* hash, uint64_t size);
void ClearSyncNeeds();

// Keys & gamepad choice (from Folder Sync in paired mode, or standalone keys.json):
namespace keys {
constexpr int Shift = 1 << 8, Ctrl = 2 << 8, Alt = 4 << 8;
inline int Key(int combo) { return combo & 0xFF; }
int Menu();
int Seat();
int Pad();
bool Held(int combo, bool now);
std::string Name(int combo);
void Load(); // standalone only
void Draw(); // standalone only
}

// Standalone JSONL bridge to VotV-TrueNetplay/Scripts/main.lua:
namespace bridge {
void Start();
void ToLua(const std::string& line);
std::vector<std::string> TakeLua();
}

// VEmu memory guards (vemu_guard.cpp):
bool GuardVEmu();
void GuestPorts(bool guests);

// Standalone Multivoid GNS & DX11 overlay (used ONLY when not paired with Folder Sync):
namespace standalone {
bool InstallNetwork();
bool NetworkTick();
bool Send(int slot, bool live, std::span<const uint8_t> body, bool reliable);
int Pending(int slot);
std::string LinkStatus();
bool InstallOverlay();
}

// Core VEmu streaming + P2-P4 + True Netplay controller (emu_core.cpp):
namespace emu {
struct Offer {
    std::string rom, core; uint64_t size = 0; std::string coreFile, bios, romName;
    bool operator==(const Offer&) const = default;
    explicit operator bool() const { return !rom.empty(); }
};
extern std::atomic<bool> ownerWanted, useLocal, ignoreChecks;
void InitNetplay();
void RetryNetplay();
void RescanRoms();
bool FromLua(const std::string& line);
void Receive(int slot, bool live, std::span<const uint8_t> body);
void Tick(bool host, const std::vector<int>& peers);
void Present(::ID3D11DeviceContext* context);
std::string Notice();
bool SeatKey();
bool PadKey(int key);
bool Busy();
bool HasPendingVideo(int slot = -1);
void ShowLocal(int owner, const uint8_t* bgra, int width, int height);
float Volume();
int Painted();
void FillUi(emu_host_api::UiState& out);
void HandleUiAction(emu_host_api::UiAction action, int arg);
}
}
