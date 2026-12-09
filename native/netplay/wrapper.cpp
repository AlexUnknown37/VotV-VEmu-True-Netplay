// The wrapper core: a libretro core that VEmu's emulator process loads in place of the real core (bsnes, fceumm...).
// It hands every call on to the real core, and for netplay decides when a frame runs and with which buttons
// (see netplay_block.h). With no shared block, or role Off, it behaves exactly like the real core, and the mod can
// switch a running game to Owner and back without a reload.
// Everything here runs on the one thread the frontend calls the core from.
#include "libretro.h"
#include "netplay_block.h"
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
uint16_t pads[2]{};            // the buttons the real core sees this frame
bool muteVideo = false;
std::vector<int16_t> sound;    // netplay: the sound of the frame just run (stereo pairs)
size_t soundFrames = 533;      // ... and how long a frame's sound is (the core's rate / fps; bsnes: 32040 Hz / 60.1)
bool flowing = false;          // guest: lines are being run (not waiting for the queue to fill)
std::vector<uint8_t> lastFrame; unsigned lastW = 0, lastH = 0; size_t lastPitch = 0; // shown again while waiting
unsigned bytesPerPixel = 2;    // libretro's default format is 0RGB1555
std::vector<uint8_t> scratch;  // netplay: the newest state saved for a check or for a joining player
int64_t loadedAt = -1;         // guest: the frame of the state it loaded last
int64_t savedAt = -1;          // the frame before which a state was last saved for a joining player

std::wstring Env(const wchar_t* name) {
    wchar_t value[1024];
    const DWORD size = GetEnvironmentVariableW(name, value, 1024);
    return size && size < 1024 ? std::wstring(value, size) : std::wstring();
}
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
    return true;
}

// ---- what the real core calls
bool Environment(unsigned command, void* data) {
    if (command == RETRO_ENVIRONMENT_SET_PIXEL_FORMAT && data) {
        const auto format = *static_cast<const retro_pixel_format*>(data);
        bytesPerPixel = format == RETRO_PIXEL_FORMAT_XRGB8888 ? 4 : 2;
    }
    // Every PC must run the core with the same options, and a game that turns into a netplay game keeps the ones
    // it was loaded with: with our mod there, always the core's own defaults.
    // shortcut: a player's own core options are ignored while true netplay is installed; send the owner's along
    // with the offer if players ask for them.
    if (block) {
        if (command == RETRO_ENVIRONMENT_GET_VARIABLE) { if (data) static_cast<retro_variable*>(data)->value = nullptr; return false; }
        if (command == RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE) { if (data) *static_cast<bool*>(data) = false; return true; }
    }
    return frontEnvironment ? frontEnvironment(command, data) : false;
}
void Video(const void* data, unsigned width, unsigned height, size_t pitch) {
    if (data && role != Off) { // keep it: a guest shows it again while it waits for the next line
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
    if (ran && !sound.empty()) soundFrames = sound.size() / 2; else sound.assign(soundFrames * 2, 0);
    if (frontBatch) frontBatch(sound.data(), sound.size() / 2);
    else if (frontSample) for (size_t i = 0; i + 1 < sound.size(); i += 2) frontSample(sound[i], sound[i + 1]);
    sound.clear();
}
// In a netplay game the wrapper polls once itself, before the frame. As a plain core it passes the real core's poll on.
void Poll() { if (role == Off && frontPoll) frontPoll(); }
int16_t Input(unsigned port, unsigned device, unsigned index, unsigned id) {
    if (role == Off) return frontInput ? frontInput(port, device, index, id) : 0;
    if ((device & RETRO_DEVICE_MASK) != RETRO_DEVICE_JOYPAD || index != 0 || port >= 2) return 0;
    if (id == RETRO_DEVICE_ID_JOYPAD_MASK) return static_cast<int16_t>(pads[port]);
    return id < 16 && (pads[port] >> id & 1) ? 1 : 0;
}

void NewEpoch() { if (role == Owner) block->epoch.fetch_add(1); } // what follows no longer continues the frames before
void RunFrame() { sound.clear(); real.run(); block->frame.fetch_add(1); }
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
    for (unsigned port = 0; port < 2; ++port) real.set_controller_port_device(port, RETRO_DEVICE_JOYPAD);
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
    role = Off; myId = 0;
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
    if (real.dll && role == Off) real.set_controller_port_device(port, device); // in netplay: two joypads on every PC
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
    if (role == Off) { real.run(); return; }
    if (frontPoll) frontPoll();
    muteVideo = false;
    if (role == Owner) {
        if (block->stateAsk.load()) { // the mod wants a state for a player who joins or fell out of step
            const size_t size = real.serialize_size();
            savedAt = block->frame.load();
            if (size && size <= StateMax && real.serialize(block->state, size)) {
                scratch.assign(block->state, block->state + size);
                block->stateSize = static_cast<uint32_t>(size); block->stateFrame = block->frame.load(); block->stateEpoch = block->epoch.load();
            } else block->stateSize = 0;
            block->stateDone.fetch_add(1); block->stateAsk.store(0); // in this order: a cleared ask means the count is up
        }
        CheckNow();
        const int64_t frame = block->frame.load();
        Line line{};
        for (unsigned port = 0; port < 2; ++port)
            for (unsigned id = 0; id < 16 && frontInput; ++id) // every digital button libretro has (L3/R3 too)
                if (frontInput(port, RETRO_DEVICE_JOYPAD, 0, id)) line.pad[port] |= static_cast<uint16_t>(1u << id);
        line.epoch = static_cast<uint8_t>(block->epoch.load());
        pads[0] = line.pad[0]; pads[1] = line.pad[1];
        block->lines[frame % LineCount] = line;
        block->head.store(frame + 1);
        RunFrame();
        Sound(true);
        return;
    }
    // guest
    if (block->stateAsk.load()) {
        // Another player's bytes: only a state of exactly this core's size goes into the core.
        const bool ok = block->stateSize && block->stateSize <= StateMax && block->stateSize == real.serialize_size()
            && real.unserialize(block->state, block->stateSize);
        if (ok) {
            loadedAt = block->stateFrame;
            block->checked.store(0); // the checks of the run that went wrong must not be compared with the owner's
            flowing = false;
            block->frame.store(block->stateFrame); block->head.store(block->stateFrame); block->epoch.store(block->stateEpoch);
        }
        else block->epoch.store(0); // run nothing until a state loads
        block->stateDone.fetch_add(1); block->stateAsk.store(0);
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
        pads[0] = line.pad[0]; pads[1] = line.pad[1];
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
