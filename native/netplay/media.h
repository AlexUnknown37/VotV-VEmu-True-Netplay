#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace folder_sync::addon::media {
// Create, use and destroy each object on the same thread.
struct VideoPacket { std::vector<uint8_t> bytes; bool key = false; }; // Annex B access unit, with SPS/PPS on key frames.

class VideoEncoder {
public:
    // Width and height must be 16..1024. Padded to even and to the codec's minimum dimensions.
    static std::unique_ptr<VideoEncoder> Create(int width, int height, int fps, int bitrate, std::string* error);
    virtual ~VideoEncoder() = default;
    virtual int Width() const = 0;
    virtual int Height() const = 0;
    // Input is top-down, tightly packed BGRA at the original dimensions. Appends any available packets.
    virtual bool Encode(const uint8_t* bgra, int64_t timeUs, bool forceKey, std::vector<VideoPacket>& out) = 0;
};

class VideoDecoder {
public:
    static std::unique_ptr<VideoDecoder> Create(std::string* error);
    virtual ~VideoDecoder() = default;
    // Feed one access unit. On a picture, returns tightly packed, top-down BGRA with alpha 255.
    virtual bool Decode(const uint8_t* data, size_t size, std::vector<uint8_t>& bgra, int& width, int& height) = 0;
};

// H.264 is done by Windows itself (Media Foundation) where Windows has it. Under Proton (Linux, Steam Deck) there
// is no encoder at all and on Windows N editions neither half, so there Cisco's OpenH264 library does the work,
// when the caller names its file. Not part of this mod: see media_openh264.cpp.
void SetOpenH264(std::wstring file);            // full path of the library file, already checked; empty: there is none
void ForceVideoCodec(int encoder, int decoder); // tests: 0 choose as described, 1 Windows only, 2 OpenH264 only
bool UsedOpenH264();                            // an OpenH264 encoder or decoder was made in this run

inline constexpr int audioRate = 48000, audioChannels = 2, audioFrame = 960; // 20 ms

class AudioEncoder {
public:
    static std::unique_ptr<AudioEncoder> Create(int bitrate, std::string* error);
    virtual ~AudioEncoder() = default;
    virtual bool Encode(const int16_t* pcm /* audioFrame*audioChannels */, std::vector<uint8_t>& out) = 0;
};

class AudioDecoder {
public:
    static std::unique_ptr<AudioDecoder> Create(std::string* error);
    virtual ~AudioDecoder() = default;
    // A null packet produces concealment. Always writes audioFrame*audioChannels samples.
    virtual bool Decode(const uint8_t* data, size_t size, int16_t* pcm) = 0;
};

// Plays 48 kHz stereo s16 pushed in 20 ms frames through the default Windows output device.
class AudioPlayer {
public:
    static std::unique_ptr<AudioPlayer> Create(std::string* error);
    virtual ~AudioPlayer() = default;
    // Queue one frame without waiting. Plays silence on underrun and drops old audio on overflow.
    virtual void Push(const int16_t* pcm /* audioFrame*audioChannels */) = 0;
    virtual void SetVolume(float left, float right) = 0; // 0..1 each, with a short ramp.
    virtual int QueuedMs() const = 0;
    virtual int Gaps() const = 0; // how often the output ran dry or unplayed sound was thrown away, so far
};
}
