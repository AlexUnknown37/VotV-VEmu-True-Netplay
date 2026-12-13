// True netplay for the game consoles: every player's PC runs the game itself, and only the buttons travel.
// The owner's console runs our wrapper core inside VEmu (native/netplay/wrapper.cpp), which writes down each
// frame's buttons. A guest's game runs in this process (native/netplay/runner.h) and is shown through the same TV
// texture as the video way. session.h holds the rules; this file gives them Folder Sync's network and the game's files.
// Any core VEmu runs that saves states and draws without the graphics card: the wrapper is shipped once and copied
// under each core's file name the first time that core is used (Unfit and WrapperFor below).
//
// This is the true netplay mod's own DLL (true-netplay.dll). It is not started by the mod loader: Folder Sync finds
// it in this mod's folder, loads it and talks to it through netplay_api.h, which is all the two share.
//
// Threads: everything runs on Folder Sync's network thread, except the runner's callbacks (its own thread) and the
// status lines the F8 menu reads.
#include "netplay_api.h"
#include "session.h"
#include "runner.h"
#include "rom.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

// A namespace with a name: Guest and Line here must come before the rules' own in ::netplay.
namespace truenet {
namespace fs = std::filesystem;
using namespace ::netplay;
using Clock = std::chrono::steady_clock;
constexpr char coreName[] = "bsnes2014_balanced_libretro.dll"; // the name the wrapper is shipped under

const netplay_api::Host* sync = nullptr; // Folder Sync's part, set once by netplay_connect
struct Offer {
    std::string rom, core; uint64_t size = 0; std::string coreFile, bios, romName;
    bool operator==(const Offer&) const = default;
    explicit operator bool() const { return !rom.empty(); }
};
void Log(const std::string& text) { sync->log(text.c_str()); }
std::string Utf8(const fs::path& path) { auto s = path.u8string(); return {s.begin(), s.end()}; }
fs::path Path(const std::string& value) { return fs::path(std::u8string(value.begin(), value.end())); }
std::string Hash(const fs::path& file) {
    char text[65]{};
    if (!sync->hash(file.c_str(), text)) throw std::runtime_error("the file cannot be read: " + Utf8(file.filename()));
    return text;
}

fs::path wrapperFile;                 // <this mod's folder>\netplay\<coreName>, beside this DLL: the shipped wrapper
Block* ownerBlock = nullptr;          // for the wrapper in VEmu's emulator process (my console)
Block* guestBlock = nullptr;          // for the wrapper in this process (another player's game, run here)
std::mutex statusMutex;
std::string ownerLine, guestLine;     // for the F8 menu

// ---- my console
std::string myRom, myCore;            // what it runs, as the game script reports it
bool wrapped = false;                 // ... through our wrapper
std::string unfit;                    // why its core cannot run a netplay game, or empty
Offer offer;                          // what a guest must have, filled while wrapped
std::string asked; Clock::time_point askedAt{}, ownerLogged{};
Clock::time_point gameAt{};           // when my console's game last changed
std::unique_ptr<OwnerSide> owner;
uint8_t guests = 0;                   // a bit for each slot that runs my game on its own emulator
// Loading the cartridge again starts the game from power-on. So that it goes on where it was, VEmu saves a state
// into one of its ten slots before the reload and loads it after. The slot is one that holds no state of the
// player's for this game, and the file is deleted afterwards.
int keepSlot = -1;                    // the slot in use for that, or -1
std::wstring keepName;                // the game file's name without its ending: VEmu names the state after it
bool keepSent = false;                // VEmu was asked to load the state
int64_t keepRestores = 0;             // the wrapper's count of loaded states when it was first asked
Clock::time_point keepAt{}, keepTold{}; // when the save, then the load, was asked for; and the load, last
fs::file_time_type keepSince{};       // files written from here on are ours

// ---- another player's game, run here
enum Phase { Idle, Loading, Running };
Phase phase = Idle;
int playing = -1; Offer playOffer;
Offer gaveUp;                         // netplay did not work for this game: the video way until the seat is left
std::unique_ptr<GuestSide> guest;
Runner& runner = *new Runner; // never destroyed: a static's destructor would join its thread under the loader lock at exit
Clock::time_point alive{}, logged{};
int64_t aliveFrame = 0;               // the frame my own emulator was at when `alive` was last set
int paintedAt = 0;                    // emu::Painted() at the last log line
std::atomic<bool> showing{false};     // the game here has the owner's state: its pictures go to the TV

void Say(std::string& line, const std::string& text) { std::lock_guard lock(statusMutex); line = text; }
void SetCore(Block* block, const fs::path& file) { wcsncpy_s(block->realCore, file.wstring().c_str(), _TRUNCATE); }
fs::path Emulation() { // VEmu's data folder
    static wchar_t text[32768]; // network thread only
    return fs::path(std::wstring(text, sync->emulation(text, 32768)));
}
std::string Lower(std::string text) { for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); return text; }

// A core's plain file name, as it sits in VEmu's cores folder. Also from another player: no folder, no "..".
bool CoreFile(const std::string& name) {
    return name.size() > 13 && name.size() <= 64 && Lower(name).ends_with("_libretro.dll") && name.find("..") == std::string::npos
        && std::all_of(name.begin(), name.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == '.'; });
}
// libretro's description of a core (<name>.info): the player's own in VEmu's cores\info, else the one VEmu ships in
// its mod folder (<mods>\<VEmu's folder>\dlls\cores\info), found the way Folder Sync finds this mod. Empty: none.
std::string Info(const fs::path& core) {
    const fs::path name = core.stem().wstring() + L".info";
    std::vector<fs::path> places{Emulation() / "cores" / "info" / name};
    std::error_code failed;
    const fs::path mods = wrapperFile.parent_path().parent_path().parent_path();
    for (fs::directory_iterator it(mods, fs::directory_options::skip_permission_denied, failed), end; !failed && it != end; it.increment(failed))
        places.push_back(it->path() / "dlls" / "cores" / "info" / name);
    for (const auto& place : places) {
        std::ifstream in(place, std::ios::binary);
        if (in) return std::string(std::istreambuf_iterator<char>(in), {});
    }
    return {};
}
std::string InfoRaw(const std::string& info, const std::string& key) { // key = "value" (or unquoted int)
    for (size_t at = 0; at < info.size();) {
        const size_t end = std::min(info.find('\n', at), info.size());
        std::string line = info.substr(at, end - at);
        at = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
        if (!line.starts_with(key)) continue;
        const size_t eq = line.find_first_not_of(" \t", key.size());
        if (eq == std::string::npos || line[eq] != '=') continue;
        const size_t val = line.find_first_not_of(" \t", eq + 1);
        if (val == std::string::npos) return {};
        if (line[val] == '"') {
            const size_t close = line.rfind('"');
            return close > val ? line.substr(val + 1, close - val - 1) : std::string();
        }
        return line.substr(val);
    }
    return {};
}
std::string InfoValue(const std::string& info, const std::string& key) { return Lower(InfoRaw(info, key)); }
bool Hex64(const std::string& s) { return s.size() == 64 && s.find_first_not_of("0123456789abcdef") == std::string::npos; }
bool SafeRelPath(const std::string& rel) {
    if (rel.empty() || rel.size() > 128 || rel.front() == '/' || rel.back() == '/' || rel.find('\\') != std::string::npos) return false;
    size_t start = 0;
    do {
        const size_t end = rel.find('/', start);
        const auto part = rel.substr(start, end == std::string::npos ? end : end - start);
        if (part.empty() || part == "." || part == ".." || part.back() == '.' || part.back() == ' ') return false;
        if (part.find_first_of("<>:\"|?*\\") != std::string::npos) return false;
        for (unsigned char c : part) if (c < 32) return false;
        if (end == std::string::npos) break;
        start = end + 1;
    } while (true);
    return true;
}
std::vector<std::string> FirmwarePaths(const std::string& info) {
    std::vector<std::string> out;
    const std::string countText = InfoRaw(info, "firmware_count");
    int count = 0;
    try { count = countText.empty() ? 0 : std::clamp(std::stoi(countText), 0, 64); } catch (...) { count = 0; }
    for (int i = 0; i < count; ++i) {
        std::string rel = InfoRaw(info, "firmware" + std::to_string(i) + "_path");
        std::replace(rel.begin(), rel.end(), '\\', '/');
        if (!SafeRelPath(rel)) continue;
        const std::string low = Lower(rel);
        if (std::any_of(out.begin(), out.end(), [&](const std::string& s) { return Lower(s) == low; })) continue;
        out.push_back(std::move(rel));
    }
    return out;
}
std::string BiosList(const fs::path& realCore) {
    const auto paths = FirmwarePaths(Info(realCore));
    if (paths.empty()) return {};
    const fs::path sysRoot = Emulation() / "system";
    std::string packed;
    int pinned = 0;
    for (const auto& rel : paths) {
        const fs::path file = sysRoot / Path(rel);
        std::error_code ec;
        if (!fs::is_regular_file(file, ec) || ec) continue;
        const auto sz = fs::file_size(file, ec);
        if (ec || sz == 0 || sz > 32ull * 1024 * 1024) continue;
        try {
            const std::string h = Hash(file);
            if (!Hex64(h)) continue;
            const std::string entry = rel + "=" + h;
            if (!packed.empty() && packed.size() + 1 + entry.size() >= sizeof(netplay_api::Offer::bios)) {
                Log("netplay: firmware list full; skipping " + rel);
                break;
            }
            if (!packed.empty()) packed += '\n';
            packed += entry;
            ++pinned;
        } catch (...) {}
    }
    if (pinned) Log("netplay: pinned " + std::to_string(pinned) + " BIOS/system file(s) for " + Utf8(realCore.filename()));
    return packed;
}
std::vector<std::pair<std::string, std::string>> ParseBios(const std::string& text) {
    std::vector<std::pair<std::string, std::string>> out;
    for (size_t at = 0; at < text.size() && out.size() < 32;) {
        const size_t end = std::min(text.find('\n', at), text.size());
        const auto line = text.substr(at, end - at);
        at = end + 1;
        const size_t eq = line.rfind('=');
        if (eq == std::string::npos) continue;
        const std::string rel = line.substr(0, eq), h = line.substr(eq + 1);
        if (SafeRelPath(rel) && Hex64(h)) out.emplace_back(rel, h);
    }
    return out;
}
// Why my console's core cannot run a netplay game, or empty. A core without a description is tried: the
// once-a-second comparisons send everyone back to the video if it does not play the same on every PC.
std::string Unfit(const fs::path& core) {
    if (!CoreFile(Utf8(core.filename()))) return "its core is not a libretro core file";
    // gambatte skips frames by counters that are not in its saved state, so a game loaded from the owner's state goes
    // another way ("netplay-test replay", Link's Awakening DX).
    // shortcut: a list of the cores measured; add any other core that fails netplay-test replay.
    const std::string name = Lower(Utf8(core.filename()));
    if (name == "gambatte_libretro.dll") return "its core (gambatte) does not play a loaded game the same on two PCs";
    const std::string info = Info(core);
    // parallel_n64 can also draw in software (angrylion), which the wrapper picks for it (NetplayOption). The buildbot's
    // mupen64plus_next has no angrylion compiled in: picking it there calls a null function.
    if (InfoValue(info, "hw_render") == "true" && name != "parallel_n64_libretro.dll")
        return name.starts_with("mupen64plus_next") ? "its core draws with the graphics card (parallel_n64 can play N64 games in true netplay)"
                                                    : "its core draws with the graphics card";
    if (InfoValue(info, "savestate_features") == "null") return "its core cannot save the game's state";
    return {};
}
bool SameBytes(const fs::path& a, const fs::path& b) {
    std::ifstream x(a, std::ios::binary), y(b, std::ios::binary);
    return x && y && std::equal(std::istreambuf_iterator<char>(x), {}, std::istreambuf_iterator<char>(y), {});
}
// VEmu loads our wrapper in place of the real core and finds that core's settings and description by the file's
// name, so the wrapper carries the real core's name: one copy of the shipped file per core, made beside it the first
// time that core is used, and made again when the shipped one changed (a copy VEmu has loaded stays as it is).
fs::path WrapperFor(const std::string& name) {
    const fs::path copy = wrapperFile.parent_path() / Path(name);
    if (std::error_code failed; fs::equivalent(copy, wrapperFile, failed) || SameBytes(copy, wrapperFile)) return copy;
    if (!CopyFileW(wrapperFile.c_str(), copy.c_str(), FALSE)) {
        const DWORD error = GetLastError();
        if (!SameBytes(copy, wrapperFile)) throw std::runtime_error("the netplay core file for " + name + " cannot be made (Windows error " + std::to_string(error) + ")");
    }
    return copy;
}

// VEmu keeps a state as <its folder>\saves\<system>\<game file's name>.state<slot>, with a picture beside it
// (seen with 0.9.9 and 1.1.1). The whole saves folder is searched, so the system's folder need not be known.
// shortcut: a VEmu that names its states otherwise is not seen here, and a state of the player's in slot 9 would
// then be overwritten; ask the game script for the console's InsertedRomId if a version ever does.
std::vector<fs::path> SlotFiles(int slot, bool oursOnly) {
    std::vector<fs::path> found;
    const std::wstring name = keepName + L".state" + std::to_wstring(slot);
    std::error_code failed;
    for (fs::recursive_directory_iterator it(Emulation() / "saves", fs::directory_options::skip_permission_denied, failed), end; !failed && it != end; it.increment(failed)) {
        const std::wstring file = it->path().filename().wstring();
        if (file.size() < name.size() || _wcsnicmp(file.c_str(), name.c_str(), name.size()) != 0) continue;
        if (file.size() != name.size() && file[name.size()] != L'.') continue; // ".state9.png" belongs to it
        std::error_code unreadable;
        if (oursOnly && fs::last_write_time(it->path(), unreadable) < keepSince) continue;
        found.push_back(it->path());
    }
    // A scan that stopped early cannot call a slot free: the caller would overwrite a state of the player's there.
    if (failed && !oursOnly && failed != std::errc::no_such_file_or_directory) found.emplace_back();
    return found;
}
void Forget() { // the kept state has done its work, or never will
    if (keepSlot < 0) return;
    std::error_code failed;
    for (const auto& file : SlotFiles(keepSlot, true)) fs::remove(file, failed);
    keepSlot = -1;
}

// ---- another player's game, run here (its sound is played by Folder Sync: Host::sound)
void Stop(const char* why) { // never with the emulator's lock held: this waits for the runner's thread, which takes it
    if (phase == Idle) return;
    runner.Stop();
    guest.reset(); phase = Idle; playing = -1; showing.store(false);
    if (guestBlock) guestBlock->epoch.store(0);
    if (!why) {
        if (sync && sync->clearNeeds) sync->clearNeeds();
        Say(guestLine, {});
        return;
    }
    gaveUp = playOffer;
    Log(std::string("netplay: back to the video way: ") + why);
    Say(guestLine, std::string("True netplay did not work here (") + why + "). You play through the video; sync the exact files in F8 (or leave and retake the seat) to retry.");
}
void Start(int from, const Offer& wanted) {
    playing = from; playOffer = wanted;
    try {
        const std::wstring name = BlockName(GetCurrentProcessId()) + L"_g";
        if (!guestBlock) guestBlock = CreateBlock(name);
        if (!CoreFile(wanted.coreFile)) throw std::runtime_error("the owner's core is not a libretro core file");
        const fs::path root = Emulation(), core = root / "cores" / Path(wanted.coreFile);
        std::error_code failed;
        if (!guestBlock || wrapperFile.empty() || !fs::is_regular_file(wrapperFile, failed)) throw std::runtime_error("the netplay core file is missing from the mod's folder");
        guestBlock->role.store(::netplay::Guest); guestBlock->epoch.store(0); guestBlock->stateAsk.store(0);
        guestBlock->head.store(0); guestBlock->frame.store(0); guestBlock->checked.store(0);
        SetCore(guestBlock, core);
        const bool force = sync && sync->ignoreChecks && sync->ignoreChecks();
        auto matchedRom = std::make_shared<fs::path>();
        Runner::Setup setup;
        setup.wrapper = wrapperFile.wstring(); setup.block = name;
        setup.isolateSystem = !force;
        setup.system = Utf8(root / "system");
        setup.prepare = [from, root, core, wanted, force, matchedRom](std::vector<std::pair<std::string, std::wstring>>& files, std::string& error) -> bool {
            try {
                // Verify exact core, every BIOS/system file the owner has for this core, and exact ROM BEFORE loading
                // any DLL. Ask Folder Sync to prompt the user for every missing/mismatched file in one pass.
                // When force (Advanced: ignore file checks) is ticked, core only needs to exist, BIOS checks are
                // skipped (using the guest's own system folder), and ROM falls back to filename/stem match.
                std::vector<std::string> missing;
                std::error_code ec;
                const bool coreExists = fs::is_regular_file(core, ec) && !ec;
                bool coreOk = false;
                if (coreExists) {
                    if (force) {
                        coreOk = true;
                        try {
                            if (Hash(core) != wanted.core) Log("netplay: force-join ignoring core hash mismatch for " + wanted.coreFile);
                        } catch (const std::exception&) {}
                    } else {
                        try { coreOk = Hash(core) == wanted.core; } catch (const std::exception&) {}
                    }
                }
                if (!coreOk) {
                    missing.push_back("core " + wanted.coreFile);
                    if (sync && sync->needSync) sync->needSync(from, "core", ("Cores/" + wanted.coreFile).c_str(), wanted.core.c_str(), 0);
                }
                if (force) {
                    if (!wanted.bios.empty()) Log("netplay: force-join skipping BIOS/system checks (using local VEmu/system)");
                } else {
                    for (const auto& [rel, wantHash] : ParseBios(wanted.bios)) {
                        const fs::path file = root / "system" / Path(rel);
                        bool ok = false;
                        if (fs::is_regular_file(file, ec) && !ec) {
                            try { ok = Hash(file) == wantHash; } catch (const std::exception&) {}
                        }
                        if (!ok) {
                            missing.push_back("BIOS " + rel);
                            if (sync && sync->needSync) sync->needSync(from, "bios", ("System/" + rel).c_str(), wantHash.c_str(), 0);
                        } else files.emplace_back(rel, file.wstring());
                    }
                }
                bool romOk = false;
                fs::path nameMatch, stemMatch;
                const std::string wantName = Lower(wanted.romName);
                const std::string wantStem = wantName.empty() ? std::string() : Lower(Utf8(Path(wanted.romName).stem()));
                if (fs::is_directory(root / "roms", ec) && !ec) {
                    for (fs::recursive_directory_iterator it(root / "roms", fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
                        std::error_code skip;
                        if (!it->is_regular_file(skip) || skip) continue;
                        const auto sz = it->file_size(skip);
                        if (skip) continue;
                        if (sz == wanted.size) {
                            try {
                                if (Hash(it->path()) == wanted.rom) { *matchedRom = it->path(); romOk = true; break; }
                            } catch (const std::exception&) {}
                        }
                        if (force && !wantName.empty()) {
                            const std::string fn = Lower(Utf8(it->path().filename()));
                            if (nameMatch.empty() && fn == wantName) nameMatch = it->path();
                            else if (stemMatch.empty() && !wantStem.empty() && Lower(Utf8(it->path().stem())) == wantStem) stemMatch = it->path();
                        }
                    }
                }
                if (!romOk && force) {
                    const fs::path pick = !nameMatch.empty() ? nameMatch : stemMatch;
                    if (!pick.empty()) {
                        *matchedRom = pick;
                        romOk = true;
                        Log("netplay: force-join using ROM with different hash by name: " + Utf8(pick.filename()));
                    }
                }
                if (!romOk) {
                    missing.push_back(force && !wanted.romName.empty() ? "game file (" + wanted.romName + ")" : "game file");
                    if (sync && sync->needSync) sync->needSync(from, "rom", "", wanted.rom.c_str(), wanted.size);
                }
                if (!missing.empty()) {
                    std::string list;
                    for (size_t i = 0; i < missing.size(); ++i) { if (i) list += ", "; list += missing[i]; }
                    error = "need exact " + list + "; open F8 to sync";
                    return false;
                }
                if (sync && sync->clearNeeds) sync->clearNeeds();
                return true;
            } catch (const std::exception& ex) { error = ex.what(); return false; }
        };
        setup.rom = [matchedRom](std::string& path, std::string& error, const std::string& extensions) -> std::vector<uint8_t> {
            try {
                if (matchedRom->empty()) { error = "this PC does not have the same game file"; return {}; }
                std::string inner;
                auto bytes = RomBytes(*matchedRom, error, extensions, &inner);
                path = Utf8(matchedRom->parent_path() / Path(inner)); // the game's own name: some cores go by its ending
                return bytes;
            } catch (const std::exception& ex) { error = ex.what(); return {}; }
        };
        // Before the owner's state is in, the wrapper shows black: the TV keeps the video's last picture instead.
        setup.picture = [from](const uint8_t* bgra) { if (showing.load()) sync->show(from, bgra, Runner::Width, Runner::Height); };
        setup.sound = sync->sound;
        setup.ended = sync->soundEnd;
        runner.Start(std::move(setup));
        phase = Loading; alive = Clock::now();
        Say(guestLine, "Starting your own emulator for true netplay...");
    } catch (const std::exception& ex) {
        phase = Loading; // so Stop records the failure
        Stop(ex.what());
    }
}

void Init() {
    static wchar_t path[32768]; HMODULE own{};
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&Init), &own) && GetModuleFileNameW(own, path, 32768)) {
        const fs::path here = fs::path(path).parent_path();
        const fs::path beside = here.parent_path() / "netplay" / coreName;
        std::error_code ec;
        wrapperFile = fs::is_regular_file(beside, ec) ? beside : (here / coreName);
    }
    // Made when the game starts, before VEmu loads any console: a console that comes up naming our wrapper finds
    // its real core in this block.
    ownerBlock = CreateBlock(BlockName(GetCurrentProcessId()));
    if (ownerBlock) { ownerBlock->role.store(Off); SetCore(ownerBlock, Emulation() / "cores" / coreName); }
}

void Console(const std::string& rom, const std::string& core) {
    if (rom == myRom && core == myCore) return;
    myRom = rom; myCore = core; gameAt = Clock::now();
    std::error_code failed;
    // through our wrapper: a core file in this mod's netplay folder (the shipped one or a copy named after a core)
    wrapped = !rom.empty() && !core.empty() && !wrapperFile.empty() && fs::equivalent(Path(core).parent_path(), wrapperFile.parent_path(), failed) && !failed;
    unfit = rom.empty() || core.empty() || wrapped ? std::string() : Unfit(Path(core));
    offer = {};
    if (rom.empty()) asked.clear(); // the same game started again by hand comes up on the real core: ask again
    if (wrapped) askedAt = {};      // the reload worked: another game started next is asked for at once, not mid-play
    if (wrapped && ownerBlock) try {
        offer.rom = Hash(Path(rom)); offer.size = fs::file_size(Path(rom));
        offer.romName = Utf8(Path(rom).filename());
        const fs::path real(std::wstring(ownerBlock->realCore, wcsnlen(ownerBlock->realCore, 512)));
        offer.core = Hash(real); offer.coreFile = Utf8(real.filename());
        offer.bios = BiosList(real);
        Log("netplay: my console runs through the netplay core");
    } catch (const std::exception& ex) { offer = {}; Log(std::string("netplay: cannot read my game's files: ") + ex.what()); }
}

Offer Mine() { return wrapped && sync->ownerWanted() && ownerBlock && ownerBlock->current.load() ? offer : Offer{}; }

void Guest(int slot, bool on) {
    if (slot < 0 || slot > 3) return;
    const auto bit = static_cast<uint8_t>(1 << slot);
    if (on && !Mine()) on = false;
    if (on == ((guests & bit) != 0)) return;
    guests = static_cast<uint8_t>(on ? guests | bit : guests & ~bit);
    if (on) { if (!owner) owner = std::make_unique<OwnerSide>(ownerBlock); owner->Join(slot); }
    else if (owner) owner->Leave(slot);
    if (!guests) owner.reset();
    ownerBlock->role.store(guests ? Owner : Off); // the wrapper starts, or ends, the netplay game in the running game
    Log("netplay: the player in slot " + std::to_string(slot) + (on ? " now runs my game on their own emulator" : " no longer runs my game on their own emulator"));
}

void Reset() { for (int slot = 0; slot < 4; ++slot) Guest(slot, false); }

void Play(int from, const Offer& wanted) {
    if (from < 0 || !wanted) {
        if (gaveUp && sync && sync->clearNeeds) sync->clearNeeds();
        gaveUp = {};
        Stop(nullptr);
        return;
    }
    if (wanted == gaveUp) return;
    if (phase != Idle && (from != playing || !(wanted == playOffer))) Stop(nullptr);
    if (phase == Idle) Start(from, wanted);
}
bool Live() { return phase == Running; }
bool Showing() { return showing.load(); }
bool Busy() { return guests != 0 || phase != Idle; }
void FromGuest(int slot, std::span<const uint8_t> message) { if (slot >= 0 && slot < 4 && owner && (guests >> slot & 1)) owner->Receive(slot, message); }
void FromOwner(std::span<const uint8_t> message) { if (guest) guest->Receive(message); }

void Tick() {
    const auto now = Clock::now();
    const bool wanted = sync->ownerWanted();
    // ---- my console
    if (guests && !Mine()) Reset(); // the console went off, or the switch
    // A game that just started is left alone for ten seconds: after a VotV load VEmu puts it back where it was a
    // few seconds into the start, and VEmu ignores a state save that early.
    // shortcut: fixed at 10 s; a VEmu "Resume delay" set above about 8 s loses the resume, read the setting then.
    if (wanted && !myRom.empty() && !wrapped && ownerBlock && !wrapperFile.empty() && now - askedAt > std::chrono::seconds(30)
        && now - gameAt > std::chrono::seconds(10)) {
        const std::string game = myRom + "|" + myCore;
        std::error_code failed;
        fs::path wrapper;
        if (game != asked && unfit.empty() && fs::is_regular_file(wrapperFile, failed)) {
            asked = game; askedAt = now;
            try { wrapper = WrapperFor(Utf8(Path(myCore).filename())); }
            catch (const std::exception& ex) { unfit = ex.what(); Log(std::string("netplay: ") + ex.what()); }
        }
        if (!wrapper.empty()) {
            SetCore(ownerBlock, Path(myCore));
            Forget();
            keepName = Path(myRom).stem().wstring(); keepSent = false; keepAt = now;
            keepSince = fs::file_time_type::clock::now() - std::chrono::seconds(2);
            nlohmann::json message{{"t", "emuNet"}, {"core", Utf8(wrapper)}};
            for (int slot = 9; slot >= 3 && keepSlot < 0; --slot) if (SlotFiles(slot, false).empty()) keepSlot = slot;
            if (keepSlot >= 0) message["keep"] = keepSlot;
            sync->toLua(message.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace).c_str());
            Log("netplay: asking the game to load my cartridge again through the netplay core"
                + (keepSlot >= 0 ? ", keeping where the game is in VEmu's state slot " + std::to_string(keepSlot) : std::string(" (no free state slot: it starts from the beginning)")));
        }
    }
    if (keepSlot >= 0 && ownerBlock) {
        if (!keepSent && now - keepAt > std::chrono::seconds(60)) Forget(); // the game never came back
        // VEmu does nothing with a load in the first seconds after a cartridge went in, without a word: asked
        // every two seconds until the wrapper sees a state go into the core.
        else if (!keepSent ? wrapped && ownerBlock->current.load() && ownerBlock->runs.load() >= 120 : now - keepTold >= std::chrono::seconds(2)) {
            if (!keepSent) { keepSent = true; keepAt = now; keepRestores = ownerBlock->restores.load(); }
            if (ownerBlock->restores.load() != keepRestores) { Log("netplay: my game goes on where it was"); Forget(); }
            else if (now - keepAt > std::chrono::seconds(12)) { Log("netplay: my game could not be put back where it was; it starts from the beginning"); Forget(); }
            else { keepTold = now; sync->toLua(nlohmann::json{{"t", "emuNetBack"}, {"slot", keepSlot}}.dump().c_str()); }
        }
    }
    if (owner) owner->Tick([&](int slot, const Bytes& message) { return sync->toGuest(slot, message.data(), message.size()); });
    if (guests && now - ownerLogged >= std::chrono::seconds(10)) { // a line every 10 s: do the guest's buttons arrive in my game?
        ownerLogged = now;
        const int64_t head = ownerBlock->head.load();
        int down = 0, moved = 0;
        for (int64_t frame = std::max<int64_t>(0, head - 600); frame < head; ++frame) {
            const Line& line = ownerBlock->lines[frame % LineCount];
            down += line.pad[1] != 0;
            moved += line.stick[1][0] != 0 || line.stick[1][1] != 0 || line.stick[1][2] != 0 || line.stick[1][3] != 0;
        }
        Log("netplay: my game is at frame " + std::to_string(head) + "; player 2 held a button in " + std::to_string(down)
            + " and moved a stick in " + std::to_string(moved) + " of the last 600 frames");
    }
    Say(ownerLine, !wanted ? std::string()
        : myRom.empty() ? "Start a console game to use true netplay."
        : !wrapped ? (unfit.empty() ? "Loading your game again through the netplay core..." : "True netplay does not work with this game: " + unfit + ". It is shared as video.")
        : !Mine() ? "Waiting for the netplay core to start..."
        : !guests ? "Ready: a player who joins and has this game runs it on their own PC."
        : "A player runs your game on their own PC; only the buttons travel.");

    // ---- another player's game, run here
    if (phase == Loading) {
        if (runner.Now() == Runner::Running) {
            guest = std::make_unique<GuestSide>(guestBlock);
            phase = Running; alive = logged = now; paintedAt = sync->painted(); aliveFrame = guestBlock->frame.load();
            Log("netplay: my own emulator has the game; waiting for the owner's game state");
        } else if (runner.Now() == Runner::Failed) Stop(runner.Error().c_str());
    }
    if (phase == Running) {
        guest->Tick([&](const Bytes& message) { return sync->toOwner(message.data(), message.size()); });
        const bool has = guestBlock->epoch.load() != 0;
        showing.store(has);
        // Alive while frames run here: a game that stands still (no state, lost messages, the owner stopped) ends below.
        if (const int64_t frame = guestBlock->frame.load(); frame != aliveFrame) { aliveFrame = frame; alive = now; }
        if (guest->failed) Stop("the two games went different ways three times");
        else if (runner.Now() != Runner::Running) Stop("my own emulator stopped");
        else if (now - alive > std::chrono::seconds(30)) Stop(has ? "nothing came from the owner's game for 30 seconds" : "the owner's game state did not arrive");
        else if (now - logged >= std::chrono::seconds(10)) {
            logged = now;
            const std::string text = "frame " + std::to_string(guestBlock->frame.load()) + ", " + std::to_string(guest->compared) + " checks, "
                + std::to_string(guest->mismatches) + " repairs";
            int soundWaiting = 0, soundGaps = 0; // ms of sound queued, and how often the output ran dry or overflowed
            sync->soundStats(&soundWaiting, &soundGaps);
            const int painted = sync->painted();
            Log("netplay: " + text + ", " + std::to_string(guestBlock->stalls.load()) + " calls waited, " + std::to_string(guestBlock->extra.load()) + " catch-up frames, "
                + std::to_string(soundWaiting) + " ms of sound waiting, " + std::to_string(soundGaps) + " sound gaps so far, "
                + std::to_string(painted - paintedAt) + " pictures put on the TV");
            paintedAt = painted;
            Say(guestLine, has ? "True netplay: the game runs on your own PC (" + text + ")." : "True netplay: waiting for the owner's game state...");
        }
    }
}

std::string Line(bool mine) { std::lock_guard lock(statusMutex); return mine ? ownerLine : guestLine; }

// ---- the line to Folder Sync: plain C types in, no exception out
template <class Call> auto Safe(const char* what, Call&& call) -> decltype(call()) {
    try { return call(); }
    catch (const std::exception& ex) {
        static Clock::time_point next{}; // one bad pass a tick must not fill the log
        if (const auto now = Clock::now(); now >= next) { next = now + std::chrono::seconds(10); try { Log(std::string("netplay: ") + what + " failed: " + ex.what()); } catch (...) {} }
    } catch (...) {}
    return decltype(call())();
}
Offer Read(const netplay_api::Offer* from) {
    if (!from) return {};
    return {std::string(from->rom, strnlen(from->rom, 64)), std::string(from->core, strnlen(from->core, 64)), from->size,
            std::string(from->coreFile, strnlen(from->coreFile, 64)),
            std::string(from->bios, strnlen(from->bios, sizeof(from->bios) - 1)),
            std::string(from->romName, strnlen(from->romName, sizeof(from->romName) - 1))};
}
std::string Text(const char* text) { return text ? text : ""; }

extern "C" __declspec(dllexport) int netplay_connect(int version, const netplay_api::Host* host, netplay_api::Mod* mod) {
    if (version != netplay_api::Version || !host || !mod) return netplay_api::Version;
    if (!sync) { sync = host; Safe("starting", [] { Init(); }); }
    *mod = {
        [](const char* rom, const char* core) { Safe("reading my console", [&] { Console(Text(rom), Text(core)); }); },
        [](netplay_api::Offer* out) {
            return Safe("my offer", [&] {
                const Offer now = Mine();
                if (!now || !out) return false;
                strncpy_s(out->rom, now.rom.c_str(), _TRUNCATE); strncpy_s(out->core, now.core.c_str(), _TRUNCATE); out->size = now.size;
                strncpy_s(out->coreFile, now.coreFile.c_str(), _TRUNCATE);
                strncpy_s(out->bios, now.bios.c_str(), _TRUNCATE);
                strncpy_s(out->romName, now.romName.c_str(), _TRUNCATE);
                return true;
            });
        },
        [](int slot, bool on) { Safe("a player's own emulator", [&] { Guest(slot, on); }); },
        [] { Safe("ending the session", [] { Reset(); }); },
        [](int from, const netplay_api::Offer* wanted) { Safe("running a player's game here", [&] { Play(from, Read(wanted)); }); },
        [] { return phase == Running; },
        [] { return showing.load(); },
        [] { return guests != 0 || phase != Idle; },
        [](int slot, const uint8_t* message, size_t size) { Safe("a guest's message", [&] { FromGuest(slot, {message, size}); }); },
        [](const uint8_t* message, size_t size) { Safe("the owner's message", [&] { FromOwner({message, size}); }); },
        [] { Safe("a pass", [] { Tick(); }); },
        [](bool mine, char* out, size_t count) -> size_t {
            return Safe("a status line", [&]() -> size_t {
                if (!out || !count) return 0;
                const std::string line = Line(mine);
                const size_t size = std::min(line.size(), count - 1);
                memcpy(out, line.data(), size); out[size] = 0;
                return size;
            });
        },
        [] { Safe("retrying after sync", [] { gaveUp = {}; }); },
    };
    return netplay_api::Version;
}
}
