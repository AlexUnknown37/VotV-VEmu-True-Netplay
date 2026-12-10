// The wrapper core: a libretro core that VEmu's emulator process loads in place of the real core (bsnes, fceumm...).
// It hands every call on to the real core, and for netplay decides when a frame runs and with which buttons
// (see netplay_block.h). With no shared block, or role Off, it behaves exactly like the real core, and the mod can
// switch a running game to Owner and back without a reload.
// Everything here runs on the one thread the frontend calls the core from.
#include "libretro.h"
#include "netplay_block.h"
#include "options.h"
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {
using namespace netplay;

struct Real {
    HMODULE dll = nullptr;
    void (*set_environment)(retro_environment_t) = nullptr;
    void (*set_video_refresh)(retro_video_refresh_t) = nullptr;
    void (*set_audio_sample)(retro_audio_sample_t) = nullptr;
    void (*set_audio_sample_batch)(retro_audio_sample_batch_t) = nullptr;
    void (*set_input_poll)(retro_input_poll_t) = nullptr;
    void (*set_input_state)(retro_input_state_t) = nullptr;
    void (*init)() = nullptr;
    void (*deinit)() = nullptr;
    unsigned (*api_version)() = nullptr;
    void (*get_system_info)(retro_system_info*) = nullptr;
    void (*get_system_av_info)(retro_system_av_info*) = nullptr;
    void (*set_controller_port_device)(unsigned, unsigned) = nullptr;
    void (*reset)() = nullptr;
    void (*run)() = nullptr;
    size_t (*serialize_size)() = nullptr;
    bool (*serialize)(void*, size_t) = nullptr;
    bool (*unserialize)(const void*, size_t) = nullptr;
    void (*cheat_reset)() = nullptr;
    void (*cheat_set)(unsigned, bool, const char*) = nullptr;
    bool (*load_game)(const retro_game_info*) = nullptr;
    bool (*load_game_special)(unsigned, const retro_game_info*, size_t) = nullptr;
    void (*unload_game)() = nullptr;
    unsigned (*get_region)() = nullptr;
    void* (*get_memory_data)(unsigned) = nullptr;
    size_t (*get_memory_size)(unsigned) = nullptr;
} real;

Block* block = nullptr;
bool looked = false;
Role role = Off;               // what this core is doing now; follows the block while this is the newest loaded game
uint32_t myId = 0;             // this loaded game's number in the block
retro_environment_t frontEnvironment = nullptr;
retro_video_refresh_t frontVideo = nullptr;
retro_audio_sample_t frontSample = nullptr;
retro_audio_sample_batch_t frontBatch = nullptr;
retro_input_poll_t frontPoll = nullptr;
retro_input_state_t frontInput = nullptr;
uint16_t pads[Ports]{};        // the buttons the real core sees this frame
int8_t sticks[Ports][4]{};     // ... and the analog sticks, in steps of 256 (see Line)
uint16_t padMask[Ports]{0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF}; // netplay: buttons whose effect is not in a saved state stay up
bool muteVideo = false;
bool coreRan = false;           // the real core has run a frame since it was loaded
std::vector<int16_t> sound;    // netplay: the sound of the frame just run (stereo pairs)
size_t soundFrames = 533;      // ... and how long a frame's sound is (the core's rate / fps; bsnes: 32040 Hz / 60.1)
bool flowing = false;          // guest: lines are being run (not waiting for the queue to fill)
std::vector<uint8_t> lastFrame; unsigned lastW = 0, lastH = 0; size_t lastPitch = 0; // shown again while waiting
unsigned bytesPerPixel = 2;    // libretro's default format is 0RGB1555
std::vector<uint8_t> scratch;  // netplay: the newest state saved for a check or for a joining player
int64_t loadedAt = -1;         // guest: the frame of the state it loaded last
int64_t savedAt = -1;          // the frame before which a state was last saved for a joining player
// parallel_n64's software renderer (angrylion) keeps a hidden layer of the console's memory in the DLL itself, which
// neither a loaded state nor a reset clears: before a state goes in, on the owner's PC and the guests', that core is
// loaded afresh, so both start from the same nothing (Neon measured it; 73 ms, only on a join, a reset, a load, a repair).
// shortcut: by name, the one core measured to need it. Relies on Windows loading the file again at the same address
// (it does while nothing else took that range): VEmu keeps the save memory's address.
bool freshEachState = false;
struct SavedGame { // the game as the frontend gave it, to load into the fresh core
    bool valid = false, hasPath = false, hasMeta = false;
    std::string path, meta;
    std::vector<uint8_t> data;
    void Take(const retro_game_info* game) {
        *this = {};
        if (!game) return;
        valid = true;
        if (game->path) { hasPath = true; path = game->path; }
        if (game->meta) { hasMeta = true; meta = game->meta; }
        if (game->data && game->size) data.assign(static_cast<const uint8_t*>(game->data), static_cast<const uint8_t*>(game->data) + game->size);
    }
    retro_game_info Info() const { return {hasPath ? path.c_str() : nullptr, data.empty() ? nullptr : data.data(), data.size(), hasMeta ? meta.c_str() : nullptr}; }
} savedGame;

std::wstring Env(const wchar_t* name) {
    wchar_t value[1024];
    const DWORD size = GetEnvironmentVariableW(name, value, 1024);
    return size && size < 1024 ? std::wstring(value, size) : std::wstring();
}
// Lab only: VOTV_NETPLAY_LOG names a folder, and each process that loads this file writes there what its core asked
// the frontend and how states, reloads and checks went, to compare an owner under VEmu with a guest under our runner.
// shortcut: unset in every real game; a log for players would go through the mod's own log instead.
FILE* labLog = [] {
    const std::wstring folder = Env(L"VOTV_NETPLAY_LOG");
    FILE* file = nullptr;
    if (!folder.empty()) _wfopen_s(&file, (folder + L"\\wrapper-" + std::to_wstring(GetCurrentProcessId()) + L".txt").c_str(), L"a");
    return file;
}();
int labLines = 0;
void Note(const char* format, ...) {
    if (!labLog || ++labLines > 20000) return;
    va_list args; va_start(args, format); vfprintf(labLog, format, args); va_end(args);
    fputc('\n', labLog); fflush(labLog);
}
int frontSaves = 0, frontLoads = 0; // the frontend's own retro_serialize and retro_unserialize calls in a netplay game
std::wstring givenBlock;
// The block is named after the game's process id. VEmu starts this process with "--pipe \\.\pipe\lcpp_<pid>_<n>".
void FindBlock() {
    if (looked) return;
    looked = true;
    std::wstring name = givenBlock;                 // our own runner (a guest's game, inside the game's process)
    if (name.empty()) name = Env(L"VOTV_NETPLAY_BLOCK"); // tests
    if (name.empty()) {
        const std::wstring line = GetCommandLineW();
        const auto at = line.find(L"lcpp_");
        if (at != std::wstring::npos) name = BlockName(wcstoul(line.c_str() + at + 5, nullptr, 10));
    }
    if (!name.empty()) block = OpenBlock(name);
}
bool Load() {
    if (real.dll) return true;
    FindBlock();
    std::wstring path = Env(L"VOTV_NETPLAY_CORE"); // tests
    if (path.empty() && block) path.assign(block->realCore, wcsnlen(block->realCore, 512));
    if (path.empty()) return false;
    HMODULE dll = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) return false;
    HMODULE own = nullptr; // named as its own real core (a mix-up of the two files): never pass calls on to ourselves
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&FindBlock), &own);
    if (dll == own) { FreeLibrary(dll); return false; }
    bool all = true;
#pragma warning(push)
#pragma warning(disable : 4191) // the exports have the signatures libretro.h declares
#define TAKE(name) all &= (real.name = reinterpret_cast<decltype(real.name)>(GetProcAddress(dll, "retro_" #name))) != nullptr
    TAKE(set_environment); TAKE(set_video_refresh); TAKE(set_audio_sample); TAKE(set_audio_sample_batch);
    TAKE(set_input_poll); TAKE(set_input_state); TAKE(init); TAKE(deinit); TAKE(api_version); TAKE(get_system_info);
    TAKE(get_system_av_info); TAKE(set_controller_port_device); TAKE(reset); TAKE(run); TAKE(serialize_size);
    TAKE(serialize); TAKE(unserialize); TAKE(cheat_reset); TAKE(cheat_set); TAKE(load_game); TAKE(load_game_special);
    TAKE(unload_game); TAKE(get_region); TAKE(get_memory_data); TAKE(get_memory_size);
#undef TAKE
#pragma warning(pop)
    if (!all) { FreeLibrary(dll); real = {}; return false; }
    real.dll = dll;
    const std::wstring name = path.substr(path.find_last_of(L"\\/") + 1);
    freshEachState = _wcsicmp(name.c_str(), L"parallel_n64_libretro.dll") == 0;
    return true;
}

// ---- what the real core calls
CoreDefaults defaults; // the real core's own option defaults, noted as it lists them
bool Environment(unsigned command, void* data) {
    if (command == RETRO_ENVIRONMENT_SET_PIXEL_FORMAT && data) {
        const auto format = *static_cast<const retro_pixel_format*>(data);
        bytesPerPixel = format == RETRO_PIXEL_FORMAT_XRGB8888 ? 4 : 2;
    }
    // A core's own turbo buttons, and mgba's solar sensor, count in variables outside its saved state: two PCs that
    // started at other frames would press other buttons (mgba's turbo flips every 2 frames). In netplay they stay up.
    // shortcut: found by the button's name; turbo does nothing in netplay. A core whose names differ needs adding.
    if (command == RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS && data) {
        std::fill(std::begin(padMask), std::end(padMask), static_cast<uint16_t>(0xFFFF));
        for (const auto* d = static_cast<const retro_input_descriptor*>(data); d->description; ++d)
            if (d->port < Ports && (d->device & RETRO_DEVICE_MASK) == RETRO_DEVICE_JOYPAD && d->id < 16
                && (std::strstr(d->description, "Turbo") || std::strstr(d->description, "turbo") || std::strstr(d->description, "Solar Sensor")))
                padMask[d->port] &= static_cast<uint16_t>(~(1u << d->id));
    }
    // Every PC must run the core with the same options, and a game that turns into a netplay game keeps the ones
    // it was loaded with: whenever this file runs the game (true netplay ticked, or a guest), the core's own defaults.
    // shortcut: a player's own core options are ignored while true netplay is ticked; send the owner's along
    // with the offer if players ask for them.
    defaults.Take(command, data);
    if (block) {
        if (command == RETRO_ENVIRONMENT_GET_VARIABLE) return defaults.Answer(static_cast<retro_variable*>(data));
        if (command == RETRO_ENVIRONMENT_GET_PERF_INTERFACE) return CoreDefaults::Perf(static_cast<retro_perf_callback*>(data));
        if (command == RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE) { if (data) *static_cast<bool*>(data) = false; return true; }
        // Every PC gets the core's options as the older list, as our runner takes them: a core can list more in the
        // newer one (parallel_n64 has its Super Mario 64 patches only there, one on by default), which VEmu 1.x takes.
        if (command == RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION) return false;
        // A core loaded afresh now and then must not leave the frontend holding its code or data.
        if (freshEachState && (command == RETRO_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK
            || command == RETRO_ENVIRONMENT_SET_MEMORY_MAPS || command == RETRO_ENVIRONMENT_SET_SUBSYSTEM_INFO)) return false;
    }
    const bool answered = frontEnvironment ? frontEnvironment(command, data) : false;
    // the first byte of what came back (some answers are a one-byte bool): a small number for most GET calls
    static int envNotes = 0;
    if (labLog && ++envNotes <= 1500) Note("role %d env %u%s -> %d, %02x", static_cast<int>(role), command & 0xFFFF, command & RETRO_ENVIRONMENT_EXPERIMENTAL ? "x" : "",
        answered, answered && data && (command & 0xFFFF) != RETRO_ENVIRONMENT_SET_HW_RENDER ? *static_cast<const uint8_t*>(data) : 0u);
    return answered;
}
void Video(const void* data, unsigned width, unsigned height, size_t pitch) {
    if (data && role != Off && !muteVideo) { // keep it: a guest shows it again while it waits for the next line
        lastW = width; lastH = height; lastPitch = pitch;
        lastFrame.assign(static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + pitch * height);
    }
    if (!muteVideo && frontVideo) frontVideo(data, width, height, pitch);
}
// In a netplay game the frontend gets exactly one frame of sound for each of its calls (see Sound below).
void Sample(int16_t left, int16_t right) {
    if (role != Off) { sound.push_back(left); sound.push_back(right); }
    else if (frontSample) frontSample(left, right);
}
size_t Batch(const int16_t* data, size_t frames) {
    if (role == Off) return frontBatch ? frontBatch(data, frames) : frames;
    sound.insert(sound.end(), data, data + frames * 2);
    return frames;
}
// VEmu keeps only 85 ms of sound ahead and corrects its amount very slowly: a call without sound empties it (crackle),
// several frames of sound in one call leave the sound behind the picture. So: one frame's worth per call, silence
// while waiting, and of several frames run in one call only the last one's sound.
void Sound(bool ran) {
    if (!ran || sound.empty()) sound.assign(soundFrames * 2, 0); // silence of one usual frame, not of the last one (it can be long)
    if (frontBatch) frontBatch(sound.data(), sound.size() / 2);
    else if (frontSample) for (size_t i = 0; i + 1 < sound.size(); i += 2) frontSample(sound[i], sound[i + 1]);
    sound.clear();
}
// In a netplay game the wrapper polls once itself, before the frame. As a plain core it passes the real core's poll on.
void Poll() { if (role == Off && frontPoll) frontPoll(); }
int16_t Input(unsigned port, unsigned device, unsigned index, unsigned id) {
    if (role == Off) return frontInput ? frontInput(port, device, index, id) : 0;
    if (port >= Ports) return 0;
    if ((device & RETRO_DEVICE_MASK) == RETRO_DEVICE_ANALOG) {
        if (index < 2 && id < 2) return static_cast<int16_t>(sticks[port][index * 2 + id] * 256);
        if (index == RETRO_DEVICE_INDEX_ANALOG_BUTTON) return id < 16 && (pads[port] >> id & 1) ? 0x7fff : 0;
        return 0;
    }
    if ((device & RETRO_DEVICE_MASK) != RETRO_DEVICE_JOYPAD || index != 0) return 0;
    if (id == RETRO_DEVICE_ID_JOYPAD_MASK) return static_cast<int16_t>(pads[port]);
    return id < 16 && (pads[port] >> id & 1) ? 1 : 0;
}

void Use(const Line& line) {
    for (unsigned port = 0; port < Ports; ++port) pads[port] = static_cast<uint16_t>(line.pad[port] & padMask[port]);
    std::memcpy(sticks, line.stick, sizeof sticks);
}
void NewEpoch() { if (role == Owner) block->epoch.fetch_add(1); } // what follows no longer continues the frames before
void RunFrame() { sound.clear(); real.run(); coreRan = true; block->frame.fetch_add(1); }
// The block's role counts for the game loaded last. An older one (another console of this player, or one VEmu is
// still shutting down) plays on as a plain core and never touches the lines.
Role Wanted() { return block && myId && block->current.load() == myId ? static_cast<Role>(block->role.load()) : Off; }
void Follow() { // start or end a netplay game when the mod changes the role
    const Role next = Wanted();
    if (next == role) return;
    role = next;
    if (role == Off) return;
    // Cheats and controller types are not in a saved state: the same on every PC.
    real.cheat_reset();
    for (unsigned port = 0; port < Ports; ++port) real.set_controller_port_device(port, RETRO_DEVICE_JOYPAD);
    lastFrame.clear(); sound.clear(); scratch.clear(); flowing = false; loadedAt = savedAt = -1;
    block->frame.store(0); block->head.store(0); block->checked.store(0);
    block->stalls.store(0); block->extra.store(0);
    if (role == Owner) block->epoch.fetch_add(1);
    else block->epoch.store(0); // a guest runs nothing before the owner's state is loaded (its epoch is never 0)
}
// A check is made where the first state is saved before a frame, on both sides (see GameHash). Not at a frame where a state was just
// loaded or saved already: a second save at the same frame gives other bytes than the first (measured with
// "netplay-test probe"; the frames after it are the same again).
bool CheckDue(int64_t frame) { return frame % CheckEvery == 0 && frame != loadedAt && frame != savedAt; }
void Record(int64_t frame, const void* state, size_t size) {
    const int64_t n = block->checked.load();
    block->checks[n % CheckCount] = {frame, GameHash(real.get_memory_data, real.get_memory_size, state, size), block->epoch.load(), 0};
    block->checked.store(n + 1);
    Note("role %d check epoch %u frame %lld hash %016llx; frontend saved %d, loaded %d", static_cast<int>(role), block->epoch.load(),
        static_cast<long long>(frame), static_cast<unsigned long long>(block->checks[n % CheckCount].hash), frontSaves, frontLoads);
}
void CheckNow() { // before the frame block->frame
    const int64_t frame = block->frame.load();
    if (!CheckDue(frame)) return;
    scratch.resize(real.serialize_size());
    if (scratch.empty() || !real.serialize(scratch.data(), scratch.size())) { scratch.clear(); return; }
    Record(frame, scratch.data(), scratch.size());
}
void ShowAgain() { // nothing to run: the picture stays, the sound pauses
    if (!frontVideo) return;
    if (lastFrame.empty()) { // no picture yet: black, in the core's size
        retro_system_av_info av{};
        real.get_system_av_info(&av);
        lastW = av.geometry.base_width; lastH = av.geometry.base_height; lastPitch = size_t(lastW) * bytesPerPixel;
        lastFrame.assign(lastPitch * lastH, 0);
    }
    if (!lastFrame.empty()) frontVideo(lastFrame.data(), lastW, lastH, lastPitch);
}
bool ReloadCore() { // see freshEachState
    if (!savedGame.valid || !real.dll) return false;
    real.unload_game(); real.deinit(); FreeLibrary(real.dll);
    real = {}; coreRan = false;
    if (!Load()) return false;
    real.set_environment(Environment); real.set_video_refresh(Video); real.set_audio_sample(Sample);
    real.set_audio_sample_batch(Batch); real.set_input_poll(Poll); real.set_input_state(Input);
    real.init();
    const retro_game_info info = savedGame.Info();
    if (!real.load_game(&info)) { real.deinit(); FreeLibrary(real.dll); real = {}; return false; }
    real.cheat_reset();
    for (unsigned port = 0; port < Ports; ++port) real.set_controller_port_device(port, RETRO_DEVICE_JOYPAD);
    Note("role %d core loaded afresh, game of %zu bytes, path %d", static_cast<int>(role), savedGame.data.size(), savedGame.hasPath);
    return true;
}
// A state, and the game's save memory with it: not every core keeps that in its state (parallel_n64 does not keep
// the N64's EEPROM, so a guest's empty one played another way once the game read it after a reset).
bool LoadState(const uint8_t* state, size_t coreSize, const uint8_t* save, size_t saveSize) {
    if (!real.dll) return false;
    bool ok = real.unserialize(state, coreSize);
    if (!ok && !coreRan) { // parallel_n64 starts its emulator on its first frame and refuses a state before it
        std::memset(pads, 0, sizeof pads); std::memset(sticks, 0, sizeof sticks); // the same frame on every PC
        muteVideo = true; real.run(); coreRan = true; sound.clear(); muteVideo = false;
        ok = real.unserialize(state, coreSize);
    }
    if (ok && save && saveSize && real.get_memory_size(RETRO_MEMORY_SAVE_RAM) == saveSize)
        if (void* memory = real.get_memory_data(RETRO_MEMORY_SAVE_RAM)) std::memcpy(memory, save, saveSize);
    Note("role %d state of %zu bytes (+%zu save) loaded: %d, core had run: %d", static_cast<int>(role), coreSize, saveSize, ok, coreRan);
    return ok;
}
}

extern "C" {
// Not libretro: our own runner names the block before anything else is called.
RETRO_API void netplay_use_block(const wchar_t* name) {
    if (block) UnmapViewOfFile(block);
    givenBlock = name ? name : L""; looked = false; block = nullptr;
}
RETRO_API void retro_set_environment(retro_environment_t callback) { frontEnvironment = callback; if (Load()) real.set_environment(Environment); }
RETRO_API void retro_set_video_refresh(retro_video_refresh_t callback) { frontVideo = callback; if (Load()) real.set_video_refresh(Video); }
RETRO_API void retro_set_audio_sample(retro_audio_sample_t callback) { frontSample = callback; if (Load()) real.set_audio_sample(Sample); }
RETRO_API void retro_set_audio_sample_batch(retro_audio_sample_batch_t callback) { frontBatch = callback; if (Load()) real.set_audio_sample_batch(Batch); }
RETRO_API void retro_set_input_poll(retro_input_poll_t callback) { frontPoll = callback; if (Load()) real.set_input_poll(Poll); }
RETRO_API void retro_set_input_state(retro_input_state_t callback) { frontInput = callback; if (Load()) real.set_input_state(Input); }
RETRO_API void retro_init() { if (Load()) real.init(); }
RETRO_API void retro_deinit() { // the real core goes too: the next game (our own runner starts many) gets a fresh one
    if (real.dll) { real.deinit(); FreeLibrary(real.dll); real = {}; }
    savedGame = {};
    role = Off; myId = 0; coreRan = false;
    std::fill(std::begin(padMask), std::end(padMask), static_cast<uint16_t>(0xFFFF));
    if (block) { UnmapViewOfFile(block); block = nullptr; } // our runner loads this file once per game: no view stays behind
    looked = false;
}
RETRO_API unsigned retro_api_version() { return Load() ? real.api_version() : RETRO_API_VERSION; }
RETRO_API void retro_get_system_info(retro_system_info* info) {
    if (Load()) { real.get_system_info(info); return; }
    *info = {}; // without the real core nothing can be loaded; say so in a way a frontend can show
    info->library_name = "Folder Sync netplay (real core not found)"; info->library_version = "0"; info->valid_extensions = "sfc|smc";
}
RETRO_API void retro_get_system_av_info(retro_system_av_info* info) { if (real.dll) real.get_system_av_info(info); else *info = {}; }
RETRO_API void retro_set_controller_port_device(unsigned port, unsigned device) {
    if (real.dll && role == Off) real.set_controller_port_device(port, device); // in netplay: four joypads on every PC
}
RETRO_API void retro_reset() {
    if (!real.dll || role == Guest) return; // a guest follows the owner
    real.reset();
    NewEpoch();
}
RETRO_API size_t retro_serialize_size() { return real.dll ? real.serialize_size() : 0; }
RETRO_API bool retro_serialize(void* data, size_t size) {
    if (!real.dll) return false;
    if (role == Off) return real.serialize(data, size);
    ++frontSaves;
    // In a netplay game the real core is saved only where every PC saves it: saving changes the core's timing a
    // little, and a PC that saves more often than the others falls out of step now and then (measured: 11 times in
    // 9,700 frames when the owner alone saved after every frame, as VEmu 1.x does for its rewind). So the frontend
    // gets the newest state that was saved anyway, at most a second old.
    // shortcut: with a guest in the game, rewinding goes back in steps of a second, and a quick save is up to a
    // second old; mirror the frontend's saves on every PC if finer steps are ever wanted.
    if (scratch.empty() || size < scratch.size()) return false;
    std::memcpy(data, scratch.data(), scratch.size());
    return true;
}
RETRO_API bool retro_unserialize(const void* data, size_t size) {
    if (!real.dll || role == Guest) return false;
    if (role != Off) ++frontLoads;
    const bool ok = real.unserialize(data, size);
    NewEpoch(); // even a failed load may have changed the core
    if (ok && block) block->restores.fetch_add(1); // the mod sees that the state it asked VEmu to load went in
    return ok;
}
RETRO_API void retro_cheat_reset() { if (real.dll && role == Off) real.cheat_reset(); }
RETRO_API void retro_cheat_set(unsigned index, bool enabled, const char* code) { if (real.dll && role == Off) real.cheat_set(index, enabled, code); }
RETRO_API bool retro_load_game(const retro_game_info* game) {
    if (!Load()) return false;
    role = Off;
    if (!real.load_game(game)) return false;
    if (freshEachState) savedGame.Take(game);
    retro_system_av_info av{};
    real.get_system_av_info(&av);
    if (av.timing.fps > 20 && av.timing.fps < 120 && av.timing.sample_rate > 8000 && av.timing.sample_rate < 200000)
        soundFrames = static_cast<size_t>(av.timing.sample_rate / av.timing.fps + 0.5);
    if (block) { myId = block->loads.fetch_add(1) + 1; block->current.store(myId); block->runs.store(0); }
    Follow(); // a guest's game is a guest from the start: its save file must never be read
    return true;
}
RETRO_API bool retro_load_game_special(unsigned type, const retro_game_info* info, size_t count) {
    return Load() && role == Off && real.load_game_special(type, info, count);
}
RETRO_API void retro_unload_game() {
    if (real.dll) real.unload_game();
    savedGame = {};
    if (block && myId && block->current.load() == myId) block->current.store(0);
    role = Off; myId = 0;
}
RETRO_API unsigned retro_get_region() { return real.dll ? real.get_region() : RETRO_REGION_NTSC; }
// A guest plays in the owner's save: its own save file must be neither read into the game nor written.
RETRO_API void* retro_get_memory_data(unsigned id) { return real.dll && !(role == Guest && id == RETRO_MEMORY_SAVE_RAM) ? real.get_memory_data(id) : nullptr; }
RETRO_API size_t retro_get_memory_size(unsigned id) { return real.dll && !(role == Guest && id == RETRO_MEMORY_SAVE_RAM) ? real.get_memory_size(id) : 0; }

RETRO_API void retro_run() {
    if (!real.dll) return;
    Follow();
    if (block && myId && block->current.load() == myId) block->runs.fetch_add(1); // the mod sees this game is alive
    if (role == Off) { real.run(); coreRan = true; return; }
    if (frontPoll) frontPoll();
    muteVideo = false;
    if (role == Owner) {
        if (block->stateAsk.load()) { // the mod wants a state for a player who joins or fell out of step
            const size_t size = real.serialize_size();
            savedAt = block->frame.load();
            if (size && size <= StateMax && real.serialize(block->state, size)) {
                // The game's save memory goes along, after the state (see LoadState).
                const auto* save = static_cast<const uint8_t*>(real.get_memory_data(RETRO_MEMORY_SAVE_RAM));
                const size_t saveSize = save ? real.get_memory_size(RETRO_MEMORY_SAVE_RAM) : 0;
                const size_t extra = saveSize <= StateMax - size ? saveSize : 0;
                if (extra) std::memcpy(block->state + size, save, extra);
                // ... and the owner loads both back: from here it runs from the same bytes as the guests. A core can keep
                // things outside its state that a reset sets one way and a load another.
                if (freshEachState && coreRan && extra == saveSize) ReloadCore();
                LoadState(block->state, size, extra ? block->state + size : nullptr, extra);
                scratch.assign(block->state, block->state + size);
                block->stateSize = real.dll ? static_cast<uint32_t>(size + extra) : 0;
                block->stateFrame = block->frame.load(); block->stateEpoch = block->epoch.load();
            } else block->stateSize = 0;
            block->stateDone.fetch_add(1); block->stateAsk.store(0); // in this order: a cleared ask means the count is up
        }
        if (!real.dll) return; // the core could not be loaded afresh (ReloadCore): nothing runs from here on
        CheckNow();
        const int64_t frame = block->frame.load();
        Line line{};
        for (unsigned port = 0; port < Ports; ++port)
            for (unsigned id = 0; id < 16 && frontInput; ++id) // every digital button libretro has (L3/R3 too)
                if (frontInput(port, RETRO_DEVICE_JOYPAD, 0, id)) line.pad[port] |= static_cast<uint16_t>(1u << id);
        for (unsigned port = 0; port < Ports && frontInput; ++port)
            for (unsigned axis = 0; axis < 4; ++axis)
                line.stick[port][axis] = static_cast<int8_t>(frontInput(port, RETRO_DEVICE_ANALOG, axis / 2, axis % 2) / 256);
        line.epoch = static_cast<uint8_t>(block->epoch.load());
        Use(line);
        block->lines[frame % LineCount] = line;
        block->head.store(frame + 1);
        RunFrame();
        Sound(true);
        return;
    }
    // guest
    if (block->stateAsk.load()) {
        // Another player's bytes: only a state of exactly this core's size (and its save memory's, if sent) goes in.
        const size_t coreSize = real.serialize_size(), saveSize = real.get_memory_size(RETRO_MEMORY_SAVE_RAM);
        const bool withSave = saveSize && block->stateSize == coreSize + saveSize;
        const bool fits = coreSize && block->stateSize <= StateMax && (block->stateSize == coreSize || withSave);
        if (fits && freshEachState && coreRan) ReloadCore();
        const bool ok = fits && LoadState(block->state, coreSize, withSave ? block->state + coreSize : nullptr, withSave ? saveSize : 0);
        if (ok) {
            loadedAt = block->stateFrame;
            block->checked.store(0); // the checks of the run that went wrong must not be compared with the owner's
            flowing = false;
            block->frame.store(block->stateFrame); block->head.store(block->stateFrame); block->epoch.store(block->stateEpoch);
        }
        else block->epoch.store(0); // run nothing until a state loads
        block->stateDone.fetch_add(1); block->stateAsk.store(0);
        if (!real.dll) return; // the core could not be loaded afresh (ReloadCore)
    }
    const uint8_t epoch = static_cast<uint8_t>(block->epoch.load());
    const int64_t waiting = block->head.load() - block->frame.load();
    // Keep about two lines in hand, so one late message is not a stutter: after running dry, wait for two before
    // going on. One frame a call keeps pace with the owner; two when a few lines have piled up; eight when far
    // behind (just joined, or after a hitch), showing only the last.
    constexpr int64_t Band = 2;
    if (waiting == 0) flowing = false;
    else if (waiting >= Band) flowing = true;
    int64_t count = !flowing ? 0 : waiting > 30 ? 8 : waiting > Band + 2 ? 2 : 1;
    int ran = 0;
    for (; count > 0; --count) {
        const Line line = block->lines[block->frame.load() % LineCount];
        if (!block->epoch.load() || line.epoch != epoch) break; // the owner's game changed: wait for its new state
        CheckNow();
        Use(line);
        muteVideo = count > 1;
        RunFrame();
        ++ran;
    }
    muteVideo = false;
    if (ran > 1) block->extra.fetch_add(ran - 1);
    if (!ran) { block->stalls.fetch_add(1); ShowAgain(); }
    Sound(ran > 0);
}
}
