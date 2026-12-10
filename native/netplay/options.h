// The answers every PC gives a core in a netplay game, so that no PC's settings or processor make its game go
// another way. Options: the core's own default for each (read from the list the core hands its frontend), or
// NetplayOption's; some cores take "no value" badly, so each question gets the value the core itself chose.
#pragma once
#include "libretro.h"
#include "netplay_block.h"
#include <map>
#include <string>

namespace netplay {
class CoreDefaults {
public:
    // Called with every environment request on the way to the frontend; notes the defaults when the core lists its options.
    void Take(unsigned command, const void* data) {
        if (!data) return;
        switch (command) {
        case RETRO_ENVIRONMENT_SET_VARIABLES: // "Description; first|second": the first is the default
            for (auto* v = static_cast<const retro_variable*>(data); v->key; ++v) {
                const std::string text = v->value ? v->value : "";
                const size_t start = text.find("; "), end = text.find('|', start);
                if (start != std::string::npos) values[v->key] = text.substr(start + 2, end == std::string::npos ? std::string::npos : end - start - 2);
            }
            break;
        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS: Note(static_cast<const retro_core_option_definition*>(data)); break;
        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL: Note(static_cast<const retro_core_options_intl*>(data)->us); break;
        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2: Note(static_cast<const retro_core_options_v2*>(data)->definitions); break;
        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL: {
            const auto* us = static_cast<const retro_core_options_v2_intl*>(data)->us;
            if (us) Note(us->definitions);
            break;
        }
        default: break;
        }
    }
    // The answer to RETRO_ENVIRONMENT_GET_VARIABLE: ours where NetplayOption has one, else the core's default.
    bool Answer(retro_variable* variable, bool ours = true) const { // ours = false: the core's defaults only (tests)
        if (!variable || !variable->key) return false;
        variable->value = ours ? NetplayOption(variable->key) : nullptr;
        if (!variable->value) {
            const auto found = values.find(variable->key);
            variable->value = found == values.end() ? nullptr : found->second.c_str();
        }
        return variable->value != nullptr;
    }

    // The answer to RETRO_ENVIRONMENT_GET_PERF_INTERFACE. Some cores use it without asking whether they got it (the N64
    // one crashed without). The processor's features are the ones every 64-bit PC has, so no PC takes another path.
    static bool Perf(retro_perf_callback* perf) {
        if (!perf) return false;
        perf->get_time_usec = [] { LARGE_INTEGER now, rate; QueryPerformanceCounter(&now); QueryPerformanceFrequency(&rate); // in two parts: ticks x 1,000,000 overflows after about 10 days of uptime at a 10 MHz counter
            return static_cast<retro_time_t>(now.QuadPart / rate.QuadPart * 1000000 + now.QuadPart % rate.QuadPart * 1000000 / rate.QuadPart); };
        perf->get_cpu_features = []() -> uint64_t { return RETRO_SIMD_SSE | RETRO_SIMD_SSE2 | RETRO_SIMD_CMOV; };
        perf->get_perf_counter = [] { LARGE_INTEGER now; QueryPerformanceCounter(&now); return static_cast<retro_perf_tick_t>(now.QuadPart); };
        perf->perf_register = [](retro_perf_counter*) {};
        perf->perf_start = [](retro_perf_counter*) {};
        perf->perf_stop = [](retro_perf_counter*) {};
        perf->perf_log = [] {};
        return true;
    }

private:
    template <class Definition> void Note(const Definition* definitions) {
        for (auto* d = definitions; d && d->key; ++d) {
            const char* value = d->default_value ? d->default_value : d->values[0].value;
            if (value) values[d->key] = value;
        }
    }
    std::map<std::string, std::string> values;
};
}
