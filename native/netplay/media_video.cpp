#include "media_h264.h"

#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <strmif.h>
#include <codecapi.h>
#include <wmcodecdsp.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <utility>

namespace folder_sync::addon::media {
namespace {
using Microsoft::WRL::ComPtr;

void Check(HRESULT result) {
    if (FAILED(result)) throw result;
}

void VideoError(std::string* error, const char* component, HRESULT result) noexcept {
    if (!error) return;
    char message[128];
    std::snprintf(message, sizeof(message), "%s failed (0x%08lX)", component, static_cast<unsigned long>(result));
    try { *error = message; } catch (...) {}
}

class MediaRuntime {
public:
    void Start() {
        const HRESULT apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (apartment != RPC_E_CHANGED_MODE) Check(apartment);
        uninitialize_ = SUCCEEDED(apartment);
        // Probe before the first delay-loaded call so an absent Media Feature Pack is recoverable.
        platform_ = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!platform_) Check(HRESULT_FROM_WIN32(GetLastError()));
        Check(MFStartup(MF_VERSION, MFSTARTUP_LITE));
        started_ = true;
    }

    ~MediaRuntime() {
        if (started_) MFShutdown();
        if (platform_) FreeLibrary(platform_);
        if (uninitialize_) CoUninitialize();
    }

private:
    HMODULE platform_ = nullptr;
    bool uninitialize_ = false;
    bool started_ = false;
};

class LockedBuffer {
public:
    explicit LockedBuffer(IMFMediaBuffer* buffer) : buffer_(buffer) {
        Check(buffer_->Lock(&data, nullptr, &size));
    }
    ~LockedBuffer() { buffer_->Unlock(); }

    BYTE* data = nullptr;
    DWORD size = 0;

private:
    IMFMediaBuffer* buffer_;
};

ComPtr<IMFSample> MakeSample(DWORD size, DWORD alignment = 0) {
    ComPtr<IMFMediaBuffer> buffer;
    Check(MFCreateAlignedMemoryBuffer(size, alignment, &buffer));
    ComPtr<IMFSample> sample;
    Check(MFCreateSample(&sample));
    Check(sample->AddBuffer(buffer.Get()));
    return sample;
}

HRESULT Pull(IMFTransform* transform, ComPtr<IMFSample>& sample) {
    MFT_OUTPUT_STREAM_INFO info{};
    Check(transform->GetOutputStreamInfo(0, &info));
    ComPtr<IMFSample> supplied;
    if (!(info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))) {
        supplied = MakeSample(info.cbSize, info.cbAlignment);
    }
    MFT_OUTPUT_DATA_BUFFER output{};
    output.pSample = supplied.Get();
    DWORD status = 0;
    const HRESULT result = transform->ProcessOutput(0, 1, &output, &status);
    ComPtr<IMFCollection> events;
    events.Attach(output.pEvents);
    if (output.pSample == supplied.Get()) sample = std::move(supplied);
    else sample.Attach(output.pSample);
    if (SUCCEEDED(result) && (output.dwStatus & MFT_OUTPUT_DATA_BUFFER_NO_SAMPLE) == MFT_OUTPUT_DATA_BUFFER_NO_SAMPLE) {
        sample.Reset();
    }
    return result;
}

ComPtr<IMFMediaType> VideoType(const GUID& subtype) {
    ComPtr<IMFMediaType> type;
    Check(MFCreateMediaType(&type));
    Check(type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
    Check(type->SetGUID(MF_MT_SUBTYPE, subtype));
    return type;
}

void StartStream(IMFTransform* transform) {
    Check(transform->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0));
    Check(transform->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0));
}

void SetU32(ICodecAPI* codec, const GUID& id, ULONG value) {
    VARIANT variant{};
    variant.vt = VT_UI4;
    variant.ulVal = value;
    Check(codec->SetValue(&id, &variant));
}

}

// Both MFVideoFormat_H264 samples and the Media Foundation parameter-set blob use Annex B.
unsigned NalTypes(const uint8_t* data, size_t size) {
    unsigned types = 0;
    size_t zeros = 0;
    size_t payload = 0;
    bool found = false;
    for (size_t i = 0; i < size; ++i) {
        if (data[i] == 0) {
            ++zeros;
            continue;
        }
        if (data[i] == 1 && zeros >= 2) {
            if ((!found && i != zeros) || (found && i - zeros <= payload + 1) || i + 2 >= size) return 0;
            payload = ++i;
            const unsigned type = data[i] & 31;
            if ((data[i] & 128) || type == 0 || type >= 24) return 0;
            types |= 1u << type;
            found = true;
        }
        zeros = 0;
    }
    return types;
}

namespace {
class Encoder final : public VideoEncoder {
public:
    Encoder(int width, int height, int fps)
        : sourceWidth_(width), sourceHeight_(height), width_(std::max(minCodecDimension, (width + 1) & ~1)),
          height_(std::max(minCodecDimension, (height + 1) & ~1)), fps_(static_cast<UINT32>(fps)),
          duration_(10000000LL / fps) {}

    void Start(int bitrate) {
        runtime_.Start();
        Configure(bitrate);
    }

    int Width() const override { return width_; }
    int Height() const override { return height_; }

    bool Encode(const uint8_t* bgra, int64_t timeUs, bool forceKey, std::vector<VideoPacket>& out) override try {
        if (!bgra) return false;
        const DWORD size = static_cast<DWORD>(width_ * height_ * 3 / 2);
        auto sample = MakeSample(size);
        ComPtr<IMFMediaBuffer> buffer;
        Check(sample->GetBufferByIndex(0, &buffer));
        {
            LockedBuffer lock(buffer.Get());
            ToNV12(bgra, lock.data);
        }
        Check(buffer->SetCurrentLength(size));
        Check(sample->SetSampleTime(timeUs * 10));
        Check(sample->SetSampleDuration(duration_));
        if (forceKey) SetU32(codec_.Get(), CODECAPI_AVEncVideoForceKeyFrame, 1);
        Check(transform_->ProcessInput(0, sample.Get(), 0));

        for (;;) {
            ComPtr<IMFSample> encoded;
            const HRESULT result = Pull(transform_.Get(), encoded);
            if (result == MF_E_TRANSFORM_NEED_MORE_INPUT) return true;
            Check(result);
            if (!encoded) return false;
            Check(encoded->ConvertToContiguousBuffer(buffer.ReleaseAndGetAddressOf()));
            LockedBuffer lock(buffer.Get());
            const unsigned types = NalTypes(lock.data, lock.size);
            if (!(types & picture)) return false;
            VideoPacket packet;
            packet.key = (types & idr) != 0;
            if (packet.key && (types & parameterSets) != parameterSets) {
                if (headers_.empty()) return false;
                packet.bytes = headers_;
            }
            packet.bytes.insert(packet.bytes.end(), lock.data, lock.data + lock.size);
            out.push_back(std::move(packet));
        }
    } catch (...) { return false; }

private:
    void Configure(int bitrate) {
        ComPtr<IMFTransform> transform;
        Check(CoCreateInstance(CLSID_CMSH264EncoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&transform)));
        ComPtr<ICodecAPI> codec;
        Check(transform.As(&codec));
        VARIANT lowLatency{};
        lowLatency.vt = VT_BOOL;
        lowLatency.boolVal = VARIANT_TRUE;
        Check(codec->SetValue(&CODECAPI_AVLowLatencyMode, &lowLatency));
        SetU32(codec.Get(), CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_CBR);
        SetU32(codec.Get(), CODECAPI_AVEncMPVDefaultBPictureCount, 0);
        SetU32(codec.Get(), CODECAPI_AVEncMPVGOPSize, fps_ * 10);

        for (const auto& subtype : {MFVideoFormat_H264, MFVideoFormat_NV12}) {
            auto type = VideoType(subtype);
            Check(MFSetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, width_, height_));
            Check(MFSetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, fps_, 1));
            Check(MFSetAttributeRatio(type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1));
            Check(type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive));
            Check(type->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT601));
            Check(type->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235));
            if (subtype == MFVideoFormat_H264) {
                Check(type->SetUINT32(MF_MT_AVG_BITRATE, bitrate));
                Check(type->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Base));
                Check(transform->SetOutputType(0, type.Get(), 0));
            } else {
                Check(transform->SetInputType(0, type.Get(), 0));
            }
        }
        StartStream(transform.Get());
        ComPtr<IMFMediaType> type;
        Check(transform->GetOutputCurrentType(0, &type));
        UINT32 size = 0;
        std::vector<uint8_t> headers;
        if (SUCCEEDED(type->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &size)) && size > 0) {
            headers.resize(size);
            Check(type->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, headers.data(), size, nullptr));
            if ((NalTypes(headers.data(), headers.size()) & parameterSets) != parameterSets) headers.clear();
        }
        headers_ = std::move(headers);
        codec_ = std::move(codec);
        transform_ = std::move(transform);
    }

    void ToNV12(const uint8_t* bgra, uint8_t* dst) const {
        auto* uv = dst + width_ * height_;
        for (int y = 0; y < height_; y += 2) {
            for (int x = 0; x < width_; x += 2) {
                int red = 0, green = 0, blue = 0;
                for (int j = 0; j < 2; ++j) {
                    for (int i = 0; i < 2; ++i) {
                        const int sourceY = std::min(y + j, sourceHeight_ - 1);
                        const int sourceX = std::min(x + i, sourceWidth_ - 1);
                        const auto* pixel = bgra + (sourceY * sourceWidth_ + sourceX) * 4;
                        const int b = pixel[0], g = pixel[1], r = pixel[2];
                        dst[(y + j) * width_ + x + i] = static_cast<uint8_t>((66 * r + 129 * g + 25 * b + 4224) >> 8);
                        red += r;
                        green += g;
                        blue += b;
                    }
                }
                uv[y / 2 * width_ + x] = static_cast<uint8_t>((-38 * red - 74 * green + 112 * blue + 131584) >> 10);
                uv[y / 2 * width_ + x + 1] = static_cast<uint8_t>((112 * red - 94 * green - 18 * blue + 131584) >> 10);
            }
        }
    }

    MediaRuntime runtime_;
    ComPtr<IMFTransform> transform_;
    ComPtr<ICodecAPI> codec_;
    std::vector<uint8_t> headers_;
    int sourceWidth_, sourceHeight_, width_, height_;
    UINT32 fps_;
    int64_t duration_;
};

class Decoder final : public VideoDecoder {
public:
    void Start() {
        runtime_.Start();
        Check(CoCreateInstance(CLSID_CMSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&transform_)));
        ComPtr<IMFAttributes> attrs;
        Check(transform_->GetAttributes(&attrs));
        Check(attrs->SetUINT32(CODECAPI_AVLowLatencyMode, TRUE));
        auto input = VideoType(MFVideoFormat_H264);
        Check(transform_->SetInputType(0, input.Get(), 0));
        SelectNV12();
        StartStream(transform_.Get());
    }

    bool Decode(const uint8_t* data, size_t size, std::vector<uint8_t>& bgra, int& width, int& height) override try {
        if (!data || size > std::numeric_limits<DWORD>::max()) return false;
        const unsigned types = NalTypes(data, size);
        if (!(types & picture) || (needKey_ && (!(types & idr) || (types & parameterSets) != parameterSets))) return false;
        const auto length = static_cast<DWORD>(size);
        auto sample = MakeSample(length);
        ComPtr<IMFMediaBuffer> buffer;
        Check(sample->GetBufferByIndex(0, &buffer));
        {
            LockedBuffer lock(buffer.Get());
            std::memcpy(lock.data, data, length);
        }
        Check(buffer->SetCurrentLength(length));
        bool gotPicture = false;
        HRESULT result = transform_->ProcessInput(0, sample.Get(), 0);
        if (result == MF_E_NOTACCEPTING) {
            gotPicture = Drain(bgra, width, height);
            result = transform_->ProcessInput(0, sample.Get(), 0);
        }
        Check(result);
        needKey_ = false;
        return Drain(bgra, width, height) || gotPicture;
    } catch (...) {
        transform_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
        needKey_ = true;
        return false;
    }

private:
    void SelectNV12() {
        for (DWORD index = 0;; ++index) {
            ComPtr<IMFMediaType> type;
            Check(transform_->GetOutputAvailableType(0, index, &type));
            GUID subtype{};
            Check(type->GetGUID(MF_MT_SUBTYPE, &subtype));
            if (subtype == MFVideoFormat_NV12) {
                Check(transform_->SetOutputType(0, type.Get(), 0));
                return;
            }
        }
    }

    bool Drain(std::vector<uint8_t>& bgra, int& width, int& height) {
        bool decoded = false;
        for (int attempts = 0; attempts < 16; ++attempts) {
            ComPtr<IMFSample> sample;
            const HRESULT result = Pull(transform_.Get(), sample);
            if (result == MF_E_TRANSFORM_NEED_MORE_INPUT) return decoded;
            if (result == MF_E_TRANSFORM_STREAM_CHANGE) {
                SelectNV12();
                continue;
            }
            Check(result);
            if (sample) {
                Convert(sample.Get(), bgra, width, height);
                decoded = true;
            }
        }
        Check(E_UNEXPECTED);
        return false;
    }

    void Convert(IMFSample* sample, std::vector<uint8_t>& bgra, int& width, int& height) {
        ComPtr<IMFMediaType> type;
        Check(transform_->GetOutputCurrentType(0, &type));
        UINT32 frameWidth = 0, frameHeight = 0;
        Check(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &frameWidth, &frameHeight));
        if (!frameWidth || !frameHeight || (frameWidth | frameHeight) & 1 ||
            frameWidth > 1024 || frameHeight > 1024) Check(MF_E_INVALIDMEDIATYPE);
        MFVideoArea display{};
        int left = 0, top = 0, w = static_cast<int>(frameWidth), h = static_cast<int>(frameHeight);
        if (SUCCEEDED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&display), sizeof(display), nullptr)) ||
            SUCCEEDED(type->GetBlob(MF_MT_GEOMETRIC_APERTURE, reinterpret_cast<UINT8*>(&display), sizeof(display), nullptr))) {
            left = display.OffsetX.value;
            top = display.OffsetY.value;
            w = display.Area.cx;
            h = display.Area.cy;
            if (left < 0 || top < 0 || w <= 0 || h <= 0 ||
                w > static_cast<int>(frameWidth) - left || h > static_cast<int>(frameHeight) - top) Check(MF_E_INVALIDMEDIATYPE);
        }

        ComPtr<IMFMediaBuffer> buffer;
        Check(sample->ConvertToContiguousBuffer(&buffer));
        ComPtr<IMF2DBuffer> surface;
        UINT32 stride = frameWidth;
        if (FAILED(buffer.As(&surface))) type->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride);
        LockedBuffer lock(buffer.Get());
        if (stride < frameWidth || static_cast<uint64_t>(stride) * frameHeight * 3 / 2 > lock.size) Check(MF_E_INVALIDMEDIATYPE);
        const auto* uv = lock.data + static_cast<size_t>(stride) * frameHeight;
        bgra.resize(static_cast<size_t>(w) * h * 4);
        for (int y = 0; y < h; ++y) {
            const auto* luma = lock.data + static_cast<size_t>(y + top) * stride + left;
            const auto* chroma = uv + static_cast<size_t>((y + top) / 2) * stride;
            auto* dst = bgra.data() + static_cast<size_t>(y) * w * 4;
            for (int x = 0; x < w; ++x) {
                const int yy = 298 * (luma[x] - 16);
                const int i = (x + left) & ~1;
                const int u = chroma[i] - 128;
                const int v = chroma[i + 1] - 128;
                dst[4 * x] = Clip(yy + 516 * u);
                dst[4 * x + 1] = Clip(yy - 100 * u - 208 * v);
                dst[4 * x + 2] = Clip(yy + 409 * v);
                dst[4 * x + 3] = 255;
            }
        }
        width = w;
        height = h;
    }

    static uint8_t Clip(int value) {
        return static_cast<uint8_t>(std::clamp((value + 128) >> 8, 0, 255));
    }

    MediaRuntime runtime_;
    ComPtr<IMFTransform> transform_;
    bool needKey_ = true;
};
}

std::unique_ptr<VideoEncoder> WindowsVideoEncoder(int width, int height, int fps, int bitrate, std::string* error) try {
    if (width < 16 || width > 1024 || height < 16 || height > 1024 || fps <= 0 || bitrate <= 0) {
        Check(E_INVALIDARG);
    }
    auto encoder = std::make_unique<Encoder>(width, height, fps);
    encoder->Start(bitrate);
    return encoder;
} catch (HRESULT result) {
    VideoError(error, "Media Foundation H.264 encoder", result);
    return nullptr;
} catch (...) {
    VideoError(error, "Media Foundation H.264 encoder", E_OUTOFMEMORY);
    return nullptr;
}

std::unique_ptr<VideoDecoder> WindowsVideoDecoder(std::string* error) try {
    auto decoder = std::make_unique<Decoder>();
    decoder->Start();
    return decoder;
} catch (HRESULT result) {
    VideoError(error, "Media Foundation H.264 decoder", result);
    return nullptr;
} catch (...) {
    VideoError(error, "Media Foundation H.264 decoder", E_OUTOFMEMORY);
    return nullptr;
}
}
