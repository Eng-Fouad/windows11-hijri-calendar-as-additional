// Stands in for the Windhawk API, so the same calendar code can be built both
// as a Windhawk mod and as part of the standalone program.
#pragma once
#include <windows.h>
#include <string_view>
#include <vector>

void Wh_Log(PCWSTR format, ...);
int Wh_GetIntValue(PCWSTR name, int defaultValue);
BOOL Wh_SetIntValue(PCWSTR name, int value);
int Wh_GetIntSetting(PCWSTR name);
PCWSTR Wh_GetStringSetting(PCWSTR name);
void Wh_FreeStringSetting(PCWSTR value);
inline BOOL Wh_ApplyHookOperations() { return TRUE; }  // Applied immediately.

namespace WindhawkUtils {

struct SYMBOL_HOOK {
    std::vector<std::wstring_view> symbols;
    void** original;
    void* hook;

    template <typename T>
    SYMBOL_HOOK(std::vector<std::wstring_view> names, T* original,
                std::type_identity_t<T> hook = nullptr)
        : symbols(std::move(names)),
          original(reinterpret_cast<void**>(original)),
          hook(reinterpret_cast<void*>(hook)) {}
};

bool HookSymbols(HMODULE module, const SYMBOL_HOOK* hooks, size_t count);
bool SetFunctionHookRaw(void* target, void* hook, void** original);

template <typename T>
bool SetFunctionHook(T target, std::type_identity_t<T> hook, T* original) {
    return SetFunctionHookRaw(reinterpret_cast<void*>(target),
                              reinterpret_cast<void*>(hook),
                              reinterpret_cast<void**>(original));
}

}  // namespace WindhawkUtils
