// H.264 through Cisco's OpenH264 library, for computers whose Windows has no H.264 of its own: games run through
// Proton on Linux or a Steam Deck (no encoder in any Proton version, and a decoder only Steam can unlock) and
// Windows N editions. The library is not part of this mod and is never shipped with it: Cisco's licence covers the
// H.264 patents only for the file Cisco itself hands out, fetched separately onto each computer. This file loads
// it when the caller names it, and picks which of the two implementations does the work.
#include "media_h264.h"

#include <windows.h>
#include "wels/codec_api.h"

#include <algorithm>
#include <atomic>
#include <climits>
#include <cstring>
#include <mutex>

namespace folder_sync::addon::media {
namespace {
struct Library {
    HMODULE module = nullptr;
    int (*createEncoder)(ISVCEncoder**) = nullptr;
    void (*destroyEncoder)(ISVCEncoder*) = nullptr;
    long (*createDecoder)(ISVCDecoder**) = nullptr;
    void (*destroyDecoder)(ISVCDecoder*) = nullptr;
};
std::mutex gate;
std::wstring file; // guarded by gate
Library library;   // filled once under gate, then never changed or unloaded
std::atomic<int> forcedEncoder{0}, forcedDecoder{0};
std::atomic<bool> used{false};

void Say(std::string* error, const char* text) noexcept {
    if (!error) return;
    try { *error = text; } catch (...) {}
}

const Library* Load(std::string* error) {
    std::lock_guard lock(gate);
    if (library.module) return &library;
    if (file.empty()) { Say(error, "OpenH264: the library file is not there"); return nullptr; }
    const HMODULE module = LoadLibraryExW(file.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!module) { Say(error, "OpenH264: the library file cannot be loaded"); return nullptr; }
    Library next;
    next.createEncoder = reinterpret_cast<decltype(next.createEncoder)>(GetProcAddress(module, "WelsCreateSVCEncoder"));
    next.destroyEncoder = reinterpret_cast<decltype(next.destroyEncoder)>(GetProcAddress(module, "WelsDestroySVCEncoder"));
    next.createDecoder = reinterpret_cast<decltype(next.createDecoder)>(GetProcAddress(module, "WelsCreateDecoder"));
    next.destroyDecoder = reinterpret_cast<decltype(next.destroyDecoder)>(GetProcAddress(module, "WelsDestroyDecoder"));
    if (!next.createEncoder || !next.destroyEncoder || !next.createDecoder || !next.destroyDecoder) {
        FreeLibrary(module);
        Say(error, "OpenH264: the library file is not an OpenH264 library");
        return nullptr;
    }
    next.module = module;
    library = next;
    return &library;
}

// Wine and Proton answer for Media Foundation without being able to do the work, so there OpenH264 goes first.
bool Wine() {
    static const bool wine = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version") != nullptr;
    return wine;
}

uint8_t Clip(int value) { return static_cast<uint8_t>(std::clamp((value + 128) >> 8, 0, 255)); }

class Encoder final : public VideoEncoder {
public:
    Encoder(const Library& loaded, int width, int height, int fps)
        : library_(loaded), sourceWidth_(width), sourceHeight_(height), width_(std::max(minCodecDimension, (width + 1) & ~1)),
          height_(std::max(minCodecDimension, (height + 1) & ~1)), fps_(fps) {}

    ~Encoder() override {
        if (!encoder_) return;
        encoder_->Uninitialize();
        library_.destroyEncoder(encoder_);
    }

    bool Start(int bitrate) {
        if (library_.createEncoder(&encoder_) != 0 || !encoder_) return false;
        int quiet = WELS_LOG_QUIET; // the library otherwise writes to the game's error output
        encoder_->SetOption(ENCODER_OPTION_TRACE_LEVEL, &quiet);
        SEncParamExt p{};
        if (encoder_->GetDefaultParams(&p) != 0) return false;
        p.iUsageType = CAMERA_VIDEO_REAL_TIME;
        p.iPicWidth = width_;
        p.iPicHeight = height_;
        p.iTargetBitrate = bitrate;
        p.iMaxBitrate = UNSPECIFIED_BIT_RATE;
        p.iRCMode = RC_BITRATE_MODE;
        p.fMaxFrameRate = static_cast<float>(fps_);
        p.iTemporalLayerNum = 1;
        p.iSpatialLayerNum = 1;
        p.uiIntraPeriod = static_cast<unsigned>(fps_) * 10; // the same key picture spacing as the Windows encoder
        p.iNumRefFrame = 1;
        p.eSpsPpsIdStrategy = CONSTANT_ID;
        p.bPrefixNalAddingCtrl = false;
        p.iEntropyCodingModeFlag = 0; // Baseline, which Windows' decoder and this one both read
        p.bEnableFrameSkip = false;   // every picture handed in comes out; the sender decides how many to hand in
        p.bEnableLongTermReference = false;
        p.iMultipleThreadIdc = 1;     // pictures are small (256x224 to 512x448); extra threads only add delay
        p.bEnableDenoise = false;
        p.bEnableSceneChangeDetect = false; // it turned scrolling game pictures into a key picture every 20 (test, 2026-12-07)
        auto& layer = p.sSpatialLayers[0];
        layer.iVideoWidth = width_;
        layer.iVideoHeight = height_;
        layer.fFrameRate = p.fMaxFrameRate;
        layer.iSpatialBitrate = bitrate;
        layer.iMaxSpatialBitrate = UNSPECIFIED_BIT_RATE;
        layer.uiProfileIdc = PRO_BASELINE;
        layer.sSliceArgument.uiSliceMode = SM_SINGLE_SLICE;
        if (encoder_->InitializeExt(&p) != 0) return false;
        int format = videoFormatI420;
        if (encoder_->SetOption(ENCODER_OPTION_DATAFORMAT, &format) != 0) return false;
        yuv_.resize(static_cast<size_t>(width_) * height_ * 3 / 2);
        return true;
    }

    int Width() const override { return width_; }
    int Height() const override { return height_; }

    bool Encode(const uint8_t* bgra, int64_t timeUs, bool forceKey, std::vector<VideoPacket>& out) override try {
        if (!bgra) return false;
        ToI420(bgra);
        SSourcePicture source{};
        source.iColorFormat = videoFormatI420;
        source.iPicWidth = width_;
        source.iPicHeight = height_;
        source.iStride[0] = width_;
        source.iStride[1] = source.iStride[2] = width_ / 2;
        source.pData[0] = yuv_.data();
        source.pData[1] = source.pData[0] + static_cast<size_t>(width_) * height_;
        source.pData[2] = source.pData[1] + static_cast<size_t>(width_) * height_ / 4;
        source.uiTimeStamp = timeUs / 1000;
        if (forceKey) encoder_->ForceIntraFrame(true);
        SFrameBSInfo info{};
        if (encoder_->EncodeFrame(&source, &info) != cmResultSuccess) return false;
        if (info.eFrameType == videoFrameTypeSkip) return true;
        if (info.eFrameType == videoFrameTypeInvalid) return false;
        VideoPacket packet;
        packet.key = info.eFrameType == videoFrameTypeIDR;
        for (int i = 0; i < info.iLayerNum && i < MAX_LAYER_NUM_OF_FRAME; ++i) {
            const auto& part = info.sLayerInfo[i];
            size_t size = 0;
            for (int nal = 0; nal < part.iNalCount; ++nal) {
                if (part.pNalLengthInByte[nal] < 0) return false;
                size += static_cast<size_t>(part.pNalLengthInByte[nal]);
            }
            if (!part.pBsBuf || size > 16 * 1024 * 1024) return false;
            packet.bytes.insert(packet.bytes.end(), part.pBsBuf, part.pBsBuf + size);
        }
        const unsigned types = NalTypes(packet.bytes.data(), packet.bytes.size());
        if (!(types & picture) || (packet.key && (types & parameterSets) != parameterSets)) return false;
        out.push_back(std::move(packet));
        return true;
    } catch (...) { return false; }

private:
    // The same BT.601 limited-range numbers as the Windows path, so either decoder shows the same colours.
    void ToI420(const uint8_t* bgra) {
        auto* u = yuv_.data() + static_cast<size_t>(width_) * height_;
        auto* v = u + static_cast<size_t>(width_) * height_ / 4;
        for (int y = 0; y < height_; y += 2) {
            for (int x = 0; x < width_; x += 2) {
                int red = 0, green = 0, blue = 0;
                for (int j = 0; j < 2; ++j) {
                    for (int i = 0; i < 2; ++i) {
                        const int sourceY = std::min(y + j, sourceHeight_ - 1);
                        const int sourceX = std::min(x + i, sourceWidth_ - 1);
                        const auto* pixel = bgra + (static_cast<size_t>(sourceY) * sourceWidth_ + sourceX) * 4;
                        const int b = pixel[0], g = pixel[1], r = pixel[2];
                        yuv_[static_cast<size_t>(y + j) * width_ + x + i] = static_cast<uint8_t>((66 * r + 129 * g + 25 * b + 4224) >> 8);
                        red += r;
                        green += g;
                        blue += b;
                    }
                }
                const size_t at = static_cast<size_t>(y / 2) * (width_ / 2) + x / 2;
                u[at] = static_cast<uint8_t>((-38 * red - 74 * green + 112 * blue + 131584) >> 10);
                v[at] = static_cast<uint8_t>((112 * red - 94 * green - 18 * blue + 131584) >> 10);
            }
        }
    }

    const Library& library_;
    ISVCEncoder* encoder_ = nullptr;
    std::vector<uint8_t> yuv_;
    int sourceWidth_, sourceHeight_, width_, height_, fps_;
};

class Decoder final : public VideoDecoder {
public:
    explicit Decoder(const Library& loaded) : library_(loaded) {}

    ~Decoder() override { Stop(); }

    bool Start() {
        if (library_.createDecoder(&decoder_) != 0 || !decoder_) return false;
        int quiet = WELS_LOG_QUIET;
        decoder_->SetOption(DECODER_OPTION_TRACE_LEVEL, &quiet);
        SDecodingParam p{};
        p.sVideoProperty.eVideoBsType = VIDEO_BITSTREAM_AVC;
        p.eEcActiveIdc = ERROR_CON_DISABLE; // a damaged picture is refused, never guessed at; the caller asks for a key picture
        if (decoder_->Initialize(&p) == 0) return true;
        library_.destroyDecoder(decoder_);
        decoder_ = nullptr;
        return false;
    }

    bool Decode(const uint8_t* data, size_t size, std::vector<uint8_t>& bgra, int& width, int& height) override try {
        if (!data || size > INT_MAX) return false;
        const unsigned types = NalTypes(data, size);
        const bool key = (types & idr) && (types & parameterSets) == parameterSets;
        if (!(types & picture) || (needKey_ && !key)) return false;
        if (!decoder_ && !Start()) return false; // a restart below failed: try again on the next key picture
        unsigned char* planes[3]{};
        SBufferInfo info{};
        DECODING_STATE state = decoder_->DecodeFrameNoDelay(data, static_cast<int>(size), planes, &info);
        if (state != dsErrorFree && key) { // a key picture stands on its own: start over once and give it again
            Stop();
            if (!Start()) { needKey_ = true; return false; }
            std::memset(planes, 0, sizeof(planes));
            info = {};
            state = decoder_->DecodeFrameNoDelay(data, static_cast<int>(size), planes, &info);
        }
        if (state != dsErrorFree) { needKey_ = true; return false; }
        needKey_ = false;
        const auto& buffer = info.UsrData.sSystemBuffer;
        if (info.iBufferStatus != 1 || !planes[0] || !planes[1] || !planes[2]) return false;
        const int w = buffer.iWidth, h = buffer.iHeight, lumaStride = buffer.iStride[0], chromaStride = buffer.iStride[1];
        if (buffer.iFormat != videoFormatI420 || w < 2 || h < 2 || w > 1024 || h > 1024 || lumaStride < w || chromaStride < (w + 1) / 2) {
            needKey_ = true;
            return false;
        }
        bgra.resize(static_cast<size_t>(w) * h * 4);
        for (int y = 0; y < h; ++y) {
            const auto* luma = planes[0] + static_cast<size_t>(y) * lumaStride;
            const auto* u = planes[1] + static_cast<size_t>(y / 2) * chromaStride;
            const auto* v = planes[2] + static_cast<size_t>(y / 2) * chromaStride;
            auto* dst = bgra.data() + static_cast<size_t>(y) * w * 4;
            for (int x = 0; x < w; ++x) {
                const int yy = 298 * (luma[x] - 16);
                const int cu = u[x / 2] - 128, cv = v[x / 2] - 128;
                dst[4 * x] = Clip(yy + 516 * cu);
                dst[4 * x + 1] = Clip(yy - 100 * cu - 208 * cv);
                dst[4 * x + 2] = Clip(yy + 409 * cv);
                dst[4 * x + 3] = 255;
            }
        }
        width = w;
        height = h;
        return true;
    } catch (...) { needKey_ = true; return false; }

private:
    void Stop() {
        if (!decoder_) return;
        decoder_->Uninitialize();
        library_.destroyDecoder(decoder_);
        decoder_ = nullptr;
    }

    const Library& library_;
    ISVCDecoder* decoder_ = nullptr;
    bool needKey_ = true;
};

std::unique_ptr<VideoEncoder> OpenH264Encoder(int width, int height, int fps, int bitrate, std::string* error) try {
    if (width < 16 || width > 1024 || height < 16 || height > 1024 || fps <= 0 || fps > 240 || bitrate <= 0) {
        Say(error, "OpenH264: picture size, rate or bitrate out of range");
        return nullptr;
    }
    const Library* loaded = Load(error);
    if (!loaded) return nullptr;
    auto encoder = std::make_unique<Encoder>(*loaded, width, height, fps);
    if (!encoder->Start(bitrate)) { Say(error, "OpenH264: the encoder did not start"); return nullptr; }
    used.store(true);
    return encoder;
} catch (...) {
    Say(error, "OpenH264: out of memory");
    return nullptr;
}

std::unique_ptr<VideoDecoder> OpenH264Decoder(std::string* error) try {
    const Library* loaded = Load(error);
    if (!loaded) return nullptr;
    auto decoder = std::make_unique<Decoder>(*loaded);
    if (!decoder->Start()) { Say(error, "OpenH264: the decoder did not start"); return nullptr; }
    used.store(true);
    return decoder;
} catch (...) {
    Say(error, "OpenH264: out of memory");
    return nullptr;
}

// Tries the implementations in order and returns the first that starts; the error names every one that failed.
template <typename Made, typename Windows, typename Open>
std::unique_ptr<Made> Choose(int forced, std::string* error, Windows&& windows, Open&& open) {
    const bool openFirst = forced == 2 || (forced == 0 && Wine());
    std::string failures;
    for (int attempt = 0; attempt < 2; ++attempt) {
        const bool useOpen = (attempt == 0) == openFirst;
        if (forced && useOpen != (forced == 2)) continue;
        std::string why;
        if (auto made = useOpen ? open(&why) : windows(&why)) return made;
        try { failures += (failures.empty() ? "" : "; ") + why; } catch (...) {}
    }
    if (error) { try { *error = failures; } catch (...) {} }
    return nullptr;
}
}

void SetOpenH264(std::wstring path) {
    std::lock_guard lock(gate);
    file = std::move(path);
}

void ForceVideoCodec(int encoder, int decoder) {
    forcedEncoder.store(encoder);
    forcedDecoder.store(decoder);
}

bool UsedOpenH264() { return used.load(); }

std::unique_ptr<VideoEncoder> VideoEncoder::Create(int width, int height, int fps, int bitrate, std::string* error) {
    return Choose<VideoEncoder>(forcedEncoder.load(), error,
        [&](std::string* why) { return WindowsVideoEncoder(width, height, fps, bitrate, why); },
        [&](std::string* why) { return OpenH264Encoder(width, height, fps, bitrate, why); });
}

std::unique_ptr<VideoDecoder> VideoDecoder::Create(std::string* error) {
    return Choose<VideoDecoder>(forcedDecoder.load(), error,
        [](std::string* why) { return WindowsVideoDecoder(why); },
        [](std::string* why) { return OpenH264Decoder(why); });
}
}
