// Shared by the background program and the DLL it loads into Windows.
#pragma once
#include <windows.h>
#include <string>

constexpr PCWSTR kSettingsKey = L"Software\\HijriCalendar";
// One subkey per library build, with a function's offset under its name.
constexpr PCWSTR kOffsetsKey = L"Software\\HijriCalendar\\Functions\\";
// Raised whenever the list of functions changes, so it's prepared again.
constexpr DWORD kOffsetsVersion = 2;

// Functions used to redraw the calendar. Optional: without them, the calendar
// still works but may show old dates until it's restarted. A name ending in
// "*" matches any function that starts with it.
#define LUNAR_MANAGER "ClockFlyout::Models::LunarSettingsManager"
#define LUNAR_TYPE "enum ClockFlyout::Models::LunarLanguageType"
#define LUNAR_PUBLIC \
    "ClockFlyout::Models::__ILunarSettingsManagerPublicNonVirtuals"
#define GET_MANAGER                                                    \
    "public: static class " LUNAR_MANAGER " ^ __cdecl " LUNAR_MANAGER \
    "::Instance::get(void)"
#define SET_LANGUAGE                                                 \
    "public: virtual void __cdecl " LUNAR_MANAGER                    \
    "::CurrentLunarLanguageType::[" LUNAR_PUBLIC                     \
    "::CurrentLunarLanguageType]::set(" LUNAR_TYPE ")"
#define READ_LANGUAGE                                                   \
    "public: virtual struct Windows::Foundation::IAsyncOperation<"      \
    LUNAR_TYPE "> ^ __cdecl " LUNAR_MANAGER "::[" LUNAR_PUBLIC          \
    "]::GetLunarLanguageTypeAsync(void)"
#define ADD_LISTENER                                                       \
    "public: virtual class Windows::Foundation::EventRegistrationToken "   \
    "__cdecl " LUNAR_MANAGER "::LunarLanguageTypeChanged::[" LUNAR_PUBLIC  \
    "::LunarLanguageTypeChanged]::add(class Windows::Foundation::"         \
    "EventHandler<" LUNAR_TYPE "> ^)"
#define RAISE_CHANGED                                             \
    "private: void __cdecl Platform::EventSource::DoInvokeVoid<"  \
    "class Windows::Foundation::EventHandler<" LUNAR_TYPE ">,*"

constexpr PCWSTR kPayloadName = L"HijriCalendar." APP_VERSION L".dll";

// Identifies the exact build of a mapped Windows library, in the form used by
// Microsoft's symbol server.
inline std::wstring PdbId(const BYTE* base, std::string* pdbName = nullptr) {
    auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    const auto& dir =
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
    auto entry =
        reinterpret_cast<const IMAGE_DEBUG_DIRECTORY*>(base + dir.VirtualAddress);
    for (DWORD i = 0; i < dir.Size / sizeof(*entry); i++) {
        if (entry[i].Type != IMAGE_DEBUG_TYPE_CODEVIEW) {
            continue;
        }
        const BYTE* cv = base + entry[i].AddressOfRawData;
        if (memcmp(cv, "RSDS", 4) != 0) {
            continue;
        }
        GUID g;
        DWORD age;
        memcpy(&g, cv + 4, sizeof(g));
        memcpy(&age, cv + 20, sizeof(age));
        if (pdbName) {
            *pdbName = reinterpret_cast<const char*>(cv + 24);
        }
        WCHAR id[48];
        wsprintfW(id, L"%08X%04X%04X%02X%02X%02X%02X%02X%02X%02X%02X%X",
                  g.Data1, g.Data2, g.Data3, g.Data4[0], g.Data4[1], g.Data4[2],
                  g.Data4[3], g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7],
                  age);
        return id;
    }
    return {};
}

inline std::wstring DirectoryOf(HMODULE module) {
    WCHAR path[MAX_PATH * 2];
    DWORD length = GetModuleFileNameW(module, path, ARRAYSIZE(path));
    std::wstring result(path, length);
    return result.substr(0, result.find_last_of(L'\\'));
}
