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
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace netplay {
class Runner {
public:
    static constexpr int Width = 512, Height = 448; // every picture is scaled to this, so the TV's texture never changes size
    struct Setup {
        std::wstring wrapper, block; // our wrapper core's file; the name of the shared block (role Guest)
        std::string system;          // the core's system folder (chip files), UTF-8 (when isolateSystem is false)
        bool isolateSystem = false;  // true: stage ONLY systemFiles into an empty temp dir so extra guest BIOS files cannot desync
        std::vector<std::pair<std::string, std::wstring>> systemFiles; // { relPathUtf8, sourceAbsPathWide }
        // All callbacks run on the runner's thread.
        // Optional pre-load check (runs before loading any DLL): verifies exact core/BIOS/ROM and fills systemFiles.
        std::function<bool(std::vector<std::pair<std::string, std::wstring>>& files, std::string& error)> prepare;
        // the game's bytes and its file name; the core's own file endings ("nes|fds") to find it inside a ZIP
        std::function<std::vector<uint8_t>(std::string& path, std::string& error, const std::string& extensions)> rom;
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
    std::string systemDir; // active system/save directory passed to the core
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
            if (wanted != RETRO_PIXEL_FORMAT_XRGB8888 && wanted != RETRO_PIXEL_FORMAT_RGB565 && wanted != RETRO_PIXEL_FORMAT_0RGB1555) return false;
            active->format = wanted;
            return true;
        }
        case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
        case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY: *static_cast<const char**>(data) = active->systemDir.c_str(); return true;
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
        if (!data || !width || !height || !r.setup.picture) return;
        r.frame.resize(size_t(Width) * Height * 4);
        auto* out = reinterpret_cast<uint32_t*>(r.frame.data());
        for (unsigned y = 0; y < Height; ++y) {
            const auto* row = static_cast<const uint8_t*>(data) + size_t(y * height / Height) * pitch;
            for (unsigned x = 0; x < Width; ++x) {
                const unsigned from = x * width / Width;
                if (r.format == RETRO_PIXEL_FORMAT_XRGB8888) { uint32_t pixel; std::memcpy(&pixel, row + from * 4, 4); *out++ = pixel | 0xFF000000u; }
                else if (r.format == RETRO_PIXEL_FORMAT_RGB565) {
                    uint16_t pixel; std::memcpy(&pixel, row + from * 2, 2);
                    const uint32_t red = pixel >> 11, green = pixel >> 5 & 63, blue = pixel & 31;
                    *out++ = 0xFF000000u | (red << 3 | red >> 2) << 16 | (green << 2 | green >> 4) << 8 | (blue << 3 | blue >> 2);
                } else { // libretro's old default, 15-bit, for a core that never names a format
                    uint16_t pixel; std::memcpy(&pixel, row + from * 2, 2);
                    const uint32_t red = pixel >> 10 & 31, green = pixel >> 5 & 31, blue = pixel & 31;
                    *out++ = 0xFF000000u | (red << 3 | red >> 2) << 16 | (green << 3 | green >> 2) << 8 | (blue << 3 | blue >> 2);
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

    // For a core that opens the game file itself (need_fullpath): the unpacked game under its own name, in a folder
    // of this process's own in %TEMP%. Empty when it cannot be written; removed when the game ends.
    static std::wstring WriteTemp(const std::string& path, const std::vector<uint8_t>& bytes) {
        wchar_t base[MAX_PATH + 1]{}, wide[1024]{};
        if (!GetTempPathW(MAX_PATH + 1, base) || !MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, wide, 1024)) return {};
        std::wstring name(wide);
        name = name.substr(name.find_last_of(L"\\/") + 1); // npos + 1 == 0: no folder in it
        for (auto& c : name) if (c < 32 || wcschr(L"<>:\"|?*", c)) c = L'_';
        if (name.empty()) name = L"game";
        const std::wstring folder = std::wstring(base) + L"votv-true-netplay-" + std::to_wstring(GetCurrentProcessId()), file = folder + L"\\" + name;
        CreateDirectoryW(folder.c_str(), nullptr);
        const HANDLE out = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (out == INVALID_HANDLE_VALUE) return {};
        DWORD wrote = 0;
        const bool ok = WriteFile(out, bytes.data(), static_cast<DWORD>(bytes.size()), &wrote, nullptr) && wrote == bytes.size();
        CloseHandle(out);
        if (!ok) { DeleteFileW(file.c_str()); return {}; }
        return file;
    }
    static std::string Utf8(const std::wstring& text) {
        char out[2048]{};
        return WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, out, sizeof out, nullptr, nullptr) ? out : "";
    }
    static std::wstring StageSystem(const std::vector<std::pair<std::string, std::wstring>>& files, std::string& err) {
        wchar_t base[MAX_PATH + 1]{};
        if (!GetTempPathW(MAX_PATH + 1, base)) { err = "temporary folder unavailable"; return {}; }
        const std::filesystem::path dir = std::filesystem::path(base) / (L"votv-true-netplay-" + std::to_wstring(GetCurrentProcessId()) + L"-sys");
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        ec.clear();
        std::filesystem::create_directories(dir, ec);
        if (ec) { err = "cannot create isolated system folder"; return {}; }
        for (const auto& [rel, src] : files) {
            if (rel.empty() || rel.find("..") != std::string::npos || rel.find(':') != std::string::npos || rel[0] == '/' || rel[0] == '\\') {
                err = "invalid firmware path"; std::filesystem::remove_all(dir, ec); return {};
            }
            const std::filesystem::path dst = dir / std::filesystem::path(std::u8string(rel.begin(), rel.end()));
            std::filesystem::create_directories(dst.parent_path(), ec);
            if (ec || !std::filesystem::copy_file(src, dst, std::filesystem::copy_options::overwrite_existing, ec)) {
                err = "cannot stage BIOS/system file " + rel;
                std::filesystem::remove_all(dir, ec);
                return {};
            }
        }
        return dir.wstring();
    }

    void Work() {
        active = this;
        format = RETRO_PIXEL_FORMAT_0RGB1555;
        std::wstring isolatedSys;
        if (setup.prepare) {
            std::string why;
            if (!setup.prepare(setup.systemFiles, why)) {
                Fail(why.empty() ? "required exact files are missing or mismatched" : why);
                if (setup.ended) setup.ended();
                return;
            }
        }
        if (setup.isolateSystem) {
            std::string why;
            isolatedSys = StageSystem(setup.systemFiles, why);
            if (isolatedSys.empty()) { Fail(why); if (setup.ended) setup.ended(); return; }
            systemDir = Utf8(isolatedSys);
        } else systemDir = setup.system;
        HMODULE dll = LoadLibraryExW(setup.wrapper.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        const auto useBlock = dll ? Symbol<void (*)(const wchar_t*)>(dll, "netplay_use_block") : nullptr;
        const auto run = dll ? Symbol<void (*)()>(dll, "retro_run") : nullptr;
        const auto loadGame = dll ? Symbol<bool (*)(const retro_game_info*)>(dll, "retro_load_game") : nullptr;
        const auto init = dll ? Symbol<void (*)()>(dll, "retro_init") : nullptr;
        const auto deinit = dll ? Symbol<void (*)()>(dll, "retro_deinit") : nullptr;
        const auto unload = dll ? Symbol<void (*)()>(dll, "retro_unload_game") : nullptr;
        const auto info = dll ? Symbol<void (*)(retro_system_av_info*)>(dll, "retro_get_system_av_info") : nullptr;
        const auto about = dll ? Symbol<void (*)(retro_system_info*)>(dll, "retro_get_system_info") : nullptr;
        std::wstring temp;
        if (!dll) Fail("the netplay core file cannot be loaded");
        else if (!useBlock || !run || !loadGame || !init || !deinit || !unload || !info || !about) Fail("the netplay core file is not ours");
        else {
            useBlock(setup.block.c_str());
            Symbol<void (*)(retro_environment_t)>(dll, "retro_set_environment")(Environment);
            Symbol<void (*)(retro_video_refresh_t)>(dll, "retro_set_video_refresh")(Video);
            Symbol<void (*)(retro_audio_sample_t)>(dll, "retro_set_audio_sample")(Sample);
            Symbol<void (*)(retro_audio_sample_batch_t)>(dll, "retro_set_audio_sample_batch")(Batch);
            Symbol<void (*)(retro_input_poll_t)>(dll, "retro_set_input_poll")(Poll);
            Symbol<void (*)(retro_input_state_t)>(dll, "retro_set_input_state")(Input);
            init();
            retro_system_info core{}; // through the wrapper: the real core's
            about(&core);
            std::string path, why;
            const std::vector<uint8_t> rom = setup.rom ? setup.rom(path, why, core.valid_extensions ? core.valid_extensions : "") : std::vector<uint8_t>();
            if (!rom.empty() && core.need_fullpath) temp = WriteTemp(path, rom);
            const std::string given = temp.empty() ? path : Utf8(temp);
            const retro_game_info game{given.c_str(), rom.data(), rom.size(), nullptr};
            if (rom.empty()) Fail(why.empty() ? "the game file is not here" : why);
            else if (core.need_fullpath && temp.empty()) Fail("the game file cannot be written out for the core");
            else if (!loadGame(&game)) Fail("the core did not take the game (is the real core in VEmu's folder?)");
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
        if (!temp.empty()) { DeleteFileW(temp.c_str()); RemoveDirectoryW(temp.substr(0, temp.find_last_of(L'\\')).c_str()); }
        if (!isolatedSys.empty()) { std::error_code ec; std::filesystem::remove_all(isolatedSys, ec); }
        if (setup.ended) setup.ended();
        if (dll) FreeLibrary(dll);
        active = nullptr;
    }
};
}
