// The background program: finds the functions to hook in this version of
// Windows, and loads the DLL into the calendar flyout and the Settings app.
#include "common.h"

#include <map>
#include <set>
#include <string>
#include <vector>

#include <aclapi.h>
#include <dbghelp.h>
#include <sddl.h>
#include <tlhelp32.h>
#include <urlmon.h>

constexpr PCWSTR kMutexName = L"Local\\HijriCalendar.Running";
constexpr PCWSTR kStopEventName = L"Local\\HijriCalendar.Stop";

#if defined(__aarch64__)
constexpr USHORT kThisMachine = IMAGE_FILE_MACHINE_ARM64;
#else
constexpr USHORT kThisMachine = IMAGE_FILE_MACHINE_AMD64;
#endif

struct Library {
    PCWSTR path;
    std::vector<std::string> symbols;
    std::vector<std::string> optional;
};

// The same names as in hijri-calendar.wh.cpp.
#define MODEL_SETTER(name, type)                                               \
    "[thunk]:public: virtual long __cdecl ClockFlyout::Models::LunarDataModel" \
    "::[ClockFlyout::Models::ILunarDataModel]::__abi_ClockFlyout_Models_"      \
    "ILunarDataModel____abi_set_" name "`adjustor{8}' (" type ")"
#define LUNAR_SETTING(name, type)                                              \
    "protected: virtual long __cdecl SystemSettings::DataModel::"              \
    "CLunarCalendarLanguageSetting::" name "(" type ")"

const Library kFlyoutLibrary = {
    L"\\SystemApps\\ShellExperienceHost_cw5n1h2txyewy\\ClockFlyoutExperience.dll",
    {"public: virtual struct ClockFlyout::Models::ILunarDataModel ^ __cdecl "
     "ClockFlyout::Models::ChineseLunarDataProvider::[ClockFlyout::Models::"
     "ILunarDataProvider]::GetLunarDataForGregorianDate(class Windows::"
     "Globalization::Calendar ^)",
     "class Platform::String ^ __cdecl ClockFlyout::Utilities::LunarHelper::"
     "GetDetailedTitle(struct ClockFlyout::Models::ILunarDataModel ^)",
     MODEL_SETTER("MonthName", "class Platform::String ^"),
     MODEL_SETTER("DayName", "class Platform::String ^"),
     MODEL_SETTER("LunarHoliday", "class Platform::String ^"),
     MODEL_SETTER("GregorianHoliday", "class Platform::String ^"),
     MODEL_SETTER("SolarTerm", "class Platform::String ^"),
     MODEL_SETTER("IsFirstDayInLunarMonth", "bool")},
    {GET_MANAGER, SET_LANGUAGE, READ_LANGUAGE, ADD_LISTENER, RAISE_CHANGED}};

const Library kSettingsLibrary = {
    L"\\System32\\SettingsHandlers_nt.dll",
    {LUNAR_SETTING("GetPossibleValues", "struct IInspectable * *"),
     LUNAR_SETTING("GetValue", "struct IInspectable * *"),
     LUNAR_SETTING("SetValue", "struct HSTRING__ *")},
    {}};

struct Target {
    PCWSTR process;
    PCWSTR path;
    const Library* library;
};

const Target kTargets[] = {
    {L"ShellExperienceHost.exe",
     L"\\SystemApps\\ShellExperienceHost_cw5n1h2txyewy\\ShellExperienceHost.exe",
     &kFlyoutLibrary},
    {L"SystemSettings.exe", L"\\ImmersiveControlPanel\\SystemSettings.exe",
     &kSettingsLibrary},
};

std::wstring g_folder;
std::wstring g_dataFolder;  // For the log and temporary files.
std::wstring g_windows;

void Log(const std::wstring& message) {
    std::wstring path = g_dataFolder + L"\\HijriCalendar.log";
    HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ,
                              nullptr, OPEN_ALWAYS, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    LARGE_INTEGER size;
    if (GetFileSizeEx(file, &size) && size.QuadPart > 256 * 1024) {
        CloseHandle(file);
        file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                           nullptr, CREATE_ALWAYS, 0, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            return;
        }
    }
    SYSTEMTIME t;
    GetLocalTime(&t);
    WCHAR stamp[32];
    wsprintfW(stamp, L"%04d-%02d-%02d %02d:%02d:%02d  ", t.wYear, t.wMonth,
              t.wDay, t.wHour, t.wMinute, t.wSecond);
    std::wstring line = stamp + message + L"\r\n";
    char utf8[2048];
    int length = WideCharToMultiByte(CP_UTF8, 0, line.data(),
                                     static_cast<int>(line.size()), utf8,
                                     sizeof(utf8), nullptr, nullptr);
    DWORD written;
    WriteFile(file, utf8, length, &written, nullptr);
    CloseHandle(file);
}

// The calendar flyout runs in a sandbox and can only read files that are
// explicitly shared with sandboxed apps.
void ShareFolderWithSandboxedApps() {
    PACL oldAcl = nullptr, newAcl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    PSID sid = nullptr;
    if (GetNamedSecurityInfoW(g_folder.c_str(), SE_FILE_OBJECT,
                              DACL_SECURITY_INFORMATION, nullptr, nullptr,
                              &oldAcl, nullptr, &descriptor) == ERROR_SUCCESS &&
        ConvertStringSidToSidW(L"S-1-15-2-1", &sid)) {
        EXPLICIT_ACCESSW access{};
        access.grfAccessPermissions = FILE_GENERIC_READ | FILE_GENERIC_EXECUTE;
        access.grfAccessMode = GRANT_ACCESS;
        access.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
        access.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        access.Trustee.ptstrName = static_cast<PWSTR>(sid);
        DWORD error = SetEntriesInAclW(1, &access, oldAcl, &newAcl);
        if (!error) {
            error = SetNamedSecurityInfoW(
                g_folder.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                nullptr, nullptr, newAcl, nullptr);
        }
        // Program Files is already shared, and can't be changed without admin.
        if (error && error != ERROR_ACCESS_DENIED) {
            Log(L"Sharing the folder failed: " + std::to_wstring(error));
        }
    }
    LocalFree(newAcl);
    LocalFree(sid);
    LocalFree(descriptor);
}

// The same for the registry key with the settings and function offsets.
void ShareKeyWithSandboxedApps(HKEY key) {
    PACL oldAcl = nullptr, newAcl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    PSID sid = nullptr;
    DWORD error = GetSecurityInfo(key, SE_REGISTRY_KEY,
                                  DACL_SECURITY_INFORMATION, nullptr, nullptr,
                                  &oldAcl, nullptr, &descriptor);
    if (!error && ConvertStringSidToSidW(L"S-1-15-2-1", &sid)) {
        EXPLICIT_ACCESSW access{};
        access.grfAccessPermissions = KEY_READ;
        access.grfAccessMode = GRANT_ACCESS;
        access.grfInheritance = SUB_CONTAINERS_ONLY_INHERIT;
        access.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        access.Trustee.ptstrName = static_cast<PWSTR>(sid);
        error = SetEntriesInAclW(1, &access, oldAcl, &newAcl);
        if (!error) {
            error = SetSecurityInfo(key, SE_REGISTRY_KEY,
                                    DACL_SECURITY_INFORMATION, nullptr, nullptr,
                                    newAcl, nullptr);
        }
    }
    if (error) {
        Log(L"Sharing the settings failed: " + std::to_wstring(error));
    }
    LocalFree(newAcl);
    LocalFree(sid);
    LocalFree(descriptor);
}

bool ReadSymbols(const std::wstring& pdb, const std::wstring& id,
                 const Library& library,
                 std::map<std::string, DWORD64>* offsets) {
    HANDLE session = &offsets;  // Any unique value.
    SymSetOptions(SYMOPT_PUBLICS_ONLY);
    if (!SymInitializeW(session, nullptr, FALSE)) {
        return false;
    }
    constexpr DWORD64 kBase = 0x10000000;
    auto& found = *offsets;
    if (SymLoadModuleExW(session, nullptr, pdb.c_str(), nullptr, kBase,
                         0x4000000, nullptr, 0)) {
        IMAGEHLP_MODULEW64 info{sizeof(info)};
        WCHAR actual[48] = L"";
        if (SymGetModuleInfoW64(session, kBase, &info)) {
            const GUID& g = info.PdbSig70;
            wsprintfW(actual, L"%08X%04X%04X%02X%02X%02X%02X%02X%02X%02X%02X",
                      g.Data1, g.Data2, g.Data3, g.Data4[0], g.Data4[1],
                      g.Data4[2], g.Data4[3], g.Data4[4], g.Data4[5],
                      g.Data4[6], g.Data4[7]);
        }
        if (id.compare(0, 32, actual) == 0) {
            struct Context {
                std::set<std::string> wanted;
                std::map<std::string, DWORD64>* found;
            } context{{library.symbols.begin(), library.symbols.end()}, &found};
            context.wanted.insert(library.optional.begin(),
                                  library.optional.end());
            SymEnumSymbols(
                session, kBase, "*",
                [](PSYMBOL_INFO symbol, ULONG, PVOID parameter) -> BOOL {
                    auto& c = *static_cast<Context*>(parameter);
                    // "$$h" marks x64-compatible copies of ARM64 functions.
                    if (symbol->Name[0] != '?' || strstr(symbol->Name, "$$h") ||
                        !strstr(symbol->Name, "Lunar")) {
                        return TRUE;
                    }
                    char text[2048];
                    if (!UnDecorateSymbolName(symbol->Name, text, sizeof(text),
                                              UNDNAME_COMPLETE)) {
                        return TRUE;
                    }
                    std::string name = text;
                    for (size_t i; (i = name.find(" __ptr64")) != name.npos;) {
                        name.erase(i, 8);
                    }
                    for (const auto& wanted : c.wanted) {
                        if (wanted == name ||
                            (wanted.back() == '*' &&
                             name.compare(0, wanted.size() - 1, wanted, 0,
                                          wanted.size() - 1) == 0)) {
                            (*c.found)[wanted] = symbol->Address - kBase;
                        }
                    }
                    return TRUE;
                },
                &context);
        }
    }
    SymCleanup(session);

    for (const auto& name : library.optional) {
        if (!found.count(name)) {
            Log(L"The calendar can't be redrawn; not found: " +
                std::wstring(name.begin(), name.end()));
        }
    }
    for (const auto& name : library.symbols) {
        if (!found.count(name)) {
            Log(L"Not found in this version of Windows: " +
                std::wstring(name.begin(), name.end()));
            return false;
        }
    }
    return true;
}

// Makes sure the offsets for the installed version of a library are known.
bool PrepareOffsets(const Library& library) {
    static std::map<std::wstring, ULONGLONG> retryAt;

    std::wstring path = g_windows + library.path;
    HMODULE file =
        LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!file) {
        return false;
    }
    std::string pdbName;
    std::wstring id = PdbId(reinterpret_cast<const BYTE*>(
                                reinterpret_cast<ULONG_PTR>(file) & ~3ULL),
                            &pdbName);
    FreeLibrary(file);

    const std::wstring key = kOffsetsKey + id;
    DWORD ready, size = sizeof(ready);
    if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), L"", RRF_RT_REG_DWORD,
                     nullptr, &ready, &size) == ERROR_SUCCESS &&
        ready == kOffsetsVersion) {
        return true;
    }
    if (id.empty() || retryAt[id] > GetTickCount64()) {
        return false;
    }
    retryAt[id] = GetTickCount64() + 15 * 60 * 1000;

    std::wstring name(pdbName.begin(), pdbName.end());
    std::wstring pdb = g_dataFolder + L"\\" + id + L".pdb";
    std::wstring url = L"https://msdl.microsoft.com/download/symbols/" + name +
                       L"/" + id + L"/" + name;
    Log(L"Downloading symbols: " + url);
    HRESULT hr = URLDownloadToFileW(nullptr, url.c_str(), pdb.c_str(), 0, nullptr);
    std::map<std::string, DWORD64> offsets;
    bool ok =
        SUCCEEDED(hr) && ReadSymbols(pdb, id, library, &offsets);
    DeleteFileW(pdb.c_str());
    if (!ok) {
        WCHAR code[16];
        wsprintfW(code, L"%08X", hr);
        Log(L"Preparing " + name + L" failed (" + code + L")");
        return false;
    }

    auto save = [&](const std::wstring& valueName, DWORD value) {
        return RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(),
                               valueName.c_str(), REG_DWORD, &value,
                               sizeof(value)) == ERROR_SUCCESS;
    };
    for (const auto& [symbol, offset] : offsets) {
        ok = ok && save(std::wstring(symbol.begin(), symbol.end()),
                        static_cast<DWORD>(offset));
    }
    ok = ok && save(L"", kOffsetsVersion);  // Written last: marks the set as complete.
    Log((ok ? L"Prepared " : L"Couldn't save offsets for ") + name);
    return ok;
}

BYTE* FindPayload(DWORD pid) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return nullptr;
    }
    BYTE* base = nullptr;
    MODULEENTRY32W entry{sizeof(entry)};
    for (BOOL ok = Module32FirstW(snapshot, &entry); ok && !base;
         ok = Module32NextW(snapshot, &entry)) {
        if (_wcsicmp(entry.szModule, kPayloadName) == 0) {
            base = entry.modBaseAddr;
        }
    }
    CloseHandle(snapshot);
    return base;
}

bool RunRemote(HANDLE process, void* function, void* argument) {
    HANDLE thread = CreateRemoteThread(
        process, nullptr, 0, reinterpret_cast<LPTHREAD_START_ROUTINE>(function),
        argument, 0, nullptr);
    if (!thread) {
        return false;
    }
    // Windows may have the process suspended; the thread then runs later.
    WaitForSingleObject(thread, 500);
    CloseHandle(thread);
    return true;
}

// Where one of the DLL's exports is in another process.
BYTE* RemoteExport(BYTE* base, const char* name) {
    static HMODULE local =
        LoadLibraryExW((g_folder + L"\\" + kPayloadName).c_str(), nullptr,
                       DONT_RESOLVE_DLL_REFERENCES);
    FARPROC address = local ? GetProcAddress(local, name) : nullptr;
    return address ? base + (reinterpret_cast<BYTE*>(address) -
                             reinterpret_cast<BYTE*>(local))
                   : nullptr;
}

bool CallPayload(HANDLE process, BYTE* base, const char* function) {
    BYTE* address = RemoteExport(base, function);
    return address && RunRemote(process, address,
                                reinterpret_cast<void*>(GetTickCount64()));
}

bool Inject(HANDLE process, DWORD pid) {
    if (BYTE* base = FindPayload(pid)) {
        return CallPayload(process, base, "HijriStart");
    }
    std::wstring path = g_folder + L"\\" + kPayloadName;
    SIZE_T size = (path.size() + 1) * sizeof(WCHAR);
    void* remote = VirtualAllocEx(process, nullptr, size,
                                  MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    // The few bytes stay allocated, as a suspended process reads them later.
    return remote &&
           WriteProcessMemory(process, remote, path.c_str(), size, nullptr) &&
           RunRemote(process,
                     reinterpret_cast<void*>(GetProcAddress(
                         GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW")),
                     remote);
}

struct Running {
    HANDLE process;
    PCWSTR name;
    BYTE* status;  // The DLL's latest message, in that process.
    std::wstring lastStatus;
};

void LogStatus(DWORD pid, Running& target) {
    if (!target.status) {
        BYTE* base = FindPayload(pid);
        target.status = base ? RemoteExport(base, "HijriStatus") : nullptr;
    }
    WCHAR text[512];
    if (!target.status || !ReadProcessMemory(target.process, target.status,
                                             text, sizeof(text), nullptr)) {
        return;
    }
    text[ARRAYSIZE(text) - 1] = 0;
    if (target.lastStatus != text) {
        target.lastStatus = text;
        Log(std::wstring(target.name) + L": " + text);
    }
}

HANDLE OpenTarget(DWORD pid, const Target& target) {
    HANDLE process = OpenProcess(
        PROCESS_CREATE_THREAD | PROCESS_VM_OPERATION | PROCESS_VM_WRITE |
            PROCESS_VM_READ | PROCESS_QUERY_INFORMATION | SYNCHRONIZE,
        FALSE, pid);
    if (!process) {
        return nullptr;
    }
    WCHAR path[MAX_PATH * 2];
    DWORD size = ARRAYSIZE(path);
    if (QueryFullProcessImageNameW(process, 0, path, &size) &&
        _wcsicmp(path, (g_windows + target.path).c_str()) == 0) {
        return process;
    }
    CloseHandle(process);
    return nullptr;
}

// Keeps the choice when moving from the Windhawk version, and creates the key
// that the DLL watches.
void PrepareSettings() {
    HKEY key;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kSettingsKey, 0, nullptr, 0,
                        KEY_READ | KEY_WRITE | WRITE_DAC, nullptr, &key, nullptr)) {
        return;
    }
    ShareKeyWithSandboxedApps(key);
    RegDeleteTreeW(key, L"Offsets");  // Used by version 0.5.0.
    constexpr PCWSTR kSelected = L"hijriSelected";
    DWORD value, size = sizeof(value);
    if (RegQueryValueExW(key, kSelected, nullptr, nullptr, nullptr, nullptr) ==
            ERROR_FILE_NOT_FOUND &&
        RegGetValueW(HKEY_LOCAL_MACHINE,
                     L"SOFTWARE\\Windhawk\\Engine\\ModsWritable\\"
                     L"local@hijri-calendar\\LocalStorage",
                     kSelected, RRF_RT_REG_DWORD, nullptr, &value,
                     &size) == ERROR_SUCCESS) {
        RegSetValueExW(key, kSelected, 0, REG_DWORD,
                       reinterpret_cast<BYTE*>(&value), sizeof(value));
    }
    RegCloseKey(key);
}

bool g_windowOpened;

void CALLBACK OnForegroundChange(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD,
                                 DWORD) {
    g_windowOpened = true;
}

enum class Wake { Stop, Scan };

// Sleeps until there may be something to do: a window came to the front, one
// of the processes ended, or some time has passed.
Wake WaitForWork(HANDLE stop, const std::map<DWORD, Running>& running,
                 int& quickScans) {
    HANDLE handles[MAXIMUM_WAIT_OBJECTS - 1] = {stop};
    DWORD count = 1;
    for (const auto& [pid, target] : running) {
        if (count < ARRAYSIZE(handles)) {
            handles[count++] = target.process;
        }
    }
    const ULONGLONG end = GetTickCount64() + (quickScans > 0 ? 1000 : 10000);
    for (;;) {
        const ULONGLONG now = GetTickCount64();
        DWORD result = MsgWaitForMultipleObjects(
            count, handles, FALSE,
            now < end ? static_cast<DWORD>(end - now) : 0, QS_ALLINPUT);
        if (result == WAIT_OBJECT_0) {
            return Wake::Stop;
        }
        if (result == WAIT_OBJECT_0 + count) {
            // Handling messages is what makes Windows call OnForegroundChange.
            MSG message;
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                DispatchMessageW(&message);
            }
            if (!g_windowOpened) {
                continue;
            }
            g_windowOpened = false;
            quickScans = 1;
        } else if (result == WAIT_TIMEOUT) {
            quickScans = quickScans > 0 ? quickScans - 1 : 0;
        } else if (result == WAIT_FAILED) {
            Sleep(1000);
        } else {
            quickScans = 3;  // A process ended, and may start again.
        }
        return Wake::Scan;
    }
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR commandLine, int) {
    g_folder = DirectoryOf(nullptr);
    WCHAR windows[MAX_PATH];
    GetWindowsDirectoryW(windows, ARRAYSIZE(windows));
    g_windows = windows;
    WCHAR appData[MAX_PATH];
    if (!GetEnvironmentVariableW(L"LOCALAPPDATA", appData, ARRAYSIZE(appData))) {
        return 1;
    }
    g_dataFolder = std::wstring(appData) + L"\\HijriCalendar";
    CreateDirectoryW(g_dataFolder.c_str(), nullptr);

    if (wcscmp(commandLine, L"--stop") == 0) {
        HANDLE stop = OpenEventW(EVENT_MODIFY_STATE, FALSE, kStopEventName);
        HANDLE running = OpenMutexW(SYNCHRONIZE, FALSE, kMutexName);
        if (stop && running) {
            SetEvent(stop);
            WaitForSingleObject(running, 10000);
        }
        return 0;
    }
    if (wcscmp(commandLine, L"--prepare") == 0) {
        bool flyout = PrepareOffsets(kFlyoutLibrary);
        return PrepareOffsets(kSettingsLibrary) && flyout ? 0 : 1;
    }

    // The DLL only works in processes made for the same processor.
    USHORT process, native;
    if (!IsWow64Process2(GetCurrentProcess(), &process, &native) ||
        native != kThisMachine) {
        Log(L"This version is for PCs with a different processor");
        return 1;
    }

    HANDLE mutex = CreateMutexW(nullptr, FALSE, kMutexName);
    if (!mutex || WaitForSingleObject(mutex, 0) == WAIT_TIMEOUT) {
        return 0;  // Already running.
    }
    HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, kStopEventName);
    ResetEvent(stop);
    Log(L"Started version " APP_VERSION);
    ShareFolderWithSandboxedApps();
    PrepareSettings();
    for (const auto& target : kTargets) {
        PrepareOffsets(*target.library);
    }

    std::map<DWORD, Running> running;
    std::vector<ULONGLONG> crashes;
    bool disabled = false;
    HWINEVENTHOOK windowHook = SetWinEventHook(
        EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
        OnForegroundChange, 0, 0, WINEVENT_OUTOFCONTEXT);
    if (!windowHook) {
        Log(L"Window events aren't available; reacting will be slower");
    }
    int quickScans = 3;
    for (bool first = true;
         first || WaitForWork(stop, running, quickScans) != Wake::Stop;
         first = false) {
        for (auto it = running.begin(); it != running.end();) {
            if (WaitForSingleObject(it->second.process, 0) != WAIT_OBJECT_0) {
                LogStatus(it->first, it->second);
                ++it;
                continue;
            }
            DWORD code = 0;
            GetExitCodeProcess(it->second.process, &code);
            CloseHandle(it->second.process);
            if (code >= 0xC0000000) {
                WCHAR hex[16];
                wsprintfW(hex, L"%08X", code);
                Log(std::wstring(it->second.name) + L" crashed: " + hex);
                ULONGLONG now = GetTickCount64();
                crashes.push_back(now);
                std::erase_if(crashes, [&](ULONGLONG t) {
                    return now - t > 10 * 60 * 1000;
                });
                if (crashes.size() >= 3 && !disabled) {
                    disabled = true;
                    Log(L"Turned off until the next start: too many crashes");
                }
            }
            it = running.erase(it);
        }
        if (disabled) {
            continue;
        }

        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapshot == INVALID_HANDLE_VALUE) {
            continue;
        }
        PROCESSENTRY32W entry{sizeof(entry)};
        for (BOOL ok = Process32FirstW(snapshot, &entry); ok;
             ok = Process32NextW(snapshot, &entry)) {
            for (const auto& target : kTargets) {
                if (_wcsicmp(entry.szExeFile, target.process) != 0 ||
                    running.count(entry.th32ProcessID) ||
                    !PrepareOffsets(*target.library)) {
                    continue;
                }
                HANDLE process = OpenTarget(entry.th32ProcessID, target);
                if (!process) {
                    continue;
                }
                bool loaded = Inject(process, entry.th32ProcessID);
                Log(std::wstring(target.process) + L" " +
                    std::to_wstring(entry.th32ProcessID) +
                    (loaded ? L": loaded"
                            : L": failed, error " +
                                  std::to_wstring(GetLastError())));
                running[entry.th32ProcessID] = {process, target.process, nullptr, {}};
                quickScans = 3;  // To log how it went.
            }
        }
        CloseHandle(snapshot);
    }

    for (const auto& [pid, target] : running) {
        if (BYTE* base = FindPayload(pid)) {
            CallPayload(target.process, base, "HijriStop");
        }
    }
    UnhookWinEvent(windowHook);
    Log(L"Stopped");
    ReleaseMutex(mutex);
    return 0;
}
