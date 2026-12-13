#include "media.h"

#include <windows.h>
#include <mmsystem.h>
#include <opus.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <thread>

namespace folder_sync::addon::media {
namespace {
constexpr int samplesPerFrame = audioFrame * audioChannels;
constexpr int frameMs = audioFrame * 1000 / audioRate;
using Pcm = std::array<int16_t, samplesPerFrame>;

void AudioError(std::string* error, const char* component, const char* detail) noexcept {
    if (!error) return;
    try { *error = std::string(component) + ": " + detail; } catch (...) {}
}

class Encoder final : public AudioEncoder {
public:
    int Start(int bitrate) {
        int result = OPUS_OK;
        opus_.reset(opus_encoder_create(audioRate, audioChannels, OPUS_APPLICATION_RESTRICTED_LOWDELAY, &result));
        if (result == OPUS_OK) result = opus_encoder_ctl(opus_.get(), OPUS_SET_BITRATE(bitrate));
        if (result == OPUS_OK) result = opus_encoder_ctl(opus_.get(), OPUS_SET_VBR(0));
        if (result == OPUS_OK) result = opus_encoder_ctl(opus_.get(), OPUS_SET_INBAND_FEC(0));
        if (result == OPUS_OK) result = opus_encoder_ctl(opus_.get(), OPUS_SET_DTX(0));
        return result;
    }

    bool Encode(const int16_t* pcm, std::vector<uint8_t>& out) override try {
        if (!pcm) return false;
        std::array<uint8_t, 1276> packet;
        const int length = opus_encode(opus_.get(), pcm, audioFrame, packet.data(), static_cast<int>(packet.size()));
        if (length < 0) return false;
        out.assign(packet.begin(), packet.begin() + length);
        return true;
    } catch (...) { return false; }

private:
    std::unique_ptr<OpusEncoder, decltype(&opus_encoder_destroy)> opus_{nullptr, opus_encoder_destroy};
};

class Decoder final : public AudioDecoder {
public:
    int Start() {
        int result = OPUS_OK;
        opus_.reset(opus_decoder_create(audioRate, audioChannels, &result));
        return result;
    }

    bool Decode(const uint8_t* data, size_t size, int16_t* pcm) override {
        if (!pcm) return false;
        const bool valid = !data || (size > 0 && size <= std::numeric_limits<opus_int32>::max() &&
            opus_packet_get_nb_samples(data, static_cast<opus_int32>(size), audioRate) == audioFrame);
        if (valid && opus_decode(opus_.get(), data, data ? static_cast<opus_int32>(size) : 0, pcm, audioFrame, 0) == audioFrame) {
            return true;
        }
        if (opus_decode(opus_.get(), nullptr, 0, pcm, audioFrame, 0) != audioFrame) {
            std::fill_n(pcm, samplesPerFrame, int16_t{0});
        }
        return false;
    }

private:
    std::unique_ptr<OpusDecoder, decltype(&opus_decoder_destroy)> opus_{nullptr, opus_decoder_destroy};
};

class Player final : public AudioPlayer {
public:
    const char* Start() {
        if (!waveOutGetNumDevs()) return "no audio output device";
        stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        ready_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!stop_ || !ready_) return "could not create playback events";
        WAVEFORMATEX format{};
        format.wFormatTag = WAVE_FORMAT_PCM;
        format.nChannels = audioChannels;
        format.nSamplesPerSec = audioRate;
        format.wBitsPerSample = 16;
        format.nBlockAlign = audioChannels * sizeof(int16_t);
        format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;
        const MMRESULT opened = waveOutOpen(&device_, WAVE_MAPPER, &format, reinterpret_cast<DWORD_PTR>(ready_), 0, CALLBACK_EVENT);
        if (opened == MMSYSERR_NODRIVER || opened == MMSYSERR_BADDEVICEID) return "no audio output device";
        if (opened != MMSYSERR_NOERROR) return "could not open default audio output";
        for (auto& buffer : output_) {
            buffer.header.lpData = reinterpret_cast<char*>(buffer.pcm.data());
            buffer.header.dwBufferLength = sizeof(buffer.pcm);
            if (waveOutPrepareHeader(device_, &buffer.header, sizeof(WAVEHDR)) != MMSYSERR_NOERROR) {
                return "could not prepare playback buffers";
            }
            buffer.prepared = true;
        }
        thread_ = std::thread(&Player::Play, this);
        return nullptr;
    }

    ~Player() override {
        if (thread_.joinable()) {
            SetEvent(stop_);
            thread_.join();
        }
        if (device_) {
            waveOutReset(device_);
            for (auto& buffer : output_) {
                if (buffer.prepared) waveOutUnprepareHeader(device_, &buffer.header, sizeof(WAVEHDR));
            }
            waveOutClose(device_);
        }
        if (ready_) CloseHandle(ready_);
        if (stop_) CloseHandle(stop_);
    }

    void Push(const int16_t* pcm) override {
        if (!pcm) return;
        const uint64_t frame = written_.load();
        AdvanceFloor(frame + 1);
        Slot& slot = slots_[frame % slots_.size()];
        // The reader can only own this slot if its copy stalled through an entire ring wrap.
        if (!slot.busy.test_and_set()) {
            std::copy_n(pcm, samplesPerFrame, slot.pcm.begin());
            slot.frame = frame;
            slot.busy.clear();
        }
        written_.store(frame + 1);
    }

    void SetVolume(float left, float right) override {
        left_.store(Gain(left));
        right_.store(Gain(right));
    }

    int Gaps() const override { return gaps_.load(); }

    int QueuedMs() const override {
        const uint64_t written = written_.load();
        const uint64_t first = FirstFrame();
        const uint64_t ready = std::min(written > first ? written - first : 0, QueueLimit());
        return (static_cast<int>(ready) + inFlight_.load()) * frameMs;
    }

private:
    static constexpr int maxTargetFrames = 50;
    // Lab, 2026-12-06: with 2 the output took sound slower than it arrived (about 6 frames a second were thrown away).
    static constexpr int deviceFrames = 4;
    struct Slot {
        Pcm pcm;
        uint64_t frame = 0;
        std::atomic_flag busy{};
    };
    struct WaveBuffer {
        WAVEHDR header{};
        Pcm pcm{};
        bool prepared = false;
        bool submitted = false;
        bool audible = false;
    };

    static float Gain(float volume) {
        return std::isfinite(volume) ? std::clamp(volume, 0.0f, 1.0f) : 0.0f;
    }

    uint64_t QueueLimit() const {
        return static_cast<uint64_t>(3 * targetFrames_.load() - deviceFrames);
    }

    void AdvanceFloor(uint64_t written) {
        const uint64_t limit = QueueLimit();
        if (written <= limit) return;
        if (written - limit > FirstFrame()) ++gaps_; // sound that was never played is thrown away
        floor_.store(std::max(floor_.load(), written - limit));
    }

    uint64_t FirstFrame() const {
        return std::max(next_.load(), floor_.load());
    }

    bool Pop(Pcm& pcm, bool& primed) {
        const uint64_t end = written_.load();
        const uint64_t frame = FirstFrame();
        if (frame >= end) {
            primed = false;
            return false;
        }
        if (!primed && end - frame < static_cast<uint64_t>(targetFrames_.load())) return false;
        Slot& slot = slots_[frame % slots_.size()];
        if (slot.busy.test_and_set()) return false;
        const bool valid = slot.frame == frame;
        if (valid) pcm = slot.pcm;
        slot.busy.clear();
        next_.store(frame + 1);
        primed = valid;
        return valid;
    }

    void Play() {
        // The output buffers are short and the game keeps every core busy: a late wake-up would be heard.
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        const HANDLE events[] = {stop_, ready_};
        bool primed = false;
        float volume[] = {1.0f, 1.0f};
        for (;;) {
            if (WaitForSingleObject(stop_, 0) != WAIT_TIMEOUT) return;
            for (auto& buffer : output_) {
                if (buffer.submitted && !(buffer.header.dwFlags & WHDR_DONE)) continue;
                if (buffer.audible) --inFlight_;
                const bool was = primed;
                buffer.audible = Pop(buffer.pcm, primed);
                if (was && !buffer.audible) ++gaps_; // ran dry
                const float target[] = {left_.load(), right_.load()};
                constexpr int rampSamples = audioRate / 200;
                if (!buffer.audible) buffer.pcm.fill(0);
                for (int i = 0; i < audioFrame; ++i) {
                    for (int c = 0; c < audioChannels; ++c) {
                        const float blend = static_cast<float>(std::min(i + 1, rampSamples)) / rampSamples;
                        const float gain = volume[c] + (target[c] - volume[c]) * blend;
                        auto& sample = buffer.pcm[i * audioChannels + c];
                        sample = static_cast<int16_t>(sample * gain);
                    }
                }
                std::copy_n(target, audioChannels, volume);
                if (waveOutWrite(device_, &buffer.header, sizeof(WAVEHDR)) != MMSYSERR_NOERROR) {
                    inFlight_.store(0);
                    return;
                }
                buffer.submitted = true;
                if (buffer.audible) ++inFlight_;
            }
            if (WaitForMultipleObjects(2, events, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) return;
        }
    }

    std::array<Slot, 3 * maxTargetFrames> slots_{};
    std::array<WaveBuffer, deviceFrames> output_{};
    std::atomic<uint64_t> written_{0}, next_{0}, floor_{0};
    std::atomic<int> targetFrames_{80 / frameMs}, inFlight_{0}, gaps_{0};
    std::atomic<float> left_{1.0f}, right_{1.0f};
    HWAVEOUT device_ = nullptr;
    HANDLE stop_ = nullptr, ready_ = nullptr;
    std::thread thread_;
};
}

std::unique_ptr<AudioEncoder> AudioEncoder::Create(int bitrate, std::string* error) try {
    auto encoder = std::make_unique<Encoder>();
    const int result = bitrate > 0 ? encoder->Start(bitrate) : OPUS_BAD_ARG;
    if (result == OPUS_OK) return encoder;
    AudioError(error, "Opus encoder", opus_strerror(result));
    return nullptr;
} catch (...) {
    AudioError(error, "Opus encoder", "allocation failed");
    return nullptr;
}

std::unique_ptr<AudioDecoder> AudioDecoder::Create(std::string* error) try {
    auto decoder = std::make_unique<Decoder>();
    const int result = decoder->Start();
    if (result == OPUS_OK) return decoder;
    AudioError(error, "Opus decoder", opus_strerror(result));
    return nullptr;
} catch (...) {
    AudioError(error, "Opus decoder", "allocation failed");
    return nullptr;
}

std::unique_ptr<AudioPlayer> AudioPlayer::Create(std::string* error) try {
    auto player = std::make_unique<Player>();
    const char* reason = player->Start();
    if (!reason) return player;
    AudioError(error, "waveOut player", reason);
    return nullptr;
} catch (...) {
    AudioError(error, "waveOut player", "could not allocate or start the playback worker");
    return nullptr;
}
}
