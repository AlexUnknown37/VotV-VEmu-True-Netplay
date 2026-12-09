// A guest's own emulator: one thread that loads our wrapper core (and through it the player's real core) inside
// this process and calls it at the core's own speed. What each call runs is the wrapper's business
// (netplay_block.h, role Guest); this only gives it a clock, and hands on the picture and the sound.
// shortcut: one Runner at a time in a process (libretro's callbacks carry no pointer), so one netplay game a PC.
// shortcut: the core runs inside the game's process, so a core that crashes takes the game with it; give it its own
// process (as VEmu does) if that is ever seen.
#pragma once
#include "libretro.h"
#include <windows.h>
#include <mmsystem.h>
#include <atomic>
#include <chrono>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace netplay {
class Runner {
public:
    static constexpr int Width = 512, Height = 448; // every picture is scaled to this, so the TV's texture never changes size
    struct Setup {
        std::wstring wrapper, block; // our wrapper core's file; the name of the shared block (role Guest)
        std::string system;          // the core's system folder (chip files), UTF-8
        // All four are called on the runner's thread.
        std::function<std::vector<uint8_t>(std::string& path, std::string& error)> rom; // the game's bytes and its file name
        std::function<void(const uint8_t* bgra)> picture;                               // Width x Height, alpha 255
        std::function<void(const int16_t* stereo, size_t frames, double rate)> sound;   // the sound of one call
        std::function<void()> ended;                                                    // last call before the thread ends
    };
    enum State { Idle, Loading, Running, Failed };
    ~Runner() { Stop(); }
    void Start(Setup next) {
        Stop();
        setup = std::move(next);
        { std::lock_guard lock(mutex); error.clear(); }
        state.store(Loading); stop.store(false);
        thread = std::thread([this] { Work(); });
    }
    void Stop() {
        stop.store(true);
        if (thread.joinable()) thread.join();
        state.store(Idle);
    }
    State Now() const { return state.load(); }
    std::string Error() const { std::lock_guard lock(mutex); return error; }

private:
    Setup setup;
    std::thread thread;
    std::atomic<bool> stop{false};
    std::atomic<State> state{Idle};
    mutable std::mutex mutex;
    std::string error;
    std::vector<uint8_t> frame;
    std::vector<int16_t> samples; // from a core that hands its sound over one sample at a time
    retro_pixel_format format = RETRO_PIXEL_FORMAT_0RGB1555;
    double rate = 32040.5;
    static inline Runner* active = nullptr;

    void Fail(const std::string& why) { { std::lock_guard lock(mutex); error = why; } state.store(Failed); }
    static bool Environment(unsigned command, void* data) {
        switch (command) {
        case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT: {
            const auto wanted = *static_cast<const retro_pixel_format*>(data);
            if (wanted != RETRO_PIXEL_FORMAT_XRGB8888 && wanted != RETRO_PIXEL_FORMAT_RGB565) return false;
            active->format = wanted;
            return true;
        }
        case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
        case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY: *static_cast<const char**>(data) = active->setup.system.c_str(); return true;
        case RETRO_ENVIRONMENT_GET_VARIABLE: static_cast<retro_variable*>(data)->value = nullptr; return false;
        case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE: *static_cast<bool*>(data) = false; return true;
        case RETRO_ENVIRONMENT_GET_CAN_DUPE: *static_cast<bool*>(data) = true; return true;
        case RETRO_ENVIRONMENT_SET_VARIABLES: case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
        case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO: case RETRO_ENVIRONMENT_SET_PERFORMANCE_LEVEL: return true;
        default: return false;
        }
    }
    static void Video(const void* data, unsigned width, unsigned height, size_t pitch) {
        Runner& r = *active;
        // shortcut: a core that keeps libretro's old default picture format (15-bit) shows nothing; bsnes asks for 32-bit.
        if (!data || !width || !height || r.format == RETRO_PIXEL_FORMAT_0RGB1555 || !r.setup.picture) return;
        r.frame.resize(size_t(Width) * Height * 4);
        auto* out = reinterpret_cast<uint32_t*>(r.frame.data());
        for (unsigned y = 0; y < Height; ++y) {
            const auto* row = static_cast<const uint8_t*>(data) + size_t(y * height / Height) * pitch;
            for (unsigned x = 0; x < Width; ++x) {
                const unsigned from = x * width / Width;
                if (r.format == RETRO_PIXEL_FORMAT_XRGB8888) { uint32_t pixel; std::memcpy(&pixel, row + from * 4, 4); *out++ = pixel | 0xFF000000u; }
                else {
                    uint16_t pixel; std::memcpy(&pixel, row + from * 2, 2);
                    const uint32_t red = pixel >> 11, green = pixel >> 5 & 63, blue = pixel & 31;
                    *out++ = 0xFF000000u | (red << 3 | red >> 2) << 16 | (green << 2 | green >> 4) << 8 | (blue << 3 | blue >> 2);
                }
            }
        }
        r.setup.picture(r.frame.data());
    }
    static void Sample(int16_t left, int16_t right) { active->samples.push_back(left); active->samples.push_back(right); }
    static size_t Batch(const int16_t* data, size_t frames) {
        if (active->setup.sound) active->setup.sound(data, frames, active->rate);
        return frames;
    }
    static void Poll() {}
    static int16_t Input(unsigned, unsigned, unsigned, unsigned) { return 0; } // a guest's buttons travel through the owner
    template <class F> static F Symbol(HMODULE dll, const char* name) {
#pragma warning(suppress : 4191)
        return reinterpret_cast<F>(GetProcAddress(dll, name));
    }

    void Work() {
        active = this;
        format = RETRO_PIXEL_FORMAT_0RGB1555;
        std::string path, why;
        const std::vector<uint8_t> rom = setup.rom ? setup.rom(path, why) : std::vector<uint8_t>();
        HMODULE dll = rom.empty() ? nullptr : LoadLibraryExW(setup.wrapper.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        const auto useBlock = dll ? Symbol<void (*)(const wchar_t*)>(dll, "netplay_use_block") : nullptr;
        const auto run = dll ? Symbol<void (*)()>(dll, "retro_run") : nullptr;
        const auto loadGame = dll ? Symbol<bool (*)(const retro_game_info*)>(dll, "retro_load_game") : nullptr;
        const auto init = dll ? Symbol<void (*)()>(dll, "retro_init") : nullptr;
        const auto deinit = dll ? Symbol<void (*)()>(dll, "retro_deinit") : nullptr;
        const auto unload = dll ? Symbol<void (*)()>(dll, "retro_unload_game") : nullptr;
        const auto info = dll ? Symbol<void (*)(retro_system_av_info*)>(dll, "retro_get_system_av_info") : nullptr;
        if (rom.empty()) Fail(why.empty() ? "the game file is not here" : why);
        else if (!dll) Fail("the netplay core file cannot be loaded");
        else if (!useBlock || !run || !loadGame || !init || !deinit || !unload || !info) Fail("the netplay core file is not ours");
        else {
            useBlock(setup.block.c_str());
            Symbol<void (*)(retro_environment_t)>(dll, "retro_set_environment")(Environment);
            Symbol<void (*)(retro_video_refresh_t)>(dll, "retro_set_video_refresh")(Video);
            Symbol<void (*)(retro_audio_sample_t)>(dll, "retro_set_audio_sample")(Sample);
            Symbol<void (*)(retro_audio_sample_batch_t)>(dll, "retro_set_audio_sample_batch")(Batch);
            Symbol<void (*)(retro_input_poll_t)>(dll, "retro_set_input_poll")(Poll);
            Symbol<void (*)(retro_input_state_t)>(dll, "retro_set_input_state")(Input);
            init();
            const retro_game_info game{path.c_str(), rom.data(), rom.size(), nullptr};
            if (!loadGame(&game)) Fail("the core did not take the game (is the real core in VEmu's folder?)");
            else {
                retro_system_av_info av{};
                info(&av);
                const double fps = av.timing.fps > 20 && av.timing.fps < 120 ? av.timing.fps : 60.0;
                if (av.timing.sample_rate > 8000 && av.timing.sample_rate < 200000) rate = av.timing.sample_rate;
                state.store(Running);
                const auto step = std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(1.0 / fps));
                auto next = std::chrono::steady_clock::now();
                timeBeginPeriod(1); // or a sleep is up to 15 ms late
                while (!stop.load()) {
                    run();
                    if (!samples.empty()) { if (setup.sound) setup.sound(samples.data(), samples.size() / 2, rate); samples.clear(); }
                    next += step;
                    const auto now = std::chrono::steady_clock::now();
                    if (next < now - std::chrono::milliseconds(100)) next = now; // after a hitch: no racing, the wrapper catches up by itself
                    std::this_thread::sleep_until(next);
                }
                timeEndPeriod(1);
                unload();
            }
            deinit();
        }
        if (setup.ended) setup.ended();
        if (dll) FreeLibrary(dll);
        active = nullptr;
    }
};
}
