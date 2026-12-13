// Netplay test without the game: two small frontends (an owner and a guest), each in its own process and each
// loading the wrapper core, and this program in between playing our mod's part over a slow, delayed link.
//   netplay-test run <wrapper dll> <real core dll> <rom> <system dir> [frames] [runner [guest's rom or zip]]
// With "runner" the guest is not a second program but our mod's own runner (runner.h) inside this one, at the
// core's real speed, as a guest's game runs inside VotV.
// The owner plays 10,000 scripted frames, saves a state after every frame (as VEmu 1.x does for its rewind), loads a
// saved state and resets on the way; the guest joins late, gets one
// wrong line on purpose, and must end on the owner's frame with every state check equal but that one.
#include "libretro.h"
#include "netplay_api.h"
#include "session.h"
#include "runner.h"
#include "rom.h"
#include "options.h"
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <random>
#include <string>

namespace {
using namespace netplay;
using Clock = std::chrono::steady_clock;

// ---------------------------------------------------------------- a child: a frontend around the wrapper
struct Front {
    static inline std::string system;
    static inline bool owner = false;
    static inline unsigned call = 0;
    static inline std::mt19937 noise{7};
    static inline CoreDefaults defaults;
    static bool Environment(unsigned command, void* data) {
        defaults.Take(command, data); // as the wrapper: the core's own defaults (a test without the wrapper asks this frontend)
        static const bool logged = GetEnvironmentVariableW(L"VOTV_TEST_ENVLOG", nullptr, 0) != 0; // every request, for a core that will not start
        if (logged) std::printf("front: environment %u (%u)%s%s\n", command & 0xFFFF, command >> 16,
            command == RETRO_ENVIRONMENT_GET_VARIABLE ? " " : "", command == RETRO_ENVIRONMENT_GET_VARIABLE ? static_cast<retro_variable*>(data)->key : "");
        if (logged && command == RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS) // which libretro button is which on the console
            for (const auto* d = static_cast<const retro_input_descriptor*>(data); d->description; ++d)
                std::printf("front:   port %u device %u index %u id %u = %s\n", d->port, d->device, d->index, d->id, d->description);
        switch (command) {
        case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT: return true;
        case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
        case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY: *static_cast<const char**>(data) = system.c_str(); return true;
        case RETRO_ENVIRONMENT_GET_VARIABLE: {
            const bool known = defaults.Answer(static_cast<retro_variable*>(data), !GetEnvironmentVariableW(L"VOTV_TEST_CORE_DEFAULTS", nullptr, 0));
            if (logged) std::printf("front:   = %s\n", known ? static_cast<retro_variable*>(data)->value : "(none)");
            return known;
        }
        case RETRO_ENVIRONMENT_GET_PERF_INTERFACE: return CoreDefaults::Perf(static_cast<retro_perf_callback*>(data));
        case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE: *static_cast<bool*>(data) = false; return true;
        case RETRO_ENVIRONMENT_GET_CAN_DUPE: *static_cast<bool*>(data) = true; return true;
        case RETRO_ENVIRONMENT_SET_VARIABLES: case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
        case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO: case RETRO_ENVIRONMENT_SET_PERFORMANCE_LEVEL: return true;
        case RETRO_ENVIRONMENT_SET_HW_RENDER: std::printf("front: the core asked for the graphics card (refused)\n"); return false;
        // VOTV_TEST_OPTV2: take core options in their newer list, as VEmu 1.x does (our runner does not)
        case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
            if (!GetEnvironmentVariableW(L"VOTV_TEST_OPTV2", nullptr, 0)) return false;
            *static_cast<unsigned*>(data) = 2; return true;
        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2: case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL:
            return GetEnvironmentVariableW(L"VOTV_TEST_OPTV2", nullptr, 0) != 0;
        default: return false;
        }
    }
    static inline unsigned pictures = 0; // pictures the core gave (software ones)
    static void Video(const void* data, unsigned, unsigned, size_t) { if (data) ++pictures; }
    static inline size_t heard = 0; // sound frames in this retro_run call
    static void Sample(int16_t, int16_t) { ++heard; }
    static size_t Batch(const int16_t*, size_t frames) { heard += frames; return frames; }
    static inline unsigned polls = 0; // a frontend may read its controllers here: every frame must poll, netplay or not
    static void Poll() { ++polls; }
    static int16_t Input(unsigned port, unsigned device, unsigned index, unsigned id) {
        // Analog sticks (the N64's): the owner's are uneven numbers the wrapper must round the same way on every PC.
        if (device == RETRO_DEVICE_ANALOG && index < 2 && id < 2) {
            if (!owner) return static_cast<int16_t>(noise());
            uint32_t bits = (port * 4 + index * 2 + id + 1) * 0x9e3779b9u ^ (call / 12 * 0x85ebca6bu);
            bits ^= bits >> 16; bits *= 0x7feb352du; bits ^= bits >> 15;
            return call < 1500 ? 0 : static_cast<int16_t>(bits);
        }
        if (device != RETRO_DEVICE_JOYPAD || index != 0 || id >= 16) return 0;
        if (!owner) return static_cast<int16_t>(noise() & 1); // a guest's own buttons must never reach its game
        // The owner: start and confirm through the menus, then steer at random.
        uint32_t bits = (port + 1) * 0x9e3779b9u ^ (call / 12 * 0x85ebca6bu);
        bits ^= bits >> 16; bits *= 0x7feb352du; bits ^= bits >> 15;
        if (call < 1500) return (id == RETRO_DEVICE_ID_JOYPAD_START || id == RETRO_DEVICE_ID_JOYPAD_B) && call % 100 < 8 && (bits & 1) ? 1 : 0;
        return (bits >> id & 1) && id != RETRO_DEVICE_ID_JOYPAD_START && id != RETRO_DEVICE_ID_JOYPAD_SELECT ? 1 : 0;
    }
};
template <class F> F Symbol(HMODULE dll, const char* name) {
#pragma warning(suppress : 4191)
    return reinterpret_cast<F>(GetProcAddress(dll, name));
}
int Child(int argc, wchar_t** argv) { // child <wrapper> <rom> <system dir> <owner|guest> <frames> [...ignored, e.g. a fake --pipe]
    if (argc < 7) return 2;
    Front::owner = std::wstring(argv[5]) == L"owner";
    const unsigned frames = wcstoul(argv[6], nullptr, 10);
    { char text[1024]; WideCharToMultiByte(CP_UTF8, 0, argv[4], -1, text, 1024, nullptr, nullptr); Front::system = text; }
    HMODULE dll = LoadLibraryExW(argv[2], nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) { std::printf("child: cannot load the wrapper (%lu)\n", GetLastError()); return 3; }
    Symbol<void (*)(retro_environment_t)>(dll, "retro_set_environment")(Front::Environment);
    Symbol<void (*)(retro_video_refresh_t)>(dll, "retro_set_video_refresh")(Front::Video);
    Symbol<void (*)(retro_audio_sample_t)>(dll, "retro_set_audio_sample")(Front::Sample);
    Symbol<void (*)(retro_audio_sample_batch_t)>(dll, "retro_set_audio_sample_batch")(Front::Batch);
    Symbol<void (*)(retro_input_poll_t)>(dll, "retro_set_input_poll")(Front::Poll);
    Symbol<void (*)(retro_input_state_t)>(dll, "retro_set_input_state")(Front::Input);
    Symbol<void (*)()>(dll, "retro_init")();
    std::ifstream file(argv[3], std::ios::binary);
    std::vector<char> rom((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    char romPath[1024]; WideCharToMultiByte(CP_UTF8, 0, argv[3], -1, romPath, 1024, nullptr, nullptr);
    const retro_game_info game{romPath, rom.data(), rom.size(), nullptr};
    if (rom.empty() || !Symbol<bool (*)(const retro_game_info*)>(dll, "retro_load_game")(&game)) { std::printf("child: the ROM did not load\n"); return 4; }
    retro_system_av_info av{};
    Symbol<void (*)(retro_system_av_info*)>(dll, "retro_get_system_av_info")(&av);
    const double low = av.timing.sample_rate / 80, high = av.timing.sample_rate / 20; // a frame's sound: three quarters of a frame up to three frames (mgba's Game Boy core gives that much on frames with the screen off)
    const auto run = Symbol<void (*)()>(dll, "retro_run");
    const auto size = Symbol<size_t (*)()>(dll, "retro_serialize_size");
    const auto save = Symbol<bool (*)(void*, size_t)>(dll, "retro_serialize");
    const auto load = Symbol<bool (*)(const void*, size_t)>(dll, "retro_unserialize");
    const auto reset = Symbol<void (*)()>(dll, "retro_reset");
    wchar_t stopName[128]{}; // the event of the test that started this program: tests running side by side stay apart
    GetEnvironmentVariableW(L"VOTV_TEST_STOP", stopName, 128);
    HANDLE stop = OpenEventW(SYNCHRONIZE, FALSE, stopName);
    std::vector<uint8_t> kept, rewind;
    std::mt19937 pace{Front::owner ? 1u : 2u};
    unsigned uneven = 0;
    for (Front::call = 0; Front::owner ? Front::call < frames : WaitForSingleObject(stop, 0) != WAIT_OBJECT_0; ++Front::call) {
        if (Front::owner && Front::call == frames * 3 / 10) { kept.resize(size()); save(kept.data(), kept.size()); } // the player saves
        if (Front::owner && Front::call == frames * 45 / 100) load(kept.data(), kept.size());                       // ... loads that save
        if (Front::owner && Front::call == frames * 6 / 10) reset();                                                // ... and resets
        if (!Front::owner && Front::call == 200) { reset(); load(kept.data(), 0); }                                 // a guest's own reset or load is refused
        Front::heard = 0;
        run();
        if (Front::owner) { rewind.resize(size()); save(rewind.data(), rewind.size()); } // VEmu 1.x: a state after every frame, for its rewind
        if (!Front::owner && (Front::heard < low || Front::heard > high) && ++uneven <= 12) std::printf("child: call %u gave %zu sound frames\n", Front::call, Front::heard); // a guest: one frame of sound for every call
        const unsigned roll = pace() % 1000;
        if (roll < 2) Sleep(120);          // a hitch
        else if (roll < 400) Sleep(1);     // an uneven pace
    }
    if (uneven) std::printf("child: %u calls with no or too much sound\n", uneven);
    // The owner's first 300 frames run as a plain core, whose polls must be passed on (the real core itself skips
    // some while a game boots: 232 of 300 measured). Without them the count stays 300 short.
    const bool polled = Front::polls + 280 >= Front::call;
    if (!polled) std::printf("child: only %u polls in %u calls\n", Front::polls, Front::call);
    // The game itself gives a short frame now and then (seen: once, while it ran the wrong buttons): two are let through.
    return uneven > 2 ? 5 : polled ? 0 : 6;
}

// ---------------------------------------------------------------- the parent: our mod's part, and a link
struct Link { // ordered, about 150 KB/s, 20-40 ms late, and it refuses more than 5 KB waiting (as the real one must)
    std::deque<std::pair<Clock::time_point, Bytes>> queue;
    Clock::time_point free{}, last{};
    std::mt19937 jitter{3};
    size_t refused = 0, bytes = 0;
    bool Send(const Bytes& message) {
        const auto now = Clock::now();
        const auto start = std::max(now, free);
        const double waiting = std::chrono::duration<double>(start - now).count() * 150000;
        if (waiting + message.size() > 5000) { ++refused; return false; }
        free = start + std::chrono::microseconds(static_cast<long long>(message.size() / 150000.0 * 1e6));
        last = std::max(last, free + std::chrono::milliseconds(20 + jitter() % 20));
        queue.emplace_back(last, message); bytes += message.size();
        return true;
    }
    template <class F> void Deliver(F&& to) {
        while (!queue.empty() && queue.front().first <= Clock::now()) { to(queue.front().second); queue.pop_front(); }
    }
};
HANDLE Spawn(const std::wstring& line, const wchar_t* blockEnv) {
    SetEnvironmentVariableW(L"VOTV_NETPLAY_BLOCK", blockEnv); // null: the child finds the block from its command line
    STARTUPINFOW start{sizeof(start)};
    PROCESS_INFORMATION info{};
    std::wstring text = line;
    if (!CreateProcessW(nullptr, text.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &start, &info)) return nullptr;
    CloseHandle(info.hThread);
    return info.hProcess;
}
int failures = 0;
void Verdict(bool pass, const char* format, ...) {
    char text[512]; va_list args; va_start(args, format); std::vsnprintf(text, sizeof text, format, args); va_end(args);
    std::printf("%s  %s\n", pass ? "PASS" : "FAIL", text);
    failures += !pass;
}
int Run(int argc, wchar_t** argv) { // run <wrapper> <real core> <rom> <system dir> [frames]
    if (argc < 6) { std::printf("usage: netplay-test run <wrapper dll> <real core dll> <rom> <system dir> [frames]\n"); return 2; }
    const unsigned frames = argc > 6 ? wcstoul(argv[6], nullptr, 10) : 10000;
    wchar_t self[1024]; GetModuleFileNameW(nullptr, self, 1024);
    const DWORD pid = GetCurrentProcessId();
    const std::wstring guestName = L"Local\\votv_netplay_test_" + std::to_wstring(pid) + L"_guest";
    Block* ownerBlock = CreateBlock(BlockName(pid)); // the owner's child finds this one the way VEmu's child will
    Block* guestBlock = CreateBlock(guestName);
    if (!ownerBlock || !guestBlock) { std::printf("cannot create the shared blocks\n"); return 3; }
    guestBlock->role.store(Guest); // the owner starts as a plain game; netplay is switched on while it runs
    wcsncpy_s(ownerBlock->realCore, argv[3], _TRUNCATE); wcsncpy_s(guestBlock->realCore, argv[3], _TRUNCATE);
    const std::wstring stopName = L"Local\\votv_netplay_test_stop_" + std::to_wstring(pid);
    SetEnvironmentVariableW(L"VOTV_TEST_STOP", stopName.c_str()); // the children inherit it
    HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, stopName.c_str());
    const std::wstring base = L"\"" + std::wstring(self) + L"\" child \"" + argv[2] + L"\" \"" + argv[4] + L"\" \"" + argv[5] + L"\" ";
    HANDLE ownerChild = Spawn(base + L"owner " + std::to_wstring(frames) + L" --pipe \\\\.\\pipe\\lcpp_" + std::to_wstring(pid) + L"_1", nullptr);
    if (!ownerChild) { std::printf("cannot start the owner\n"); return 3; }
    HANDLE guestChild = nullptr;
    const bool inProcess = argc > 7 && std::wstring(argv[7]) == L"runner";
    const std::wstring guestRom = argc > 8 ? argv[8] : argv[4];
    Runner runner;
    std::atomic<unsigned> pictures{0}, sounds{0}, uneven{0};
    bool joined = false;

    OwnerSide owner(ownerBlock);
    GuestSide guest(guestBlock);
    Link down, up; // owner to guest, guest to owner
    const int64_t joinAt = frames * 16 / 100, spoilAt = frames * 25 / 100;
    bool spoiled = false;
    int spoilLeft = 30; // lines to spoil: half a second of wrong buttons, so the game surely takes another course
    int comparedAtSpoil = 0, mismatchesBefore = 0;
    int64_t worstLag = 0;
    const auto began = Clock::now();
    auto ownerGone = Clock::time_point::max();
    for (;;) {
        if (ownerBlock->role.load() == Off && ownerBlock->runs.load() >= 300) ownerBlock->role.store(Owner);
        const int64_t at = ownerBlock->frame.load();
        if (!joined && at >= joinAt) {
            joined = true;
            if (inProcess) {
                Runner::Setup setup;
                setup.wrapper = argv[2]; setup.block = guestName;
                char text[1024]; WideCharToMultiByte(CP_UTF8, 0, argv[5], -1, text, 1024, nullptr, nullptr); setup.system = text;
                setup.rom = [&](std::string& path, std::string& error, const std::string& extensions) { return RomBytes(guestRom, error, extensions, &path); };
                setup.picture = [&](const uint8_t*) { ++pictures; };
                setup.sound = [&](const int16_t*, size_t count, double rate) {
                    ++sounds;
                    if ((count < rate / 80 || count > rate / 20) && ++uneven <= 12) std::printf("runner: call %u gave %zu sound frames at %.0f Hz\n", sounds.load(), count, rate);
                };
                runner.Start(std::move(setup));
            } else {
                guestChild = Spawn(base + L"guest 0", guestName.c_str());
                if (!guestChild) { std::printf("cannot start the guest\n"); return 3; }
            }
            owner.Join(1);
        }
        owner.Tick([&](int, const Bytes& message) { return down.Send(message); });
        down.Deliver([&](Bytes& message) {
            // by the lines' own frame: a guest catching up on a big state (N64) gets the owner's frame 2500 much later
            if (spoilLeft > 0 && message[0] == 'L' && wire::Get<uint32_t>(message, 5) >= spoilAt && guestBlock->epoch.load() == ownerBlock->epoch.load()) {
                if (!spoiled) { spoiled = true; comparedAtSpoil = guest.compared; mismatchesBefore = guest.mismatches; std::printf("wrong lines from frame %u on (game state %u)\n", wire::Get<uint32_t>(message, 5), guestBlock->epoch.load()); }
                for (int i = 0; i < message[9] && spoilLeft > 0; ++i, --spoilLeft) { message[10 + i * LineBytes] ^= 0xFF; message[11 + i * LineBytes] ^= 0x0F; } // wrong buttons, on purpose
            }
            guest.Receive(message);
        });
        guest.Tick([&](const Bytes& message) { return up.Send(message); });
        up.Deliver([&](Bytes& message) { owner.Receive(1, message); });
        if (owner.Live(1) && guestBlock->epoch.load() == ownerBlock->epoch.load()) worstLag = std::max(worstLag, at - guestBlock->frame.load());
        if (ownerGone == Clock::time_point::max() && WaitForSingleObject(ownerChild, 0) == WAIT_OBJECT_0) ownerGone = Clock::now();
        if (ownerGone != Clock::time_point::max()) { // the owner finished: give the guest time to run what is left
            if (guestBlock->frame.load() == ownerBlock->frame.load() && down.queue.empty()) break;
            if (Clock::now() - ownerGone > std::chrono::seconds(20)) break;
        }
        if (Clock::now() - began > std::chrono::minutes(10)) break;
        Sleep(1);
    }
    SetEvent(stop);
    if (guestChild) WaitForSingleObject(guestChild, 5000);
    DWORD ownerExit = 99, guestExit = 99;
    GetExitCodeProcess(ownerChild, &ownerExit);
    if (guestChild) GetExitCodeProcess(guestChild, &guestExit);
    if (inProcess) {
        const long long calls = guestBlock->runs.load();
        const bool ran = runner.Now() == Runner::Running;
        if (!ran) std::printf("runner: %s\n", runner.Error().c_str());
        runner.Stop();
        guestExit = !ran ? 4 : uneven.load() > 2 ? 5 : 0;
        Verdict(ran && pictures.load() > 100 && std::llabs(static_cast<long long>(sounds.load()) - calls) <= 2,
            "the runner inside this program showed pictures and gave one piece of sound a call (%u pictures, %u sounds, %lld calls)", pictures.load(), sounds.load(), calls);
    }

    const double seconds = std::chrono::duration<double>(Clock::now() - began).count();
    std::printf("owner: %lld frames, epoch %u.  guest: frame %lld, epoch %u, %lld calls, %lld waited, %lld catch-up frames\n",
        static_cast<long long>(ownerBlock->frame.load()), ownerBlock->epoch.load(), static_cast<long long>(guestBlock->frame.load()),
        guestBlock->epoch.load(), static_cast<long long>(guestBlock->runs.load()), static_cast<long long>(guestBlock->stalls.load()),
        static_cast<long long>(guestBlock->extra.load()));
    std::printf("link: %.0f KB to the guest in %.0f s (%.1f KB/s), %zu sends refused and tried again; guest at most %lld frames behind while in step\n",
        down.bytes / 1000.0, seconds, down.bytes / 1000.0 / seconds, down.refused, static_cast<long long>(worstLag));
    for (const auto& [epoch, frame] : guest.differed) std::printf("differed: game state %u, frame %lld\n", epoch, static_cast<long long>(frame));
    Verdict(ownerExit == 0 && guestExit == 0, "both programs ended normally, the guest with one frame of sound for every call (owner %lu, guest %lu)", ownerExit, guestExit);
    Verdict(ownerBlock->frame.load() > frames - 500 && ownerBlock->frame.load() <= frames - 300, "netplay was switched on in the running game after about 300 frames (%lld netplay frames of %u)", static_cast<long long>(ownerBlock->frame.load()), frames);
    Verdict(guestBlock->frame.load() == ownerBlock->frame.load(), "the guest ended on the owner's frame");
    Verdict(ownerBlock->epoch.load() == 3 && guestBlock->epoch.load() == 3, "the guest followed the owner's loaded save and reset (three game states)");
    Verdict(spoiled && guest.mismatches == mismatchesBefore + 1, "the wrong lines were noticed once, and nothing else differed (%d differences in all, %d before the wrong lines)", guest.mismatches, mismatchesBefore);
    Verdict(guest.compared - comparedAtSpoil >= 20, "state checks compared equal after the repair (%d checks in all, %d after the wrong line)", guest.compared, guest.compared - comparedAtSpoil);
    Verdict(!guest.failed, "the guest was never sent back to the video way");
    std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
}

// probe <core> <rom> <system dir> <frame> <count>: does saving the state change the core? Runs 900 scripted frames,
// saves `count` extra times before `frame`, and prints the state hash at frames 600, 660, 720, 780. Start the
// variants in the same second: the core seeds its random generator from the clock at power-on.
int Probe(int argc, wchar_t** argv) {
    if (argc < 7) return 2;
    Front::owner = true;
    { char text[1024]; WideCharToMultiByte(CP_UTF8, 0, argv[4], -1, text, 1024, nullptr, nullptr); Front::system = text; }
    HMODULE dll = LoadLibraryExW(argv[2], nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) return 3;
    Symbol<void (*)(retro_environment_t)>(dll, "retro_set_environment")(Front::Environment);
    Symbol<void (*)(retro_video_refresh_t)>(dll, "retro_set_video_refresh")(Front::Video);
    Symbol<void (*)(retro_audio_sample_t)>(dll, "retro_set_audio_sample")(Front::Sample);
    Symbol<void (*)(retro_audio_sample_batch_t)>(dll, "retro_set_audio_sample_batch")(Front::Batch);
    Symbol<void (*)(retro_input_poll_t)>(dll, "retro_set_input_poll")(Front::Poll);
    Symbol<void (*)(retro_input_state_t)>(dll, "retro_set_input_state")(Front::Input);
    Symbol<void (*)()>(dll, "retro_init")();
    std::ifstream file(argv[3], std::ios::binary);
    std::vector<char> rom((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    const retro_game_info game{"probe.sfc", rom.data(), rom.size(), nullptr};
    if (rom.empty() || !Symbol<bool (*)(const retro_game_info*)>(dll, "retro_load_game")(&game)) return 4;
    const auto run = Symbol<void (*)()>(dll, "retro_run");
    const auto size = Symbol<size_t (*)()>(dll, "retro_serialize_size");
    const auto save = Symbol<bool (*)(void*, size_t)>(dll, "retro_serialize");
    const unsigned at = wcstoul(argv[5], nullptr, 10), count = wcstoul(argv[6], nullptr, 10);
    std::vector<uint8_t> state(size());
    std::string out = "extra saves " + std::to_string(count) + " before frame " + std::to_string(at) + ":";
    for (Front::call = 0; Front::call < 900; ++Front::call) {
        if (Front::call == at) for (unsigned i = 0; i < count; ++i) save(state.data(), state.size());
        if (Front::call >= 600 && Front::call % 60 == 0) {
            save(state.data(), state.size());
            char text[32]; std::snprintf(text, sizeof text, " %016llx", static_cast<unsigned long long>(HashBytes(state.data(), state.size())));
            out += text;
        }
        run();
    }
    std::printf("%s\n", out.c_str());
    if (argc > 7) std::ofstream(argv[7], std::ios::binary).write(reinterpret_cast<const char*>(state.data()), static_cast<std::streamsize>(state.size())); // the last state, to compare two runs
    return 0;
}

// replay <core> <rom> <system dir> [frames] [load|reset|fresh]: does a loaded state play on exactly as the game did?
// Runs to frame 600, saves, runs on, loads that save and runs the same frames again with the same buttons. Prints,
// once a second, the hash of the whole state and of what netplay compares (GameHash) for both passes: a compared
// part that stays equal while the state differs means the state holds something that is not the game.
// "load" and "reset": the save is taken the moment after the player loaded a state or reset, as the owner's PC saves
// one for a guest then. "fresh": the second pass runs in a second copy of the core that never ran before, as a
// guest's does.
struct ReplayCore {
    void (*run)(); size_t (*size)(); bool (*save)(void*, size_t); bool (*load)(const void*, size_t); void (*reset)();
    void* (*memory)(unsigned); size_t (*memorySize)(unsigned);
};
// Where a core crashed: its module and the offset in it, printed by the test instead of a silent exit.
int Where(EXCEPTION_POINTERS* info) {
    const void* at = info->ExceptionRecord->ExceptionAddress;
    if (!at) { // a call through a null pointer: name the caller instead (the return address on top of the stack)
        std::printf("crash: a null function was called from ");
        at = *reinterpret_cast<void* const*>(info->ContextRecord->Rsp);
    }
    HMODULE module = nullptr; wchar_t name[MAX_PATH] = L"?";
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(at), &module)) GetModuleFileNameW(module, name, MAX_PATH);
    std::printf("crash %08lx in %ls at +0x%llx\n", info->ExceptionRecord->ExceptionCode, name,
        static_cast<unsigned long long>(static_cast<const char*>(at) - reinterpret_cast<const char*>(module)));
    return EXCEPTION_EXECUTE_HANDLER;
}
bool Guarded(void (*init)(), bool (*load)(const retro_game_info*), const retro_game_info* game) {
    __try { init(); return load(game); } __except (Where(GetExceptionInformation())) { return false; }
}
bool OpenReplayCore(const std::wstring& path, const retro_game_info& game, ReplayCore& core) {
    HMODULE dll = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) return false;
    Symbol<void (*)(retro_environment_t)>(dll, "retro_set_environment")(Front::Environment);
    Symbol<void (*)(retro_video_refresh_t)>(dll, "retro_set_video_refresh")(Front::Video);
    Symbol<void (*)(retro_audio_sample_t)>(dll, "retro_set_audio_sample")(Front::Sample);
    Symbol<void (*)(retro_audio_sample_batch_t)>(dll, "retro_set_audio_sample_batch")(Front::Batch);
    Symbol<void (*)(retro_input_poll_t)>(dll, "retro_set_input_poll")(Front::Poll);
    Symbol<void (*)(retro_input_state_t)>(dll, "retro_set_input_state")(Front::Input);
    if (!Guarded(Symbol<void (*)()>(dll, "retro_init"), Symbol<bool (*)(const retro_game_info*)>(dll, "retro_load_game"), &game)) return false;
    core = {Symbol<void (*)()>(dll, "retro_run"), Symbol<size_t (*)()>(dll, "retro_serialize_size"),
        Symbol<bool (*)(void*, size_t)>(dll, "retro_serialize"), Symbol<bool (*)(const void*, size_t)>(dll, "retro_unserialize"),
        Symbol<void (*)()>(dll, "retro_reset"), Symbol<void* (*)(unsigned)>(dll, "retro_get_memory_data"),
        Symbol<size_t (*)(unsigned)>(dll, "retro_get_memory_size")};
    return true;
}
int Replay(int argc, wchar_t** argv) {
    if (argc < 5) return 2;
    Front::owner = true;
    { char text[1024]; WideCharToMultiByte(CP_UTF8, 0, argv[4], -1, text, 1024, nullptr, nullptr); Front::system = text; }
    const unsigned frames = argc > 5 ? wcstoul(argv[5], nullptr, 10) : 600;
    const std::wstring after = argc > 6 ? argv[6] : L"";
    std::ifstream file(argv[3], std::ios::binary);
    std::vector<char> rom((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    char romPath[1024]; WideCharToMultiByte(CP_UTF8, 0, argv[3], -1, romPath, 1024, nullptr, nullptr);
    const retro_game_info game{romPath, rom.data(), rom.size(), nullptr};
    ReplayCore one{}, two{};
    if (rom.empty() || !OpenReplayCore(argv[2], game, one)) return 4;
    const auto hashes = [](const ReplayCore& core) {
        std::vector<uint8_t> state(core.size());
        core.save(state.data(), state.size());
        return std::make_pair(HashBytes(state.data(), state.size()), GameHash(core.memory, core.memorySize, state.data(), state.size()));
    };
    for (Front::call = 0; Front::call < 600; ++Front::call) one.run();
    std::vector<uint8_t> kept(one.size());
    if (after == L"load") {
        one.save(kept.data(), kept.size());
        for (; Front::call < 900; ++Front::call) one.run();
        one.load(kept.data(), kept.size());
    } else if (after == L"reset") one.reset();
    one.save(kept.data(), kept.size());
    const auto* saveBytes = static_cast<const uint8_t*>(one.memory(RETRO_MEMORY_SAVE_RAM));
    const uint64_t saveBefore = saveBytes ? HashBytes(saveBytes, one.memorySize(RETRO_MEMORY_SAVE_RAM)) : 0;
    std::vector<std::pair<uint64_t, uint64_t>> first, second;
    const auto began = std::chrono::steady_clock::now();
    const unsigned picturesBefore = Front::pictures;
    for (Front::call = 600; Front::call < 600 + frames; ++Front::call) {
        one.run();
        if (Front::call % 60 == 59) first.push_back(hashes(one));
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    std::vector<uint8_t> packed(mz_compressBound(static_cast<mz_ulong>(kept.size())));
    mz_ulong packedSize = static_cast<mz_ulong>(packed.size());
    mz_compress2(packed.data(), &packedSize, kept.data(), static_cast<mz_ulong>(kept.size()), 1);
    std::printf("speed: %.1f frames a second (with a state saved every 60), %u pictures; the state packs to %lu bytes\n",
        frames / seconds, Front::pictures - picturesBefore, static_cast<unsigned long>(packedSize));
    two = one;
    if (after == L"fresh") { // the same file under its own name in a folder of its own: Windows loads it a second time
        wchar_t temp[MAX_PATH + 1]{};
        GetTempPathW(MAX_PATH + 1, temp);
        const std::filesystem::path folder = std::filesystem::path(temp) / (L"votv-replay-" + std::to_wstring(GetCurrentProcessId()));
        std::error_code failed;
        std::filesystem::create_directories(folder, failed);
        const std::filesystem::path copy = folder / std::filesystem::path(argv[2]).filename();
        std::filesystem::copy_file(argv[2], copy, std::filesystem::copy_options::overwrite_existing, failed);
        if (failed || !OpenReplayCore(copy.wstring(), game, two)) { std::printf("the second copy of the core did not start\n"); return 4; }
    }
    if (after == L"fresh") std::printf("the fresh core's state size before its first frame: %zu (the running core's: %zu)\n", two.size(), kept.size());
    if (!two.load(kept.data(), kept.size())) { // as the wrapper does for a guest: one frame first, then again
        two.run();
        std::printf(two.load(kept.data(), kept.size()) ? "the core took the state only after one frame\n" : "the core refused the state\n");
    }
    // The game's save memory (cartridge battery, N64 EEPROM): if the run wrote it and a loaded state does not bring
    // the old one back, it is outside the state, and two PCs whose save memories differ play differently.
    const auto saveHash = [](const ReplayCore& core) { const auto* bytes = static_cast<const uint8_t*>(core.memory(RETRO_MEMORY_SAVE_RAM)); return bytes ? HashBytes(bytes, core.memorySize(RETRO_MEMORY_SAVE_RAM)) : 0; };
    std::printf("save memory: %zu bytes, %s during the first pass, %s\n", one.memorySize(RETRO_MEMORY_SAVE_RAM),
        saveBefore != saveHash(one) ? "written" : "not written", saveHash(two) == saveBefore ? "as it was before after the load" : "NOT as it was before after the load");
    for (Front::call = 600; Front::call < 600 + frames; ++Front::call) {
        two.run();
        if (Front::call % 60 == 59) second.push_back(hashes(two));
    }
    int stateDiffers = 0, ramDiffers = 0;
    for (size_t i = 0; i < first.size(); ++i) { stateDiffers += first[i].first != second[i].first; ramDiffers += first[i].second != second[i].second; }
    std::printf("state size %zu, RAM size %zu: of %zu checks the state differed in %d, what netplay compares in %d\n",
        kept.size(), one.memorySize(RETRO_MEMORY_SYSTEM_RAM), first.size(), stateDiffers, ramDiffers);
    return ramDiffers ? 1 : 0;
}

// hold <game pid> <real core> [seconds]: lab tool, for a real game with VEmu before our mod has its netplay part.
// Makes the shared block for that game, and once the wrapper runs there switches it to Owner (netplay on in the
// running game), asks for a saved state, and switches back. Prints one line a second, with the frame counter of
// VEmu's own picture block to show the picture keeps coming.
int Hold(int argc, wchar_t** argv) {
    if (argc < 4) return 2;
    const DWORD pid = wcstoul(argv[2], nullptr, 10);
    const int seconds = argc > 4 ? _wtoi(argv[4]) : 70;
    Block* block = CreateBlock(BlockName(pid));
    if (!block) { std::printf("cannot create the block\n"); return 3; }
    wcsncpy_s(block->realCore, argv[3], _TRUNCATE);
    block->role.store(Off);
    HANDLE game = OpenProcess(SYNCHRONIZE, FALSE, pid);
    int alive = 0; // seconds the wrapper has been seen running
    int64_t lastRuns = 0, lastFrame = 0; uint64_t lastPicture = 0;
    for (int t = 0; t < seconds && !(game && WaitForSingleObject(game, 0) == WAIT_OBJECT_0); ++t) {
        uint64_t picture = 0; unsigned w = 0, h = 0; int child = 0;
        for (int n = 32; n >= 1 && !child; --n) { // VEmu's picture block of its newest child
            const std::wstring name = L"Local\\lcpp_" + std::to_wstring(pid) + L"_" + std::to_wstring(n) + L"_video_meta";
            if (HANDLE map = OpenFileMappingW(FILE_MAP_READ, FALSE, name.c_str())) {
                if (const auto* meta = static_cast<const uint8_t*>(MapViewOfFile(map, FILE_MAP_READ, 0, 0, 16))) {
                    std::memcpy(&picture, meta, 8); std::memcpy(&w, meta + 8, 4); std::memcpy(&h, meta + 12, 4);
                    UnmapViewOfFile(meta); child = n;
                }
                CloseHandle(map);
            }
        }
        const int64_t runs = block->runs.load(), frame = block->frame.load();
        if (block->current.load() && runs != lastRuns) ++alive;
        if (alive == 10) block->role.store(Owner);
        if (alive == 25) block->stateAsk.store(1);
        if (alive == 40) block->role.store(Off);
        std::printf("t=%2d role=%d game#%u calls/s=%lld netplay frames/s=%lld frame=%lld lines=%lld epoch=%u states=%d size=%u | VEmu child %d: %ux%u, pictures/s=%llu\n",
            t, block->role.load(), block->current.load(), static_cast<long long>(runs - lastRuns), static_cast<long long>(frame - lastFrame),
            static_cast<long long>(frame), static_cast<long long>(block->head.load()), block->epoch.load(), block->stateDone.load(),
            block->stateSize, child, w, h, static_cast<unsigned long long>(picture - lastPicture));
        std::fflush(stdout);
        lastRuns = runs; lastFrame = frame; lastPicture = picture;
        Sleep(1000);
    }
    return 0;
}

// connect <true-netplay.dll>: the mod's DLL as Folder Sync loads it, without a game. Another version must leave the
// table alone; the right one fills it, and an idle mod answers every call without a console, a guest or a crash.
int Connect(int argc, wchar_t** argv) {
    if (argc < 3) return 2;
    const HMODULE dll = LoadLibraryExW(argv[2], nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto connect = dll ? reinterpret_cast<netplay_api::Connect>(GetProcAddress(dll, "netplay_connect")) : nullptr;
    if (!connect) { std::printf("FAIL  cannot load the DLL or find netplay_connect (%lu)\n", GetLastError()); return 1; }
    static bool wanted = false, ignore = false; static int told = 0; static int cleared = 0;
    static std::vector<std::string> needs;
    static std::wstring emulation = L"C:\\nowhere\\VEmu";
    static const netplay_api::Host host{
        [](const char* text) { std::printf("  log: %s\n", text); },
        [](wchar_t* out, size_t count) -> size_t { if (count <= emulation.size()) return 0; wmemcpy(out, emulation.c_str(), emulation.size() + 1); return emulation.size(); },
        [](const wchar_t*, char*) { return false; },
        [] { return wanted; },
        [](const char*) { ++told; },
        [](int, const uint8_t*, int, int) {},
        [] { return 0; },
        [](const int16_t*, size_t, double) {},
        [] {},
        [](int* waiting, int* gaps) { *waiting = *gaps = 0; },
        [](int, const uint8_t*, size_t) { return false; },
        [](const uint8_t*, size_t) { return false; },
        [](int owner, const char* kind, const char* path, const char* hash, uint64_t) {
            needs.push_back(std::to_string(owner) + "|" + (kind ? kind : "") + "|" + (path ? path : "") + "|" + (hash ? hash : ""));
        },
        [] { ++cleared; },
        [] { return ignore; },
    };
    int failed = 0;
    const auto check = [&](bool pass, const char* what) { std::printf("%s  %s\n", pass ? "PASS" : "FAIL", what); failed += !pass; };
    netplay_api::Mod mod{};
    check(connect(netplay_api::Version + 1, &host, &mod) == netplay_api::Version && !mod.tick, "another version is refused and the table left empty");
    check(connect(netplay_api::Version, &host, &mod) == netplay_api::Version && mod.tick && mod.line && mod.console, "the right version fills the table");
    if (!mod.tick) return 1;
    netplay_api::Offer offer{};
    char line[64] = "x";
    mod.tick(); mod.console("", ""); mod.reset(); mod.guest(1, true); mod.guest(9, true); mod.fromGuest(7, nullptr, 0); mod.fromOwner(nullptr, 0); mod.play(-1, nullptr); mod.tick();
    check(!mod.mine(&offer) && !mod.live() && !mod.showing() && !mod.busy(), "idle: no offer, nothing running");
    check(mod.line(true, line, sizeof line) == 0 && line[0] == 0, "idle: no status line for the owner");
    wanted = true; mod.console("C:\\nowhere\\game.sfc", "C:\\nowhere\\VEmu\\cores\\other.dll"); mod.tick();
    check(mod.line(true, line, 8) == 7 && line[7] == 0, "a status line is cut to the caller's room");
    check(!mod.mine(&offer) && told == 0, "a game on a file that is no libretro core is neither offered nor loaded again");
    // A core whose description says it draws with the graphics card (the N64 ones) is shared as video.
    wchar_t temp[MAX_PATH + 1]{};
    GetTempPathW(MAX_PATH + 1, temp);
    emulation = std::wstring(temp) + L"votv-netplay-test-" + std::to_wstring(GetCurrentProcessId());
    std::filesystem::create_directories(emulation + L"\\cores\\info");
    std::ofstream(emulation + L"\\cores\\info\\n64_libretro.info") << "display_name = \"N64\"\r\nhw_render = \"true\"\r\n";
    char core[1024]{}, full[256]{};
    WideCharToMultiByte(CP_UTF8, 0, (emulation + L"\\cores\\n64_libretro.dll").c_str(), -1, core, sizeof core, nullptr, nullptr);
    mod.console("C:\\nowhere\\game.z64", core); mod.tick();
    mod.line(true, full, sizeof full);
    check(!mod.mine(&offer) && told == 0 && std::string(full).find("graphics card") != std::string::npos, "a core that draws with the graphics card is shared as video");
    // Missing exact core, BIOS/system file, and ROM must all be reported to Folder Sync for explicit sync prompting.
    needs.clear(); cleared = 0;
    netplay_api::Offer req{};
    const std::string hRom(64, 'a'), hCore(64, 'b'), hBios(64, 'c');
    strncpy_s(req.rom, hRom.c_str(), _TRUNCATE); strncpy_s(req.core, hCore.c_str(), _TRUNCATE);
    req.size = 12345; strncpy_s(req.coreFile, "mgba_libretro.dll", _TRUNCATE);
    strncpy_s(req.bios, ("gba_bios.bin=" + hBios).c_str(), _TRUNCATE);
    mod.play(0, &req);
    for (int i = 0; i < 40 && needs.size() < 3; ++i) { Sleep(25); mod.tick(); }
    mod.tick();
    const bool hasCoreNeed = std::any_of(needs.begin(), needs.end(), [&](const std::string& s) { return s == "0|core|Cores/mgba_libretro.dll|" + hCore; });
    const bool hasBiosNeed = std::any_of(needs.begin(), needs.end(), [&](const std::string& s) { return s == "0|bios|System/gba_bios.bin|" + hBios; });
    const bool hasRomNeed = std::any_of(needs.begin(), needs.end(), [&](const std::string& s) { return s == "0|rom||" + hRom; });
    check(hasCoreNeed && hasBiosNeed && hasRomNeed && !mod.live(), "missing core, BIOS and ROM all ask Folder Sync for exact sync and stay on video");
    needs.clear();
    mod.retry();
    mod.play(0, &req);
    for (int i = 0; i < 40 && needs.size() < 3; ++i) { Sleep(25); mod.tick(); }
    mod.tick();
    check(needs.size() >= 3, "retry clears gaveUp and re-checks exact files");
    mod.play(-1, nullptr);
    check(cleared > 0, "leaving the seat clears pending sync prompts");
    // Force join (ignore file checks): accepts a core with a different hash, skips missing BIOS, and matches ROM by stem.
    std::filesystem::create_directories(emulation + L"\\roms\\gba");
    std::ofstream(emulation + L"\\cores\\mgba_libretro.dll", std::ios::binary) << "not a real dll, wrong hash";
    std::ofstream(emulation + L"\\roms\\gba\\MyGame.gba", std::ios::binary) << "different rom bytes";
    strncpy_s(req.romName, "MyGame.zip", _TRUNCATE);
    needs.clear(); ignore = true;
    mod.play(0, &req);
    for (int i = 0; i < 40; ++i) { Sleep(25); mod.tick(); mod.line(false, full, sizeof full); if (std::string(full).find("did not work") != std::string::npos) break; }
    // Passes prepare (zero sync prompts!) and only fails later when LoadLibrary tries to load our dummy core file.
    check(needs.empty() && std::string(full).find("need exact") == std::string::npos, "force join ignores core/BIOS/ROM hash mismatches and matches ROM by stem");
    ignore = false;
    mod.play(-1, nullptr);
    std::error_code gone;
    std::filesystem::remove_all(emulation, gone);
    return failed != 0;
}

int wmain(int argc, wchar_t** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0); // a crashing core loses nothing printed
    SetUnhandledExceptionFilter([](EXCEPTION_POINTERS* info) -> LONG { Where(info); return EXCEPTION_CONTINUE_SEARCH; });
    if (argc > 1 && std::wstring(argv[1]) == L"connect") return Connect(argc, argv);
    if (argc > 1 && std::wstring(argv[1]) == L"hold") return Hold(argc, argv);
    if (argc > 1 && std::wstring(argv[1]) == L"probe") return Probe(argc, argv);
    if (argc > 1 && std::wstring(argv[1]) == L"replay") return Replay(argc, argv);
    if (argc > 1 && std::wstring(argv[1]) == L"child") return Child(argc, argv);
    if (argc > 1 && std::wstring(argv[1]) == L"run") return Run(argc, argv);
    std::printf("usage: netplay-test run <wrapper dll> <real core dll> <rom> <system dir> [frames]\n");
    return 2;
}
