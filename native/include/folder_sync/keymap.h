// A guest's controls at another player's console, in VEmu's own keymap format (keymaps\<system>.ini in the player's
// VEmu folder, VEmu 0.9.9 and 1.x): "<Unreal key name> = <action>[, <action>...]", actions being libretro buttons
// (B A X Y L R L2 R2 L3 R3 Select Start DPad_Up ...) or sticks (Stick_L_X ... with an optional ":<scale>").
// Players rebind these in VEmu itself (its F9 menu > Controls), so a guest plays with the controls they already use.
#pragma once
#include <windows.h>
#include <xinput.h>
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace folder_sync::keymap {
enum class From { Key, Button, LeftTrigger, RightTrigger, Axis, AxisDir };
// Key: code = Windows key; Button: code = XINPUT_GAMEPAD_* bit; Axis: code = XInput thumb 0..3 (left x, left y,
// right x, right y); AxisDir: that thumb pushed toward sign (-1 or +1).
struct Bind {
    From from = From::Key; int code = 0; int sign = 0;
    int button = -1;    // libretro button id 0..15, or -1
    int stick = -1;     // libretro stick axis 0..3 (left x, left y, right x, right y; y down is positive), or -1
    float scale = 1.0f; // the stick's amount: a key pushes it this far, an axis is multiplied by it
};
struct Layout {
    std::vector<Bind> binds;
    bool stickBound = false; // a pad's left stick is bound to something; when not, it works the D-pad (SNES and the like)
};

inline std::string Lower(std::string text) { for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); return text; }
inline std::string Trim(const std::string& text) {
    const size_t first = text.find_first_not_of(" \t\r\n");
    return first == std::string::npos ? std::string() : text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

// Key name -> action text, from one keymap file: the lines outside [player2], [player3]... and [global] sections. Later
// lines for the same key win; a per-game file read after the system's replaces only the keys it names.
inline void Lines(const std::string& text, std::map<std::string, std::string>& into) {
    bool use = true;
    size_t at = text.rfind("\xEF\xBB\xBF", 0) == 0 ? 3 : 0; // a file saved with a UTF-8 mark at its start
    while (at < text.size()) {
        const size_t end = (std::min)(text.find('\n', at), text.size());
        const std::string line = Trim(text.substr(at, end - at));
        at = end + 1;
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (line[0] == '[') { const std::string section = Lower(line); use = (section.rfind("[player", 0) != 0 || section == "[player1]") && section != "[global]"; continue; }
        const size_t equals = line.find('=');
        if (!use || equals == std::string::npos) continue;
        const std::string key = Lower(Trim(line.substr(0, equals)));
        if (!key.empty()) into[key] = Trim(line.substr(equals + 1));
    }
}

inline bool Source(const std::string& name, Bind& bind) { // an Unreal key name (lower case) -> where it is read
    static const std::map<std::string, std::pair<From, int>> pad = {
        {"gamepad_dpad_up", {From::Button, XINPUT_GAMEPAD_DPAD_UP}}, {"gamepad_dpad_down", {From::Button, XINPUT_GAMEPAD_DPAD_DOWN}},
        {"gamepad_dpad_left", {From::Button, XINPUT_GAMEPAD_DPAD_LEFT}}, {"gamepad_dpad_right", {From::Button, XINPUT_GAMEPAD_DPAD_RIGHT}},
        {"gamepad_facebutton_bottom", {From::Button, XINPUT_GAMEPAD_A}}, {"gamepad_facebutton_right", {From::Button, XINPUT_GAMEPAD_B}},
        {"gamepad_facebutton_left", {From::Button, XINPUT_GAMEPAD_X}}, {"gamepad_facebutton_top", {From::Button, XINPUT_GAMEPAD_Y}},
        {"gamepad_leftshoulder", {From::Button, XINPUT_GAMEPAD_LEFT_SHOULDER}}, {"gamepad_rightshoulder", {From::Button, XINPUT_GAMEPAD_RIGHT_SHOULDER}},
        {"gamepad_special_left", {From::Button, XINPUT_GAMEPAD_BACK}}, {"gamepad_special_right", {From::Button, XINPUT_GAMEPAD_START}},
        {"gamepad_leftthumbstick", {From::Button, XINPUT_GAMEPAD_LEFT_THUMB}}, {"gamepad_rightthumbstick", {From::Button, XINPUT_GAMEPAD_RIGHT_THUMB}},
        {"gamepad_lefttrigger", {From::LeftTrigger, 0}}, {"gamepad_lefttriggeraxis", {From::LeftTrigger, 0}},
        {"gamepad_righttrigger", {From::RightTrigger, 0}}, {"gamepad_righttriggeraxis", {From::RightTrigger, 0}},
        {"gamepad_leftx", {From::Axis, 0}}, {"gamepad_lefty", {From::Axis, 1}}, {"gamepad_rightx", {From::Axis, 2}}, {"gamepad_righty", {From::Axis, 3}},
    };
    static const std::map<std::string, int> keys = {
        {"up", VK_UP}, {"down", VK_DOWN}, {"left", VK_LEFT}, {"right", VK_RIGHT}, {"enter", VK_RETURN}, {"spacebar", VK_SPACE},
        {"leftshift", VK_LSHIFT}, {"rightshift", VK_RSHIFT}, {"leftcontrol", VK_LCONTROL}, {"rightcontrol", VK_RCONTROL},
        {"leftalt", VK_LMENU}, {"rightalt", VK_RMENU}, {"tab", VK_TAB}, {"backspace", VK_BACK}, {"escape", VK_ESCAPE},
        {"capslock", VK_CAPITAL}, {"insert", VK_INSERT}, {"delete", VK_DELETE}, {"home", VK_HOME}, {"end", VK_END},
        {"pageup", VK_PRIOR}, {"pagedown", VK_NEXT}, {"pause", VK_PAUSE}, {"multiply", VK_MULTIPLY}, {"add", VK_ADD},
        {"subtract", VK_SUBTRACT}, {"decimal", VK_DECIMAL}, {"divide", VK_DIVIDE}, {"semicolon", VK_OEM_1}, {"equals", VK_OEM_PLUS},
        {"comma", VK_OEM_COMMA}, {"hyphen", VK_OEM_MINUS}, {"period", VK_OEM_PERIOD}, {"slash", VK_OEM_2}, {"tilde", VK_OEM_3},
        {"leftbracket", VK_OEM_4}, {"backslash", VK_OEM_5}, {"rightbracket", VK_OEM_6}, {"apostrophe", VK_OEM_7},
    };
    static const char* digits[] = {"zero", "one", "two", "three", "four", "five", "six", "seven", "eight", "nine"};
    if (const auto found = pad.find(name); found != pad.end()) { bind.from = found->second.first; bind.code = found->second.second; return true; }
    for (int side = 0; side < 2; ++side) { // Gamepad_LeftStick_Up and the like: one direction of a stick
        const std::string prefix = side ? "gamepad_rightstick_" : "gamepad_leftstick_";
        if (name.rfind(prefix, 0) != 0) continue;
        const std::string way = name.substr(prefix.size());
        const int axis = side * 2 + (way == "up" || way == "down" ? 1 : 0);
        if (way != "up" && way != "down" && way != "left" && way != "right") return false;
        bind.from = From::AxisDir; bind.code = axis; bind.sign = way == "up" || way == "right" ? 1 : -1; // XInput's y is up
        return true;
    }
    bind.from = From::Key;
    if (const auto found = keys.find(name); found != keys.end()) { bind.code = found->second; return true; }
    if (name.size() == 1 && std::isalnum(static_cast<unsigned char>(name[0]))) { bind.code = std::toupper(static_cast<unsigned char>(name[0])); return true; }
    for (int i = 0; i < 10; ++i) {
        if (name == digits[i]) { bind.code = '0' + i; return true; }
        if (name == std::string("numpad") + digits[i]) { bind.code = VK_NUMPAD0 + i; return true; }
    }
    if (name.size() >= 2 && name.size() <= 3 && name[0] == 'f') { const int n = std::atoi(name.c_str() + 1); if (n >= 1 && n <= 12) { bind.code = VK_F1 + n - 1; return true; } }
    return false;
}

inline Layout Build(const std::map<std::string, std::string>& lines) {
    static const std::map<std::string, int> buttons = {
        {"b", 0}, {"y", 1}, {"select", 2}, {"start", 3}, {"dpad_up", 4}, {"dpad_down", 5}, {"dpad_left", 6}, {"dpad_right", 7},
        {"a", 8}, {"x", 9}, {"l", 10}, {"r", 11}, {"l2", 12}, {"r2", 13}, {"l3", 14}, {"r3", 15}};
    static const std::map<std::string, int> sticks = {{"stick_l_x", 0}, {"stick_l_y", 1}, {"stick_r_x", 2}, {"stick_r_y", 3}};
    Layout layout;
    for (const auto& [key, actions] : lines) {
        Bind source;
        if (!Source(key, source)) continue; // a key this mod does not read (a mouse button, a rare key)
        for (size_t at = 0; at <= actions.size();) {
            const size_t end = (std::min)(actions.find(',', at), actions.size());
            std::string action = Lower(Trim(actions.substr(at, end - at)));
            at = end + 1;
            if (action.size() > 3 && action[0] == 'p' && std::isdigit(static_cast<unsigned char>(action[1])) && action[2] == ':') {
                if (action[1] != '1') continue; // for another controller of the same PC: a guest has one
                action = Trim(action.substr(3));
            }
            const size_t colon = action.find(':');
            const std::string name = Trim(action.substr(0, colon));
            Bind bind = source;
            if (const auto button = buttons.find(name); button != buttons.end()) {
                if (source.from == From::Axis) continue; // a whole axis cannot press one button
                bind.button = button->second;
            } else if (const auto stick = sticks.find(name); stick != sticks.end()) {
                bind.stick = stick->second;
                if (colon != std::string::npos) bind.scale = std::clamp(std::strtof(action.c_str() + colon + 1, nullptr), -4.0f, 4.0f);
            } else continue;
            if ((source.from == From::Axis || source.from == From::AxisDir) && source.code < 2) layout.stickBound = true;
            layout.binds.push_back(bind);
        }
    }
    return layout;
}

// When the player's VEmu has no keymap for the system: VEmu 1.1.1's own N64 layout, and for every other system the
// layout this mod always had (the pad's left stick works the D-pad there, as nothing binds it).
// shortcut: two built-in layouts; a system whose VEmu layout differs much (PlayStation's analog sticks) gets the
// N64 one's stick lines only from the player's own VEmu file.
inline std::string Defaults(const std::string& system) {
    if (system == "n64") return
        "Up = DPad_Up\nDown = DPad_Down\nLeft = DPad_Left\nRight = DPad_Right\nZ = B\nX = Y\nI = X\nK = A\nJ = L\nL = R\nQ = Select\n"
        "E = R2\nLeftShift = L2\nEnter = Start\nW = Stick_L_Y:-1.0\nS = Stick_L_Y:+1.0\nA = Stick_L_X:-1.0\nD = Stick_L_X:+1.0\n"
        "Gamepad_DPad_Up = DPad_Up\nGamepad_DPad_Down = DPad_Down\nGamepad_DPad_Left = DPad_Left\nGamepad_DPad_Right = DPad_Right\n"
        "Gamepad_FaceButton_Bottom = B\nGamepad_FaceButton_Left = Y\nGamepad_FaceButton_Top = X\nGamepad_FaceButton_Right = A\n"
        "Gamepad_LeftShoulder = Select\nGamepad_RightShoulder = R2\nGamepad_LeftTrigger = L2\nGamepad_Special_Right = Start\n"
        "Gamepad_LeftX = Stick_L_X\nGamepad_LeftY = Stick_L_Y\nGamepad_RightX = Stick_R_X\nGamepad_RightY = Stick_R_Y\n";
    return
        "Up = DPad_Up\nDown = DPad_Down\nLeft = DPad_Left\nRight = DPad_Right\nZ = B\nX = A\nA = Y\nS = X\nQ = L\nW = R\nD = L2\nC = R2\n"
        "Enter = Start\nRightShift = Select\n"
        "Gamepad_DPad_Up = DPad_Up\nGamepad_DPad_Down = DPad_Down\nGamepad_DPad_Left = DPad_Left\nGamepad_DPad_Right = DPad_Right\n"
        "Gamepad_FaceButton_Bottom = B\nGamepad_FaceButton_Right = A\nGamepad_FaceButton_Left = Y\nGamepad_FaceButton_Top = X\n"
        "Gamepad_LeftShoulder = L\nGamepad_RightShoulder = R\nGamepad_LeftTrigger = L2\nGamepad_RightTrigger = R2\n"
        "Gamepad_Special_Left = Select\nGamepad_Special_Right = Start\nGamepad_LeftThumbstick = L3\nGamepad_RightThumbstick = R3\n";
}

// A system name or a game name from another player, used only to pick a file in this player's keymaps folder.
inline bool SafeSystem(const std::string& name) {
    static const char* devices[] = {"con", "prn", "aux", "nul"};
    if (name.empty() || name.size() > 16) return false;
    for (const char c : name) if (!std::islower(static_cast<unsigned char>(c)) && !std::isdigit(static_cast<unsigned char>(c)) && c != '_' && c != '-') return false;
    for (const char* device : devices) if (name == device) return false;
    return !((name.rfind("com", 0) == 0 || name.rfind("lpt", 0) == 0) && name.size() == 4 && std::isdigit(static_cast<unsigned char>(name[3])));
}
inline bool SafeGame(const std::string& name) {
    if (name.empty() || name.size() > 120 || name.find("..") != std::string::npos || name.back() == '.' || name.back() == ' ') return false;
    for (const char c : name) if (static_cast<unsigned char>(c) < 0x20 || std::string("\\/:*?\"<>|").find(c) != std::string::npos) return false;
    return true;
}
// The system of a ROM, VEmu's way: the folder under roms\ it sits in (roms\n64\..., also deeper down); else from a
// known extension, or none.
inline std::string SystemOf(const std::wstring& romPath) {
    const auto ascii = [](const std::wstring& text) { std::string out; for (const wchar_t c : text) out += c < 0x80 ? static_cast<char>(std::tolower(c)) : '?'; return out; };
    const std::filesystem::path path(romPath);
    std::vector<std::wstring> folders;
    for (const auto& part : path.parent_path()) folders.push_back(part.wstring());
    for (size_t i = folders.size(); i-- > 1;) // the folder right under the last "roms" in the path
        if (_wcsicmp(folders[i - 1].c_str(), L"roms") == 0) { if (const std::string system = ascii(folders[i]); SafeSystem(system)) return system; break; }
    const std::string ext = ascii(path.extension().wstring());
    if (ext == ".z64" || ext == ".v64" || ext == ".n64") return "n64";
    if (ext == ".sfc" || ext == ".smc") return "snes";
    for (const char* same : {".nes", ".gb", ".gbc", ".gba", ".pce"}) if (ext == same) return ext.substr(1);
    return {};
}
}
