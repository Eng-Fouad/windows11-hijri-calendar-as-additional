// The DLL loaded into the calendar flyout and the Settings app. It provides
// what the calendar code expects from Windhawk: hooks, symbols and settings.
#include "common.h"

#include "hijri-calendar.wh.cpp"

#include <atomic>
#include <cstdarg>
#include <cstdio>

#include <tlhelp32.h>

// The latest message, which the background program copies into its log. The
// calendar flyout is sandboxed and can't write one itself.
extern "C" __declspec(dllexport) WCHAR HijriStatus[512] = L"";

namespace {

HMODULE g_self;

struct Hook {
    BYTE* target;
    void* replacement;
    void** original;
    BYTE saved[16];
    BYTE patch[16];
    size_t patchSize;
    BYTE* trampoline;
};
std::vector<Hook> g_hooks;
std::mutex g_stateMutex;
bool g_active;
std::atomic<bool> g_stopped;

#if defined(__aarch64__)
#include "hook_arm64.h"
#elif defined(__x86_64__)
#include "hook_x64.h"
#else
#error This processor isn't supported.
#endif

// Refuses functions that something else has already changed.
bool MatchesFileOnDisk(const BYTE* target) {
    HMODULE module;
    WCHAR path[MAX_PATH * 2];
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<PCWSTR>(target), &module) ||
        !GetModuleFileNameW(module, path, ARRAYSIZE(path))) {
        return false;
    }
    HMODULE file =
        LoadLibraryExW(path, nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!file) {
        return false;
    }
    auto base = reinterpret_cast<const BYTE*>(
        reinterpret_cast<ULONG_PTR>(file) & ~static_cast<ULONG_PTR>(3));
    bool same = memcmp(base + (target - reinterpret_cast<BYTE*>(module)),
                       target, 16) == 0;
    FreeLibrary(file);
    return same;
}

// Runs a callback while every other thread is paused outside the given code.
// The callback must not allocate: a paused thread may hold the heap lock.
template <typename F>
bool WithThreadsPaused(const std::vector<Hook>& hooks, F&& callback) {
    std::vector<HANDLE> threads;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return false;
    }
    THREADENTRY32 entry{sizeof(entry)};
    for (BOOL ok = Thread32First(snapshot, &entry); ok;
         ok = Thread32Next(snapshot, &entry)) {
        if (entry.th32OwnerProcessID != GetCurrentProcessId() ||
            entry.th32ThreadID == GetCurrentThreadId()) {
            continue;
        }
        if (HANDLE thread =
                OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE,
                           entry.th32ThreadID)) {
            threads.push_back(thread);
        }
    }
    CloseHandle(snapshot);

    bool done = false;
    for (int attempt = 0; attempt < 100 && !done; attempt++) {
        size_t paused = 0;
        bool clear = true;
        for (; paused < threads.size() && clear; paused++) {
            if (SuspendThread(threads[paused]) == static_cast<DWORD>(-1)) {
                continue;  // The thread has ended.
            }
            CONTEXT context{};
            context.ContextFlags = CONTEXT_CONTROL;
            if (GetThreadContext(threads[paused], &context)) {
                for (const auto& hook : hooks) {
                    auto target = reinterpret_cast<DWORD64>(hook.target);
                    const DWORD64 at = ProgramCounter(context);
                    clear &= at <= target || at >= target + hook.patchSize;
                }
            }
        }
        if (clear) {
            callback();
            done = true;
        }
        for (size_t i = 0; i < paused; i++) {
            ResumeThread(threads[i]);
        }
        if (!done) {
            Sleep(1);
        }
    }
    for (HANDLE thread : threads) {
        CloseHandle(thread);
    }
    return done;
}

bool Patch(std::vector<Hook>& hooks, bool install) {
    std::vector<DWORD> protections(hooks.size());
    bool ok = true;
    for (size_t i = 0; i < hooks.size(); i++) {
        ok &= VirtualProtect(hooks[i].target, 16, PAGE_EXECUTE_READWRITE,
                             &protections[i]) != 0;
    }
    ok = ok && WithThreadsPaused(hooks, [&] {
             for (auto& hook : hooks) {
                 memcpy(hook.target, install ? hook.patch : hook.saved,
                        hook.patchSize);
                 FlushInstructionCache(GetCurrentProcess(), hook.target, 16);
             }
         });
    for (size_t i = 0; i < hooks.size(); i++) {
        if (protections[i]) {
            DWORD ignored;
            VirtualProtect(hooks[i].target, 16, protections[i], &ignored);
        }
    }
    return ok;
}

bool Install(std::vector<Hook> hooks) {
    if (hooks.empty()) {
        return false;
    }
    // Never freed, as a thread may still be running code in there.
    constexpr size_t kSlotSize = 64;
    const size_t size = hooks.size() * kSlotSize;
    BYTE* slots = AllocateSlots(hooks[0].target, size);
    if (!slots) {
        Wh_Log(L"No memory for the hooks");
        return false;
    }
    bool ok = true;
    for (size_t i = 0; i < hooks.size() && ok; i++) {
        memcpy(hooks[i].saved, hooks[i].target, sizeof(hooks[i].saved));
        if (!MatchesFileOnDisk(hooks[i].target)) {
            Wh_Log(L"A function is already modified; is another copy running?");
            ok = false;
        } else if (!PrepareHook(hooks[i], slots + i * kSlotSize)) {
            Wh_Log(L"A function can't be hooked safely");
            ok = false;
        }
    }
    DWORD ignored;
    if (!ok || !VirtualProtect(slots, size, PAGE_EXECUTE_READ, &ignored)) {
        VirtualFree(slots, 0, MEM_RELEASE);
        return false;
    }
    FlushInstructionCache(GetCurrentProcess(), slots, size);
    for (auto& hook : hooks) {
        *hook.original = hook.trampoline;
    }

    if (!Patch(hooks, true)) {
        return false;
    }
    g_hooks.insert(g_hooks.end(), hooks.begin(), hooks.end());
    return true;
}

BYTE* FindFunction(HMODULE module, const std::wstring& name) {
    const std::wstring key =
        kOffsetsKey + PdbId(reinterpret_cast<const BYTE*>(module));
    DWORD offset, size = sizeof(offset);
    return RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name.c_str(),
                        RRF_RT_REG_DWORD, nullptr, &offset, &size)
               ? nullptr
               : reinterpret_cast<BYTE*>(module) + offset;
}

// Makes an open or cached calendar draw its dates again. Windows only does so
// when the language of the Chinese calendar changes, which it may not when
// switching to or from Hijri. So this announces the other language, and then
// the real one.
bool RedrawCalendar() {
    HMODULE module = GetModuleHandleW(L"ClockFlyoutExperience.dll");
    if (!module) {
        return true;  // Nothing has been drawn yet.
    }
    enum : int { kUnknown = 0, kSimplified = 2, kTraditional = 3 };
    auto getManager =
        reinterpret_cast<void* (*)()>(FindFunction(module, TEXT(GET_MANAGER)));
    auto setLanguage = reinterpret_cast<void (*)(void*, int)>(
        FindFunction(module, TEXT(SET_LANGUAGE)));
    auto readLanguage = reinterpret_cast<void* (*)(void*)>(
        FindFunction(module, TEXT(READ_LANGUAGE)));
    auto raiseChanged = reinterpret_cast<void (*)(void*, void*, void*)>(
        FindFunction(module, TEXT(RAISE_CHANGED)));
    BYTE* addListener = FindFunction(module, TEXT(ADD_LISTENER));
    if (!getManager || !setLanguage || !readLanguage || !raiseChanged ||
        !addListener) {
        return false;
    }

    // Where the manager keeps its listeners; checked against Windows' code.
    constexpr size_t kListeners = 0x30, kListenersLock = 0x70;
    bool lock = false, listeners = false;
#if defined(__aarch64__)
    for (int i = 0; i < 12; i++) {
        UINT32 instruction;
        memcpy(&instruction, addListener + i * 4, sizeof(instruction));
        lock |= instruction == (0x91000001 | kListenersLock << 10);
        listeners |= instruction == (0x91000000 | kListeners << 10);
    }
#else
    for (const BYTE* p = addListener; p < addListener + 48;) {
        const int length = ReadInstruction(p).length;
        if (!length) {
            break;
        }
        const BYTE lea[] = {0x48, 0x8D, 0x51, kListenersLock};  // rdx, [rcx+n]
        const BYTE add[] = {0x48, 0x83, 0xC1, kListeners};      // rcx, n
        lock |= memcmp(p, lea, sizeof(lea)) == 0;
        listeners |= memcmp(p, add, sizeof(add)) == 0;
        p += length;
    }
#endif
    if (!lock || !listeners) {
        return false;
    }

    try {
        winrt::Windows::Foundation::IUnknown manager{getManager(),
                                                     winrt::take_ownership_from_abi};
        if (!manager) {
            return false;
        }
        void* raw = winrt::get_abi(manager);
        setLanguage(raw, kUnknown);  // Makes the next line read it afresh.
        winrt::Windows::Foundation::IInspectable operation{
            readLanguage(raw), winrt::take_ownership_from_abi};
        auto info = operation.as<winrt::Windows::Foundation::IAsyncInfo>();
        for (int i = 0; i < 500 && info.Status() == wf::AsyncStatus::Started;
             i++) {
            Sleep(10);
        }
        if (info.Status() != wf::AsyncStatus::Completed) {
            return false;
        }
        // IAsyncOperation<T>::GetResults
        int language = kUnknown;
        void* abi = winrt::get_abi(operation);
        auto getResults = reinterpret_cast<HRESULT (*)(void*, int*)>(
            (*reinterpret_cast<void***>(abi))[8]);
        winrt::check_hresult(getResults(abi, &language));

        if (language == kSimplified || language == kTraditional) {
            auto announce = [&](int value) {
                // The function being called releases the sender.
                auto sender = manager;
                struct {
                    void* sender;
                    int language;
                } args{winrt::detach_abi(sender), value};
                auto base = static_cast<BYTE*>(raw);
                raiseChanged(base + kListeners, base + kListenersLock, &args);
            };
            announce(language == kSimplified ? kTraditional : kSimplified);
            announce(language);
        }
        return true;
    } catch (...) {
        return false;
    }
}

DWORD WINAPI RedrawThread(void*) {
    static std::mutex mutex;
    std::lock_guard lock(mutex);
    if (IsSettingsApp()) {
        return 0;
    }
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Wh_Log(L"Redrawing the calendar: %s", RedrawCalendar() ? L"ok" : L"FAILED");
    if (SUCCEEDED(hr)) {
        CoUninitialize();
    }
    return 0;
}

void Redraw() {
    if (HANDLE thread =
            CreateThread(nullptr, 0, RedrawThread, nullptr, 0, nullptr)) {
        CloseHandle(thread);
    }
}

// Applies changed settings straight away.
DWORD WINAPI WatchSettings(void*) {
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kSettingsKey, 0, KEY_NOTIFY, &key)) {
        return 0;
    }
    while (!RegNotifyChangeKeyValue(key, FALSE, REG_NOTIFY_CHANGE_LAST_SET,
                                    nullptr, FALSE)) {
        if (g_stopped) {
            continue;
        }
        Wh_ModSettingsChanged();
        Sleep(300);  // Settings saves the choice in two steps.
        RedrawThread(nullptr);
    }
    RegCloseKey(key);
    return 0;
}

}  // namespace

void Wh_Log(PCWSTR format, ...) {
    WCHAR text[1024];
    va_list args;
    va_start(args, format);
    _vsnwprintf_s(text, ARRAYSIZE(text), _TRUNCATE, format, args);
    va_end(args);
    wcsncpy_s(HijriStatus, text, _TRUNCATE);
    OutputDebugStringW((L"[HijriCalendar] " + std::wstring(text)).c_str());
}

int Wh_GetIntValue(PCWSTR name, int defaultValue) {
    DWORD value, size = sizeof(value);
    return RegGetValueW(HKEY_CURRENT_USER, kSettingsKey, name, RRF_RT_REG_DWORD,
                        nullptr, &value, &size) == ERROR_SUCCESS
               ? static_cast<int>(value)
               : defaultValue;
}

BOOL Wh_SetIntValue(PCWSTR name, int value) {
    return RegSetKeyValueW(HKEY_CURRENT_USER, kSettingsKey, name, REG_DWORD,
                           &value, sizeof(value)) == ERROR_SUCCESS;
}

int Wh_GetIntSetting(PCWSTR name) {
    return Wh_GetIntValue(name, wcscmp(name, L"highlightOccasions") == 0);
}

PCWSTR Wh_GetStringSetting(PCWSTR name) {
    WCHAR value[86] = L"";
    DWORD size = sizeof(value);
    RegGetValueW(HKEY_CURRENT_USER, kSettingsKey, name, RRF_RT_REG_SZ, nullptr,
                 value, &size);
    return _wcsdup(value);
}

void Wh_FreeStringSetting(PCWSTR value) {
    free(const_cast<PWSTR>(value));
}

bool WindhawkUtils::HookSymbols(HMODULE module, const SYMBOL_HOOK* hooks,
                                size_t count) {
    std::vector<Hook> install;
    for (size_t i = 0; i < count; i++) {
        const std::wstring name(hooks[i].symbols[0]);
        BYTE* address = FindFunction(module, name);  // From the program.
        if (!address) {
            Wh_Log(L"Missing symbol: %s", name.c_str());
            return false;
        }
        if (hooks[i].hook) {
            install.push_back({address, hooks[i].hook, hooks[i].original});
        } else {
            *hooks[i].original = address;
        }
    }
    return Install(std::move(install));
}

bool WindhawkUtils::SetFunctionHookRaw(void* target, void* hook,
                                       void** original) {
    return target &&
           Install({{static_cast<BYTE*>(target), hook, original}});
}

// Turns Hijri dates on; also called again if the program is restarted.
// Requests can pile up while Windows has the process suspended, and then run
// in any order. Each carries the time it was made, and only the latest counts.
static bool IsLatestRequest(void* time) {
    static ULONG_PTR latest;
    const auto t = reinterpret_cast<ULONG_PTR>(time);
    if (t && t < latest) {
        return false;
    }
    latest = t > latest ? t : latest;
    return true;
}

static DWORD StartLocked() {
    if (g_active || g_stopped) {
        return TRUE;
    }
    g_active = Wh_ModInit();
    if (g_active) {
        Wh_ModAfterInit();
        static HANDLE watcher =
            CreateThread(nullptr, 0, WatchSettings, nullptr, 0, nullptr);
        (void)watcher;
        Redraw();
    }
    return g_active;
}

static DWORD Start() {
    std::lock_guard lock(g_stateMutex);
    return StartLocked();
}

extern "C" __declspec(dllexport) DWORD WINAPI HijriStart(void* time) {
    std::lock_guard lock(g_stateMutex);
    if (!IsLatestRequest(time)) {
        return g_active;
    }
    g_stopped = false;
    return StartLocked();
}

// Restores Windows' own code. The DLL stays loaded but does nothing.
extern "C" __declspec(dllexport) DWORD WINAPI HijriStop(void* time) {
    std::lock_guard lock(g_stateMutex);
    if (!IsLatestRequest(time)) {
        return !g_active;
    }
    g_stopped = true;
    if (g_active && Patch(g_hooks, false)) {
        g_hooks.clear();
        g_active = false;
        Redraw();
    }
    return !g_active;
}

// Keeps trying for a minute, in case another copy is still being removed.
DWORD WINAPI StartWithRetries(void*) {
    for (int i = 0; i < 60 && !Start(); i++) {
        Sleep(1000);
    }
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, void*) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = instance;
        DisableThreadLibraryCalls(instance);
        // Not from here: Windows is still loading the DLL at this point.
        if (HANDLE thread =
                CreateThread(nullptr, 0, StartWithRetries, nullptr, 0,
                             nullptr)) {
            CloseHandle(thread);
        }
    }
    return TRUE;
}
