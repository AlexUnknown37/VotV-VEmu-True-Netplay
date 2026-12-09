// The bytes of a game file for the core: the file itself, or the game inside it when it is a ZIP (VEmu's ROM folder
// holds ZIPs, and VEmu too hands the core the unpacked bytes).
#pragma once
#include "miniz.h"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace netplay {
constexpr size_t RomMax = 64ull * 1024 * 1024;
// `extensions`: the core's own, as libretro lists them ("nes|fds"). `name`: the game's file name, inside the ZIP if one.
inline std::vector<uint8_t> RomBytes(const std::filesystem::path& file, std::string& error, const std::string& extensions = "sfc|smc",
                                     std::string* name = nullptr) {
    std::error_code failed;
    const auto size = std::filesystem::file_size(file, failed);
    if (failed || !size || size > RomMax) { error = "the game file cannot be read or is over 64 MiB"; return {}; }
    std::vector<uint8_t> bytes(size);
    std::ifstream in(file, std::ios::binary);
    if (!in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size))) { error = "the game file cannot be read"; return {}; }
    if (name) { const auto own = file.filename().u8string(); name->assign(own.begin(), own.end()); }
    if (size < 4 || bytes[0] != 'P' || bytes[1] != 'K' || bytes[2] != 3 || bytes[3] != 4) return bytes;
    // A ZIP: the first file inside with one of the core's endings, else the biggest one.
    const std::string endings = "|" + extensions + "|";
    mz_zip_archive zip{};
    if (!mz_zip_reader_init_mem(&zip, bytes.data(), bytes.size(), 0)) { error = "the game's ZIP file is damaged"; return {}; }
    int pick = -1; uint64_t pickSize = 0; bool named = false; std::string pickName;
    for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&zip) && !named; ++i) {
        mz_zip_archive_file_stat stat{};
        if (!mz_zip_reader_file_stat(&zip, i, &stat) || stat.m_is_directory || !stat.m_uncomp_size || stat.m_uncomp_size > RomMax) continue;
        std::string lower = stat.m_filename;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        const size_t dot = lower.rfind('.');
        named = dot != std::string::npos && dot + 1 < lower.size() && endings.find("|" + lower.substr(dot + 1) + "|") != std::string::npos;
        if (named || stat.m_uncomp_size > pickSize) { pick = static_cast<int>(i); pickSize = stat.m_uncomp_size; pickName = stat.m_filename; }
    }
    if (name) { // the bare file name: a folder inside the ZIP is not the game's name
        const size_t slash = pickName.find_last_of("/\\");
        *name = slash == std::string::npos ? pickName : pickName.substr(slash + 1);
    }
    std::vector<uint8_t> game(pick < 0 ? 0 : static_cast<size_t>(pickSize));
    if (pick < 0 || !mz_zip_reader_extract_to_mem(&zip, static_cast<mz_uint>(pick), game.data(), game.size(), 0)) { game.clear(); error = "the game's ZIP file holds no game that can be unpacked"; }
    mz_zip_reader_end(&zip);
    return game;
}
}
