#pragma once
#include <array>
#include <span>
#include <vector>
#include <optional>
#include <cstring>
#include <stdexcept>
#include <cstdint>

namespace folder_sync::addon_wire {
// An independent envelope, deliberately unrelated to Multivoid's packet framing/version.
inline constexpr std::array<uint8_t, 16> magic{'V','o','t','V','F','o','l','d','e','r','S','y','n','c',0xD3,0x71};
inline constexpr size_t headerSize = 36;
// Build carries building-sync JSON; addons older than 0.3 refuse kind 5 in Decode and drop it.
// Emu carries emulator control JSON, Live carries video, sound and buttons; addons older than 0.5 drop both.
enum class Kind : uint8_t { Hello = 1, Ack = 2, Confirm = 3, Data = 4, Build = 5, Emu = 6, Live = 7 };
struct Packet { Kind kind; uint64_t sender, receiver; std::span<const uint8_t> body; };
inline bool IsOurs(std::span<const uint8_t> bytes) {
    return bytes.size() >= magic.size() && std::memcmp(bytes.data(), magic.data(), magic.size()) == 0;
}
inline std::optional<Packet> Decode(std::span<const uint8_t> bytes) {
    if (!IsOurs(bytes) || bytes.size() < headerSize || bytes.size() > headerSize + 33000
        || bytes[16] != 1 || bytes[18] || bytes[19] || bytes[17] < 1 || bytes[17] > 7) return {};
    Packet result{static_cast<Kind>(bytes[17]), 0, 0, bytes.subspan(headerSize)};
    std::memcpy(&result.sender, bytes.data() + 20, 8); std::memcpy(&result.receiver, bytes.data() + 28, 8);
    if (!result.sender || (result.kind == Kind::Hello ? result.receiver != 0 : result.receiver == 0)) return {};
    const bool carriesBody = result.kind >= Kind::Data;
    if (carriesBody ? result.body.empty() : !result.body.empty()) return {};
    return result;
}
inline std::vector<uint8_t> Encode(Kind kind, uint64_t sender, uint64_t receiver, std::span<const uint8_t> body = {}) {
    if (body.size() > 33000) throw std::runtime_error("Addon packet exceeds limit");
    std::vector<uint8_t> result(headerSize + body.size());
    std::memcpy(result.data(), magic.data(), magic.size()); result[16] = 1; result[17] = static_cast<uint8_t>(kind);
    std::memcpy(result.data() + 20, &sender, 8); std::memcpy(result.data() + 28, &receiver, 8);
    if (!body.empty()) std::memcpy(result.data() + headerSize, body.data(), body.size());
    if (!Decode(result)) throw std::runtime_error("Invalid addon packet");
    return result;
}
}
