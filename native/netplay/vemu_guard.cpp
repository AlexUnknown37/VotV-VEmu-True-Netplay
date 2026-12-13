#include "netplay_mod.h"
#include <windows.h>
#include <psapi.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <cwctype>

// VEmu keeps one lock around an engine call it makes every frame (is the game paused?) and takes the same lock again
// in its handler for every destroyed actor. When another mod destroys an actor inside that call, the second take
// fails: on Windows the mod loader then drops VEmu's handler for the rest of the session, and the game crashes once a
// console is destroyed (about five seconds after the host quits); under Proton the failure cannot even be raised and
// the destroy is cut short. So, inside VEmu only, a thread's second take of a lock it already holds is let through.
// Done in memory; VEmu's files are not touched. tools/lab-vemu-relock.lua forces the situation.
namespace netplay_mod {
namespace {
using MutexCall = int(__cdecl*)(void*);
MutexCall realLock, realUnlock;
struct Held { void* lock; int extra; };
thread_local Held held[4];

int __cdecl Lock(void* lock) {
    const int result = realLock(lock);
    if (result == 0) return 0;
    for (auto& h : held) if (h.extra == 0 || h.lock == lock) { h.lock = lock; ++h.extra; return 0; }
    return result;
}
int __cdecl Unlock(void* lock) {
    for (auto& h : held) if (h.extra > 0 && h.lock == lock) { --h.extra; return 0; }
    return realUnlock(lock);
}

void** ImportSlot(HMODULE module, const char* name) {
    auto* base = reinterpret_cast<BYTE*>(module);
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return nullptr;
    for (auto* d = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); d->Name; ++d) {
        if (_stricmp(reinterpret_cast<const char*>(base + d->Name), "MSVCP140.dll") != 0 || !d->OriginalFirstThunk) continue;
        auto* names = reinterpret_cast<IMAGE_THUNK_DATA*>(base + d->OriginalFirstThunk);
        auto* slots = reinterpret_cast<IMAGE_THUNK_DATA*>(base + d->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++slots) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            if (std::strcmp(reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData)->Name, name) == 0)
                return reinterpret_cast<void**>(&slots->u1.Function);
        }
    }
    return nullptr;
}
bool Write(void** slot, void* value) {
    DWORD old = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) return false;
    *slot = value;
    return VirtualProtect(slot, sizeof(void*), old, &old) != 0;
}

bool InRuntime(void* address) {
    HMODULE owner{};
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(address), &owner) && owner == GetModuleHandleW(L"msvcp140.dll");
}

const BYTE portHead[] = {0x48, 0x8b, 0x01, 0x45, 0x0f, 0xb6, 0xd9, 0x45, 0x8b, 0xc8, 0x48, 0x8b, 0x88, 0x20, 0x01, 0x00, 0x00,
                         0x48, 0x85, 0xc9, 0x74, 0x46, 0x83, 0xfa};
const BYTE portTail[] = {0x73, 0x41, 0x41, 0x83, 0xf8, 0x20, 0x73, 0x3b, 0x8b, 0xc2, 0x4c, 0x8d, 0x04, 0x81};
std::mutex portsLock;
HMODULE portsOf = nullptr;
BYTE* portLimit = nullptr;
std::atomic<bool> guestsPlay{false};

bool IsLimit(const BYTE* at) {
    return (*at == 4 || *at == 1) && !std::memcmp(at - sizeof(portHead), portHead, sizeof(portHead)) && !std::memcmp(at + 1, portTail, sizeof(portTail));
}
void ApplyPorts() {
    HMODULE kept{};
    if (!portLimit || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(portLimit), &kept)) return;
    const BYTE want = guestsPlay.load() ? 1 : 4;
    DWORD old = 0;
    if (kept == portsOf && IsLimit(portLimit) && *portLimit != want && VirtualProtect(portLimit, 1, PAGE_EXECUTE_READWRITE, &old)) {
        *portLimit = want;
        VirtualProtect(portLimit, 1, old, &old);
        FlushInstructionCache(GetCurrentProcess(), portLimit, 1);
    }
    FreeLibrary(kept);
}
void FindPorts(HMODULE module) {
    std::lock_guard lock(portsLock);
    if (module != portsOf) {
        portsOf = module; portLimit = nullptr;
        auto* base = reinterpret_cast<BYTE*>(module);
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
        auto* section = IMAGE_FIRST_SECTION(nt);
        int found = 0;
        for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
            if (!(section->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
            BYTE* const end = base + section->VirtualAddress + section->Misc.VirtualSize;
            for (BYTE* at = base + section->VirtualAddress; (at = std::search(at, end, std::begin(portHead), std::end(portHead))) != end; ++at)
                if (static_cast<size_t>(end - at) > sizeof(portHead) + sizeof(portTail) && IsLimit(at + sizeof(portHead))) { portLimit = at + sizeof(portHead); ++found; }
        }
        if (found != 1) portLimit = nullptr;
        Log(portLimit ? "VEmu's button routine found: while a guest plays at my console, VEmu itself writes player 1 only"
                      : "VEmu's button routine not found in this VEmu version: it may let go of a guest's buttons");
    }
    ApplyPorts();
}
}

void GuestPorts(bool guests) {
    if (guestsPlay.exchange(guests) == guests) return;
    std::lock_guard lock(portsLock);
    ApplyPorts();
}

bool GuardVEmu() {
    HMODULE modules[2048]{}; DWORD needed = 0;
    if (!EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &needed)) return false;
    for (size_t i = 0; i < std::min<size_t>(needed / sizeof(HMODULE), std::size(modules)); ++i) {
        static wchar_t raw[32768];
        if (!GetModuleFileNameW(modules[i], raw, 32768)) continue;
        std::wstring path(raw);
        for (auto& c : path) c = static_cast<wchar_t>(std::towlower(c));
        const std::wstring tail = L"\\dlls\\main.dll";
        if (path.size() <= tail.size() || path.compare(path.size() - tail.size(), tail.size(), tail) != 0) continue;
        path.resize(path.size() - tail.size());
        if (path.substr(path.find_last_of(L'\\') + 1).find(L"vemu") == std::wstring::npos) continue;
        HMODULE kept{};
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(modules[i]), &kept)) continue;
        bool guarded = false;
        void** lock = ImportSlot(kept, "_Mtx_lock");
        void** unlock = ImportSlot(kept, "_Mtx_unlock");
        static bool told = false;
        if (!lock || !unlock) {
            if (!told) { told = true; Log("VEmu found, but not built as expected; its lock is left as it is"); }
        } else if (*lock == reinterpret_cast<void*>(&Lock) && *unlock == reinterpret_cast<void*>(&Unlock)) {
            guarded = true;
        } else if (InRuntime(*lock) && InRuntime(*unlock)) {
            realLock = reinterpret_cast<MutexCall>(*lock);
            realUnlock = reinterpret_cast<MutexCall>(*unlock);
            guarded = Write(unlock, reinterpret_cast<void*>(&Unlock)) && Write(lock, reinterpret_cast<void*>(&Lock));
            Log(guarded ? "VEmu found: a second take of its own lock by one thread is now let through"
                        : "VEmu found, but its lock could not be guarded");
        }
        if (guarded) FindPorts(kept);
        FreeLibrary(kept);
        if (guarded) return true;
    }
    return false;
}
}
