#pragma once
// Shared by the two H.264 implementations (Windows' own in media_video.cpp, OpenH264 in media_openh264.cpp).
#include "media.h"

namespace folder_sync::addon::media {
// One bit per NAL unit type found in an Annex B buffer; 0 when the buffer is not well-formed Annex B.
unsigned NalTypes(const uint8_t* data, size_t size);
inline constexpr unsigned idr = 1u << 5;
inline constexpr unsigned parameterSets = (1u << 7) | (1u << 8);
inline constexpr unsigned picture = (1u << 1) | idr;
inline constexpr int minCodecDimension = 48;

std::unique_ptr<VideoEncoder> WindowsVideoEncoder(int width, int height, int fps, int bitrate, std::string* error);
std::unique_ptr<VideoDecoder> WindowsVideoDecoder(std::string* error);
}
