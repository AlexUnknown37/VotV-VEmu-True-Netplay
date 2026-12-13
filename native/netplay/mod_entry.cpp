// Entry point for VotV True Netplay 0.2.0 (standalone UE4SS mod + automatic pairing with VotV Folder Sync).
#include "netplay_mod.h"
#include <windows.h>
#include <psapi.h>
#include <bcrypt.h>
#include "MinHook.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <fstream>
#include <mutex>
#include <thread>

namespace netplay_mod {
std::atomic<bool> enabled{false};
std::atomic<bool> paired{false};
std::atomic<bool> duplicateVideoMod{false};

namespace {
emu_host_api::Host hostApi{};
std::mutex logMutex, statusMutex;
std::string adapterStatus = "Waiting for stock Multivoid";

fs::path LocalAppData() {
    wchar_t buf[32768]{};
    const auto n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, 32768);
    return (n > 0 && n < 32768) ? fs::path(buf) : fs::current_path();
}
fs::path DetectVEmuDataDir() {
    fs::path result = LocalAppData() / "VEmu";
    wchar_t mods[32768]{};
    if (GetEnvironmentVariableW(L"SHIMLOADER_MOD_DIR", mods, 32768) > 0) {
        const auto dlls = fs::path(mods) / "Moddy-VEmu" / "dlls";
        wchar_t configured[32768]{}, expanded[32768]{};
        GetPrivateProfileStringW(L"Paths", L"user_data_dir", L"", configured, 32768, (dlls / "settings.ini").c_str());
        if (configured[0]) {
            const auto len = ExpandEnvironmentStringsW(configured, expanded, 32768);
            if (len > 0 && len <= 32768) {
                fs::path p(expanded);
                result = p.is_absolute() ? p : fs::absolute(dlls / p);
            }
        }
    }
    return result;
}
bool HasLink(const fs::path& input) {
    auto p = fs::absolute(input).lexically_normal();
    while (!p.empty()) {
        const auto attrs = GetFileAttributesW(p.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return true;
        auto parent = p.parent_path();
        if (parent == p) break;
        p = parent;
    }
    return false;
}
void CopyStr(char* out, size_t count, const std::string& text) {
    if (!out || !count) return;
    const size_t n = std::min(text.size(), count - 1);
    std::memcpy(out, text.data(), n);
    out[n] = 0;
}

// Plain-C plugin callbacks handed to Folder Sync when paired:
const emu_host_api::Plugin pluginTable{
    [](int slot, bool live, const uint8_t* data, size_t size) {
        try { if (data && size) emu::Receive(slot, live, {data, size}); } catch (...) {}
    },
    [](bool isHost, const int* peers, int peerCount) {
        try {
            std::vector<int> list;
            if (peers && peerCount > 0) list.assign(peers, peers + peerCount);
            emu::Tick(isHost, list);
        } catch (...) {}
    },
    [](void* ctx) {
        try { emu::Present(static_cast<ID3D11DeviceContext*>(ctx)); } catch (...) {}
    },
    [](char* out, size_t count) -> size_t {
        try {
            const std::string s = emu::Notice();
            CopyStr(out, count, s);
            return out && count ? std::min(s.size(), count - 1) : 0;
        } catch (...) { if (out && count) out[0] = 0; return 0; }
    },
    [] { try { return emu::SeatKey(); } catch (...) { return false; } },
    [](int vk) { try { return emu::PadKey(vk); } catch (...) { return false; } },
    [] { try { return emu::Busy(); } catch (...) { return false; } },
    [](int slot) { try { return emu::HasPendingVideo(slot); } catch (...) { return false; } },
    [](const char* line) { try { return line && emu::FromLua(line); } catch (...) { return false; } },
    [] { try { emu::RescanRoms(); } catch (...) {} },
    [] { try { emu::RetryNetplay(); } catch (...) {} },
    [](emu_host_api::UiState* out) {
        try { if (out) emu::FillUi(*out); } catch (...) {}
    },
    [](int action, int arg) {
        try { emu::HandleUiAction(static_cast<emu_host_api::UiAction>(action), arg); } catch (...) {}
    },
};

bool TryPairWithFolderSync() {
    HMODULE modules[2048]{}; DWORD needed = 0;
    if (!EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &needed)) return false;
    for (size_t i = 0; i < std::min<size_t>(needed / sizeof(HMODULE), std::size(modules)); ++i) {
        const auto fn = reinterpret_cast<emu_host_api::Connect>(GetProcAddress(modules[i], emu_host_api::ConnectExport));
        if (!fn) continue;
        emu_host_api::Host received{};
        const int theirs = fn(emu_host_api::Version, &pluginTable, &received);
        if (theirs == 0) continue; // Folder Sync DLL is disabled or has not started yet; keep polling
        if (theirs != emu_host_api::Version) {
            Log("VotV Folder Sync found, but its host interface is version " + std::to_string(theirs)
                + " (ours " + std::to_string(emu_host_api::Version) + "): update both mods; running standalone.");
            return false;
        }
        hostApi = received;
        paired.store(true);
        Log(kVideoOnly
            ? "VEmu MP Video Streaming paired with VotV Folder Sync: sharing its Multivoid link and F8 menu."
            : "Paired with VotV Folder Sync: sharing its Multivoid link, F8 menu, and exact-file sync.");
        if (!kVideoOnly && duplicateVideoMod.load()) {
            Log("Warning: VEmu MP Video Streaming is also installed and was skipped because VotV True Netplay already includes VEmu video streaming. You can disable or remove VEmu MP Video Streaming.");
        }
        return true;
    }
    return false;
}

#ifdef VOTV_VIDEO_ONLY
bool DetectTrueNetplay() {
    HMODULE modules[2048]{}; DWORD needed = 0;
    if (!EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &needed)) return false;
    for (size_t i = 0; i < std::min<size_t>(needed / sizeof(HMODULE), std::size(modules)); ++i) {
        using ActiveFn = int (*)();
        using WarnFn = void (*)();
        const auto activeFn = reinterpret_cast<ActiveFn>(GetProcAddress(modules[i], "votv_true_netplay_active"));
        if (activeFn) {
            if (activeFn() == 0) continue; // True Netplay DLL is mapped but disabled or not started yet
            if (const auto warnFn = reinterpret_cast<WarnFn>(GetProcAddress(modules[i], "votv_true_netplay_warn_duplicate"))) {
                warnFn();
            }
            bridge::ToLua(R"({"t":"emuDisable"})");
            Log("Warning: VotV True Netplay is already installed and includes VEmu video streaming. Standing down — you can disable or remove VEmu MP Video Streaming.");
            return true;
        }
        // Fallback for older True Netplay builds that exported netplay_connect without votv_true_netplay_active
        if (GetProcAddress(modules[i], "netplay_connect") && GetProcAddress(modules[i], "start_mod")) {
            bridge::ToLua(R"({"t":"emuDisable"})");
            Log("Warning: VotV True Netplay is already installed and includes VEmu video streaming. Standing down — you can disable or remove VEmu MP Video Streaming.");
            return true;
        }
    }
    return false;
}
#endif
}

std::string Utf8(const fs::path& path) { auto s = path.u8string(); return {s.begin(), s.end()}; }
fs::path Path(const std::string& text) { return fs::path(std::u8string(text.begin(), text.end())); }

fs::path StateDirectory() {
    wchar_t overridePath[32768]{};
    const wchar_t* envName = kVideoOnly ? L"VOTV_STREAM_DATA" : L"VOTV_NETPLAY_DATA";
    const auto count = GetEnvironmentVariableW(envName, overridePath, 32768);
    if (count > 0 && count < 32768) return fs::path(overridePath);
    return LocalAppData() / "VotV" / (kVideoOnly ? "VEmuVideoStream" : "VEmuNetplay");
}

fs::path FolderSyncDirectory() {
    if (paired.load() && hostApi.stateDir) {
        wchar_t buf[32768]{};
        const auto n = hostApi.stateDir(buf, 32768);
        if (n > 0 && n < 32768) return fs::path(std::wstring(buf, n));
    }
    wchar_t overridePath[32768]{};
    const auto count = GetEnvironmentVariableW(L"VOTV_FOLDER_SYNC_DATA", overridePath, 32768);
    if (count > 0 && count < 32768) return fs::path(overridePath);
    return LocalAppData() / "VotV" / "FolderSync";
}

fs::path EmulationDirectory() {
    if (paired.load() && hostApi.emulationDir) {
        wchar_t buf[32768]{};
        const auto n = hostApi.emulationDir(buf, 32768);
        if (n > 0 && n < 32768) return fs::path(std::wstring(buf, n));
    }
    return DetectVEmuDataDir();
}

std::string HashFile(const fs::path& path, bool allowLinks) {
    if (!allowLinks && HasLink(path)) throw std::runtime_error("Junctions and symlinks are not allowed");
    BCRYPT_ALG_HANDLE alg = nullptr; BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) throw std::runtime_error("Cannot initialize SHA-256");
    try {
        if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) < 0) throw std::runtime_error("Cannot create SHA-256");
        std::ifstream input(path, std::ios::binary);
        if (!input.is_open()) throw std::runtime_error("Cannot open file for hashing");
        std::array<char, 65536> buf{};
        while (input.read(buf.data(), buf.size()) || input.gcount())
            if (BCryptHashData(hash, reinterpret_cast<PUCHAR>(buf.data()), static_cast<ULONG>(input.gcount()), 0) < 0)
                throw std::runtime_error("Cannot hash file");
        if (!input.eof()) throw std::runtime_error("Cannot read file");
        std::array<unsigned char, 32> digest{};
        if (BCryptFinishHash(hash, digest.data(), 32, 0) < 0) throw std::runtime_error("Cannot finish SHA-256");
        BCryptDestroyHash(hash); BCryptCloseAlgorithmProvider(alg, 0);
        static constexpr char hex[] = "0123456789abcdef";
        std::string out; out.reserve(64);
        for (auto b : digest) { out += hex[b >> 4]; out += hex[b & 15]; }
        return out;
    } catch (...) {
        if (hash) BCryptDestroyHash(hash);
        if (alg) BCryptCloseAlgorithmProvider(alg, 0);
        throw;
    }
}

void Log(const std::string& message) {
    if (paired.load() && hostApi.log) { hostApi.log(message.c_str()); return; }
    std::lock_guard lock(logMutex);
    try {
        auto dir = StateDirectory();
        fs::create_directories(dir);
        std::ofstream output(dir / (kVideoOnly ? "stream.log" : "netplay.log"), std::ios::app);
        SYSTEMTIME now{}; GetLocalTime(&now);
        output << now.wHour << ':' << now.wMinute << ':' << now.wSecond << ' ' << message << '\n';
    } catch (...) { OutputDebugStringA(message.c_str()); }
}

void SetAdapterStatus(const std::string& message) {
    { std::lock_guard lock(statusMutex); if (adapterStatus == message) return; adapterStatus = message; }
    Log(message);
}
std::string AdapterStatus() { std::lock_guard lock(statusMutex); return adapterStatus; }

bool SendPacket(int slot, bool live, std::span<const uint8_t> body, bool reliable) {
    if (paired.load()) return hostApi.send && hostApi.send(slot, live, body.data(), body.size(), reliable);
    return standalone::Send(slot, live, body, reliable);
}
int PendingBytes(int slot) {
    if (paired.load()) return hostApi.pending ? hostApi.pending(slot) : 0;
    return standalone::Pending(slot);
}
std::string LinkStatus() {
    if (paired.load() && hostApi.linkStatus) {
        char buf[512]{};
        return std::string(buf, hostApi.linkStatus(buf, sizeof buf));
    }
    return standalone::LinkStatus();
}
void NotifyPlayingRom(const std::string& absPath) {
    if (paired.load() && hostApi.playingRom) hostApi.playingRom(absPath.c_str());
}
void NotifyAnswerRom(const std::string& hash, bool download) {
    if (paired.load() && hostApi.answerRom) hostApi.answerRom(hash.c_str(), download);
}
void RequestSync(int owner, const char* kind, const char* pathHint, const char* hash, uint64_t size) {
    if (paired.load() && hostApi.needSync) hostApi.needSync(owner, kind, pathHint, hash, size);
}
void ClearSyncNeeds() {
    if (paired.load() && hostApi.clearNeeds) hostApi.clearNeeds();
}

namespace keys {
extern std::atomic<int> standaloneMenu, standaloneSeat, standalonePad;
int Menu() { return paired.load() && hostApi.menuKey ? hostApi.menuKey() : standaloneMenu.load(); }
int Seat() { return paired.load() && hostApi.seatKey ? hostApi.seatKey() : standaloneSeat.load(); }
int Pad()  { return paired.load() && hostApi.padChoice ? hostApi.padChoice() : standalonePad.load(); }
bool Held(int combo, bool now) {
    if (paired.load() && hostApi.keyHeld) return hostApi.keyHeld(combo, now);
    const auto down = [now](int vk) { return ((now ? GetAsyncKeyState(vk) : GetKeyState(vk)) & 0x8000) != 0; };
    return (!(combo & Shift) || down(VK_SHIFT)) && (!(combo & Ctrl) || down(VK_CONTROL)) && (!(combo & Alt) || down(VK_MENU));
}
std::string Name(int combo) {
    if (paired.load() && hostApi.keyName) {
        char buf[64]{};
        return std::string(buf, hostApi.keyName(combo, buf, sizeof buf));
    }
    const int key = Key(combo);
    UINT scan = MapVirtualKeyW(static_cast<UINT>(key), MAPVK_VK_TO_VSC);
    switch (key) {
    case VK_INSERT: case VK_DELETE: case VK_HOME: case VK_END: case VK_PRIOR: case VK_NEXT:
    case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN: case VK_DIVIDE: case VK_NUMLOCK: scan |= 0x100;
    }
    std::string name = std::string(combo & Ctrl ? "Ctrl+" : "") + (combo & Shift ? "Shift+" : "") + (combo & Alt ? "Alt+" : "");
    wchar_t text[64]{};
    if (scan && GetKeyNameTextW(static_cast<LONG>(scan << 16), text, 64) > 0) return name + Utf8(fs::path(text));
    char number[16]; snprintf(number, sizeof number, "key 0x%02X", key);
    return name + number;
}
}

void Bootstrap() {
    try {
        bridge::Start();
#ifdef VOTV_VIDEO_ONLY
        // Always check for VotV True Netplay first (up to 1.5 s) so load order never lets the video-only mod
        // steal Folder Sync's pairing slot or install duplicate hooks when True Netplay is also installed.
        for (int tries = 0; tries < 6; ++tries) {
            if (DetectTrueNetplay()) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
        bool isPaired = false;
        for (int tries = 0; !isPaired && tries < 6; ++tries) {
            if (DetectTrueNetplay()) return;
            isPaired = TryPairWithFolderSync();
            if (!isPaired) std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
#else
        emu::InitNetplay();
        // Give UE4SS time to invoke start_mod() on all C++ mods (Folder Sync may load before or after us).
        // Check right away, then poll briefly up to 2.5 seconds before committing to standalone mode.
        bool isPaired = TryPairWithFolderSync();
        for (int tries = 0; !isPaired && tries < 10; ++tries) {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            isPaired = TryPairWithFolderSync();
        }
#endif

        if (isPaired) {
            // Paired mode: Folder Sync drives NetworkTick() and Present(); we only keep VEmu guarded on reload.
            int vemuTries = 60;
            for (;;) {
                if (enabled.load() && vemuTries > 0 && !GuardVEmu()) --vemuTries;
                std::this_thread::sleep_for(std::chrono::seconds(2));
            }
        }

        // Standalone mode: own keys, own Multivoid GNS hook, own DX11 overlay.
        keys::Load();
        Log((kVideoOnly ? std::string("VotV VEmu MP Video Streaming 0.1.0") : std::string("VotV True Netplay 0.2.0"))
            + " starting in standalone mode; " + keys::Name(keys::Menu()) + " opens settings");
        const auto mh = MH_Initialize();
        if (mh != MH_OK && mh != MH_ERROR_ALREADY_INITIALIZED) throw std::runtime_error("Cannot initialize hooks");
        bool network = false, overlay = false;
        int vemuTries = 60;
        auto nextProbe = std::chrono::steady_clock::now();
        for (;;) {
            if (enabled.load()) {
                const auto now = std::chrono::steady_clock::now();
                if (now >= nextProbe) {
                    if (vemuTries > 0 && !GuardVEmu()) --vemuTries;
                    if (!network) network = standalone::InstallNetwork();
                    if (!overlay) overlay = standalone::InstallOverlay();
                    nextProbe = now + std::chrono::seconds(2);
                }
            }
            bool active = false;
            try { active = network && standalone::NetworkTick(); }
            catch (const std::exception& ex) {
                static auto nextLog = std::chrono::steady_clock::now();
                if (auto now = std::chrono::steady_clock::now(); now >= nextLog) {
                    nextLog = now + std::chrono::seconds(10);
                    Log(std::string("True Netplay standalone network pass failed: ") + ex.what());
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(active ? 4 : 20));
        }
    } catch (const std::exception& ex) {
        SetAdapterStatus(std::string("VotV True Netplay initialization failed: ") + ex.what());
    }
}
}

extern "C" void folder_sync_noop();
extern "C" __declspec(dllexport) void* start_mod() {
    using namespace netplay_mod;
    static std::array<void*, 256> vtable = [] { std::array<void*, 256> table{}; table.fill(reinterpret_cast<void*>(&folder_sync_noop)); return table; }();
    static void* object = vtable.data();
    static std::once_flag once;
    enabled.store(true);
    std::call_once(once, [] {
        HMODULE own{};
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(&start_mod), &own);
        std::thread(Bootstrap).detach();
    });
    return &object;
}
extern "C" __declspec(dllexport) void uninstall_mod(void*) {
    netplay_mod::enabled.store(false);
}
#ifdef VOTV_VIDEO_ONLY
extern "C" __declspec(dllexport) int votv_video_stream_active() {
    return netplay_mod::enabled.load() ? 1 : 0;
}
#else
extern "C" __declspec(dllexport) int votv_true_netplay_active() {
    return netplay_mod::enabled.load() ? 1 : 0;
}
extern "C" __declspec(dllexport) void votv_true_netplay_warn_duplicate() {
    netplay_mod::duplicateVideoMod.store(true);
    netplay_mod::Log("Warning: VEmu MP Video Streaming is also installed and was skipped because VotV True Netplay already includes VEmu video streaming. You can disable or remove VEmu MP Video Streaming.");
}
#endif
