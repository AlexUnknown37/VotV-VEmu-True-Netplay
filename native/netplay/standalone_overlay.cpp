// Standalone DX11/ImGui overlay & keybinds for VotV True Netplay (used ONLY when VotV Folder Sync is not installed).
#include "netplay_mod.h"
#include "folder_sync/emu_ui.h"
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include "MinHook.h"
#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <fstream>
#include <mutex>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);
namespace netplay_mod {
namespace keys {
std::atomic<int> standaloneMenu{VK_F8}, standaloneSeat{VK_F9}, standalonePad{0};
namespace {
int waiting = 0;
int ignoreUp = 0;
bool menuDown = false;
std::string refused;
bool Modifier(int key) { return (key >= VK_SHIFT && key <= VK_MENU) || (key >= VK_LSHIFT && key <= VK_RMENU); }
std::string Save() {
    try {
        std::error_code ec;
        fs::create_directories(StateDirectory(), ec);
        std::ofstream output(StateDirectory() / "keys.json");
        output << nlohmann::json{
            {"menu", standaloneMenu.load()}, {"seat", standaloneSeat.load()}, {"pad", standalonePad.load()},
            {"names", Name(standaloneMenu.load()) + ", " + Name(standaloneSeat.load())}
        }.dump();
        if (!output.flush()) throw std::runtime_error("the file cannot be written");
        return {};
    } catch (const std::exception& ex) { return ex.what(); }
}
bool Usable(int combo) {
    const int key = Key(combo);
    return (combo & ~(0xFF | Shift | Ctrl | Alt)) == 0 && key >= 0x08 && key != VK_ESCAPE && key != VK_LWIN && key != VK_RWIN
        && !Modifier(key) && !emu::PadKey(key);
}
bool Pick(int key) {
    if (!waiting) return false;
    if (Modifier(key)) return true;
    const int which = waiting;
    waiting = 0; ignoreUp = key; refused.clear();
    if (key == VK_ESCAPE) return true;
    const auto held = [](int vk) { return (GetKeyState(vk) & 0x8000) != 0; };
    const int combo = key | (held(VK_SHIFT) ? Shift : 0) | (held(VK_CONTROL) ? Ctrl : 0) | (held(VK_MENU) ? Alt : 0);
    if (!Usable(combo)) refused = "That key cannot be used here: pick a key that does not play the console game (Shift, Ctrl and Alt only held with it).";
    else if (key == Key((which == 1 ? standaloneSeat : standaloneMenu).load())) refused = "That key is already used for the other one.";
    else {
        (which == 1 ? standaloneMenu : standaloneSeat).store(combo);
        if (const auto error = Save(); !error.empty()) refused = "The key works now but could not be saved: " + error;
    }
    return true;
}
}
void Load() {
    try {
        std::ifstream input(StateDirectory() / "keys.json");
        if (!input) return;
        const auto saved = nlohmann::json::parse(input);
        const int first = saved.value("menu", int(VK_F8)), second = saved.value("seat", int(VK_F9));
        if (Usable(first) && Usable(second) && Key(first) != Key(second)) { standaloneMenu.store(first); standaloneSeat.store(second); }
        else Log("keys.json names keys that cannot be used; F8 and F9 are used");
        standalonePad.store(std::clamp(saved.value("pad", 0), -1, 4));
    } catch (const std::exception& ex) { Log(std::string("Cannot read keys.json, F8 and F9 are used: ") + ex.what()); }
}
void Draw() {
    ImGui::SeparatorText("Keys");
    const struct { int which; const std::atomic<int>* key; const char* what; } rows[] = {
        {1, &standaloneMenu, "Open or close this menu"}, {2, &standaloneSeat, "Join or leave a console game at its TV"}};
    for (const auto& row : rows) {
        ImGui::PushID(row.which);
        if (waiting == row.which) ImGui::TextUnformatted("Press the new key, with Shift, Ctrl or Alt held if you like (Esc keeps the old one)...");
        else if (ImGui::Button("Change")) { waiting = row.which; refused.clear(); }
        ImGui::SameLine();
        ImGui::Text("%s: %s", row.what, Name(row.key->load()).c_str());
        ImGui::PopID();
    }
    if (!refused.empty()) ImGui::TextWrapped("%s", refused.c_str());
    ImGui::TextWrapped("The menu key never reaches the game, so pick one the game does not use (it saves with F5 and F6).");
    static const char* pads[] = {"Any gamepad", "Gamepad 1", "Gamepad 2", "Gamepad 3", "Gamepad 4", "Keyboard only"};
    int chosen = standalonePad.load() < 0 ? 5 : standalonePad.load();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
    if (ImGui::Combo("Controller when you play along at a console", &chosen, pads, 6)) {
        standalonePad.store(chosen == 5 ? -1 : chosen);
        if (const auto error = Save(); !error.empty()) refused = "The controller works now but could not be saved: " + error;
    }
    ImGui::TextWrapped("The buttons are those you set in VEmu for that kind of console (VEmu's F9 menu > Controls at your own console, "
        "or its keymaps folder); without them, the usual keys. Xbox-style gamepads, and any gamepad through Steam Input.");
}
}

namespace standalone {
namespace {
using PresentFn = HRESULT(__stdcall*)(IDXGISwapChain*, UINT, UINT);
using ResizeFn = HRESULT(__stdcall*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
PresentFn present = nullptr;
ResizeFn resize = nullptr;
using CursorFn = BOOL(WINAPI*)(int, int);
using ClipFn = BOOL(WINAPI*)(const RECT*);
CursorFn moveCursor = nullptr;
ClipFn clipCursor = nullptr;
std::recursive_mutex uiMutex;
ID3D11Device* device = nullptr;
ID3D11DeviceContext* context = nullptr;
ID3D11RenderTargetView* target = nullptr;
IDXGISwapChain* gameSwap = nullptr;
ImGuiContext* imgui = nullptr;
HWND gameWindow = nullptr;
WNDPROC previousProc = nullptr;
bool open = false;
std::atomic<bool> captureCursor{false};
int cursorIncrements = 0;

void Visibility(bool value) {
    if (open == value) return;
    open = value;
    keys::waiting = 0;
    captureCursor.store(value);
    if (open) ClipCursor(nullptr);
    if (imgui) { ImGui::GetIO().MouseDrawCursor = open; ImGui::GetIO().ClearInputKeys(); }
    if (gameWindow) PostMessageW(gameWindow, WM_NULL, 0, 0);
}
void SyncCursor() {
    if (open && !cursorIncrements) do { ++cursorIncrements; } while (ShowCursor(TRUE) < 0 && cursorIncrements < 32);
    if (!open) while (cursorIncrements > 0) { ShowCursor(FALSE); --cursorIncrements; }
}
BOOL WINAPI MoveCursor(int x, int y) {
    if (enabled.load() && captureCursor.load() && GetForegroundWindow() == gameWindow) return TRUE;
    return moveCursor(x, y);
}
BOOL WINAPI Clip(const RECT* rect) {
    if (rect && enabled.load() && captureCursor.load() && GetForegroundWindow() == gameWindow) return TRUE;
    return clipCursor(rect);
}
LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    std::unique_lock lock(uiMutex);
    if (imgui) {
        ImGui::SetCurrentContext(imgui);
        if (!enabled.load()) Visibility(false);
        SyncCursor();
        const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN, up = message == WM_KEYUP || message == WM_SYSKEYUP;
        const int key = down || up ? static_cast<int>(wparam) : 0;
        if (enabled.load() && down && keys::Pick(key)) return 0;
        if (up && key == keys::ignoreUp) { keys::ignoreUp = 0; return 0; }
        if (const int menu = keys::Menu(); enabled.load() && key && key == keys::Key(menu)) {
            if (down && !(lparam & (1 << 30))) keys::menuDown = keys::Held(menu, false);
            if (keys::menuDown) {
                if (up) { keys::menuDown = false; Visibility(!open); }
                return 0;
            }
        }
        if (const int seat = keys::Seat(); enabled.load() && key && key == keys::Key(seat) && (up || keys::Held(seat, false)) && emu::SeatKey()) return 0;
        if (enabled.load() && open) {
            ImGui_ImplWin32_WndProcHandler(window, message, wparam, lparam);
            if (message == WM_SETCURSOR && LOWORD(lparam) == HTCLIENT) { SetCursor(nullptr); return TRUE; }
            if ((message >= WM_MOUSEFIRST && message <= WM_MOUSELAST)
                || (message >= WM_KEYFIRST && message <= WM_KEYLAST) || message == WM_CHAR) return 0;
            if (message == WM_INPUT) return DefWindowProcW(window, message, wparam, lparam);
        }
    }
    auto forward = previousProc;
    lock.unlock();
    return forward ? CallWindowProcW(forward, window, message, wparam, lparam) : DefWindowProcW(window, message, wparam, lparam);
}
void ReleaseTarget() { if (target) { target->Release(); target = nullptr; } }
bool Initialize(IDXGISwapChain* swap) {
    DXGI_SWAP_CHAIN_DESC description{};
    if (FAILED(swap->GetDesc(&description)) || !description.OutputWindow) return false;
    DWORD pid{}; GetWindowThreadProcessId(description.OutputWindow, &pid);
    if (pid != GetCurrentProcessId() || !IsWindowVisible(description.OutputWindow)) return false;
    if (FAILED(swap->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&device)))) return false;
    device->GetImmediateContext(&context);
    gameSwap = swap; gameWindow = description.OutputWindow;
    imgui = ImGui::CreateContext(); ImGui::SetCurrentContext(imgui);
    auto& io = ImGui::GetIO(); io.IniFilename = nullptr; io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    ImGui::StyleColorsDark();
    const bool win32Ready = ImGui_ImplWin32_Init(gameWindow);
    const bool dx11Ready = win32Ready && ImGui_ImplDX11_Init(device, context);
    if (dx11Ready)
        previousProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(gameWindow, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&WindowProc)));
    if (!previousProc) {
        Log(dx11Ready ? "Cannot attach standalone overlay window input" : "True Netplay standalone overlay initialization failed");
        if (dx11Ready) ImGui_ImplDX11_Shutdown();
        if (win32Ready) ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext(imgui); imgui = nullptr;
        context->Release(); context = nullptr; device->Release(); device = nullptr;
        gameSwap = nullptr; gameWindow = nullptr;
        return false;
    }
    Log((kVideoOnly ? std::string("VEmu MP Video Streaming") : std::string("VotV True Netplay"))
        + " standalone DX11 overlay initialized; press " + keys::Name(keys::Menu()));
    return true;
}
void DrawMenu() {
    ImGui::TextWrapped("%s", AdapterStatus().c_str());
    ImGui::TextDisabled("VEmu user data: %s", Utf8(EmulationDirectory()).c_str());
    emu_host_api::UiState s{};
    emu::FillUi(s);
    emu_host_api::DrawConsolesUi(s, keys::Name(keys::Seat()), keys::Pad(), false,
        [](emu_host_api::UiAction action, int arg) { emu::HandleUiAction(action, arg); });
    keys::Draw();
}
HRESULT __stdcall Present(IDXGISwapChain* swap, UINT interval, UINT flags) {
    {
        std::lock_guard lock(uiMutex);
        if (enabled.load() && !imgui) Initialize(swap);
        if (imgui && swap == gameSwap) {
            ImGui::SetCurrentContext(imgui);
            if (!enabled.load()) Visibility(false);
            emu::Present(context);
            const std::string notice = open ? std::string() : emu::Notice();
            if (open || !notice.empty()) {
                if (!target) {
                    ID3D11Texture2D* buffer = nullptr;
                    if (SUCCEEDED(swap->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&buffer)))) {
                        device->CreateRenderTargetView(buffer, nullptr, &target); buffer->Release();
                    }
                }
                if (target) {
                    ImGui_ImplDX11_NewFrame(); ImGui_ImplWin32_NewFrame(); ImGui::NewFrame();
                    ImGui::SetNextWindowSize(ImVec2(760, 480), ImGuiCond_FirstUseEver);
                    ImGui::SetNextWindowPos(ImVec2(30, 30), ImGuiCond_FirstUseEver);
                    if (open) {
                        bool stillOpen = true;
                        const std::string title = (kVideoOnly ? "VEmu MP Video Streaming | " : "VotV True Netplay | ") + keys::Name(keys::Menu()) + "###netplay-menu";
                        if (ImGui::Begin(title.c_str(), &stillOpen)) {
                            try { DrawMenu(); } catch (const std::exception& ex) { ImGui::TextWrapped("%s", ex.what()); }
                        }
                        ImGui::End(); if (!stillOpen) Visibility(false);
                    } else {
                        ImGui::SetNextWindowPos(ImVec2(ImGui::GetIO().DisplaySize.x * 0.5f, 12), ImGuiCond_Always, ImVec2(0.5f, 0));
                        ImGui::SetNextWindowBgAlpha(0.75f);
                        if (ImGui::Begin("##netplay-notice", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize
                            | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings))
                            ImGui::TextUnformatted(notice.c_str());
                        ImGui::End();
                    }
                    ImGui::Render();
                    ID3D11RenderTargetView* originalTarget = nullptr; ID3D11DepthStencilView* originalDepth = nullptr;
                    context->OMGetRenderTargets(1, &originalTarget, &originalDepth);
                    context->OMSetRenderTargets(1, &target, nullptr);
                    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
                    context->OMSetRenderTargets(1, &originalTarget, originalDepth);
                    if (originalTarget) originalTarget->Release(); if (originalDepth) originalDepth->Release();
                }
            }
        }
    }
    return present(swap, interval, flags);
}
HRESULT __stdcall Resize(IDXGISwapChain* swap, UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags) {
    { std::lock_guard lock(uiMutex); if (swap == gameSwap) ReleaseTarget(); }
    return resize(swap, count, width, height, format, flags);
}
}
bool InstallOverlay() {
    if (present) return true;
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW wc{}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = instance; wc.lpszClassName = kVideoOnly ? L"VotVVEmuStreamDxProbe" : L"VotVTrueNetplayDxProbe";
    RegisterClassW(&wc);
    HWND window = CreateWindowW(wc.lpszClassName, L"", WS_OVERLAPPED, 0, 0, 32, 32, nullptr, nullptr, instance, nullptr);
    if (!window) return false;
    DXGI_SWAP_CHAIN_DESC desc{}; desc.BufferCount = 1; desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; desc.OutputWindow = window; desc.SampleDesc.Count = 1; desc.Windowed = TRUE;
    IDXGISwapChain* swap = nullptr; ID3D11Device* probeDevice = nullptr; ID3D11DeviceContext* probeContext = nullptr;
    HRESULT result = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &desc, &swap, &probeDevice, nullptr, &probeContext);
    bool ready = false;
    if (SUCCEEDED(result)) {
        auto** table = *reinterpret_cast<void***>(swap);
        void* presentTarget = table[8]; void* resizeTarget = table[13];
        if (MH_CreateHook(presentTarget, reinterpret_cast<void*>(&Present), reinterpret_cast<void**>(&present)) == MH_OK) {
            if (MH_CreateHook(resizeTarget, reinterpret_cast<void*>(&Resize), reinterpret_cast<void**>(&resize)) == MH_OK) {
                ready = MH_QueueEnableHook(presentTarget) == MH_OK && MH_QueueEnableHook(resizeTarget) == MH_OK
                    && MH_ApplyQueued() == MH_OK;
                if (!ready) { MH_DisableHook(presentTarget); MH_DisableHook(resizeTarget); MH_RemoveHook(resizeTarget); }
            }
            if (!ready) { MH_RemoveHook(presentTarget); present = nullptr; resize = nullptr; }
        }
    }
    if (probeContext) probeContext->Release(); if (probeDevice) probeDevice->Release(); if (swap) swap->Release();
    DestroyWindow(window); UnregisterClassW(wc.lpszClassName, instance);
    if (ready) {
        auto user = GetModuleHandleW(L"user32.dll");
        auto move = reinterpret_cast<void*>(GetProcAddress(user, "SetCursorPos"));
        auto clip = reinterpret_cast<void*>(GetProcAddress(user, "ClipCursor"));
        if (move && MH_CreateHook(move, reinterpret_cast<void*>(&MoveCursor), reinterpret_cast<void**>(&moveCursor)) == MH_OK)
            MH_EnableHook(move);
        if (clip && MH_CreateHook(clip, reinterpret_cast<void*>(&Clip), reinterpret_cast<void**>(&clipCursor)) == MH_OK)
            MH_EnableHook(clip);
        Log(kVideoOnly ? "VEmu MP Video Streaming standalone DX11 hooks installed" : "VotV True Netplay standalone DX11 hooks installed");
    }
    return ready;
}
}
}
