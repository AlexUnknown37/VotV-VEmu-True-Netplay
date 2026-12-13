// Bridge between VotV-TrueNetplay's Lua mod (Scripts/main.lua) and main.dll: two append-only JSONL files
// (emu-in.jsonl written here and read by Lua; emu-out.jsonl written by Lua and read here).
#include "netplay_mod.h"
#include <fstream>
#include <mutex>

namespace netplay_mod::bridge {
namespace {
std::streamoff outOffset = 0;
std::mutex inMutex;
constexpr const char* kInFile = kVideoOnly ? "stream-in.jsonl" : "emu-in.jsonl";
constexpr const char* kOutFile = kVideoOnly ? "stream-out.jsonl" : "emu-out.jsonl";
fs::path File(const char* name) { return StateDirectory() / name; }
}

void Start() {
    std::error_code ec;
    fs::create_directories(StateDirectory(), ec);
    std::ofstream(File(kInFile), std::ios::trunc);
    std::ofstream(File(kOutFile), std::ios::trunc);
    outOffset = 0;
}

void ToLua(const std::string& line) {
    std::lock_guard lock(inMutex);
    std::ofstream(File(kInFile), std::ios::app | std::ios::binary) << line << '\n';
}

std::vector<std::string> TakeLua() {
    std::vector<std::string> lines;
    std::ifstream input(File(kOutFile), std::ios::binary);
    if (!input) return lines;
    input.seekg(0, std::ios::end);
    const auto size = static_cast<std::streamoff>(input.tellg());
    if (size < outOffset) outOffset = 0;
    input.seekg(outOffset);
    std::string line;
    while (std::getline(input, line)) {
        if (input.eof()) break; // mid-write; read next pass
        outOffset += static_cast<std::streamoff>(line.size()) + 1;
        if (!line.empty() && line.size() <= 32000) lines.push_back(line);
    }
    return lines;
}
}
