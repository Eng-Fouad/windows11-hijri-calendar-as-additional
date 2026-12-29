// ==WindhawkMod==
// @id              hijri-calendar
// @name            Hijri Calendar in Taskbar Flyout
// @description     Adds Hijri (Umm al-Qura) to the additional calendars in the Windows 11 calendar flyout
// @version         1.0.0
// @author          Local
// @include         ShellExperienceHost.exe
// @include         SystemSettings.exe
// @architecture    x86-64
// @architecture    arm64
// @compilerOptions -lole32 -loleaut32 -lruntimeobject
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# Hijri Calendar in Taskbar Flyout

Adds a Hijri option, based on Windows' own Umm al-Qura calendar, next to the
Chinese ones in Settings > Time & language > Date & time > Show additional
calendars in the taskbar.

Windows can only store its own options, so while Hijri is selected it has one
of the Chinese calendars saved, and the mod remembers that Hijri was chosen.
If the mod is turned off, that Chinese calendar appears instead.

Dates based on local moon sighting may differ by a day or two; use the day
adjustment setting to match.
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- language: auto
  $name: Language
  $description: Occasion names are only available in English and Arabic
  $options:
  - auto: Same as Windows
  - en: English
  - ar: Arabic
- dayAdjustment: 0
  $name: Day adjustment
  $description: Days to add to the Umm al-Qura date (-2 to 2)
- highlightOccasions: true
  $name: Highlight occasions
  $description: Mark Eid al-Fitr, Eid al-Adha, Arafah, Ashura and the Islamic new year
*/
// ==/WindhawkModSettings==

#include <windhawk_utils.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

#include <winstring.h>

#undef GetCurrentTime
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Globalization.h>

struct HijriDate {
    int year;
    int month;
    int day;
};

std::atomic<int> g_dayAdjustment;
std::atomic<bool> g_highlight;
std::atomic<bool> g_hooked;

// Set by the Settings app and read by the shell; Windhawk's storage is shared
// between all processes the mod runs in.
constexpr PCWSTR kSelectedValue = L"hijriSelected";

bool IsHijriSelected() {
    return Wh_GetIntValue(kSelectedValue, 0) != 0;
}

// The date behind each data model, so the long title can include the year.
// Every model is created through our hook, so a reused address is overwritten.
std::mutex g_datesMutex;
std::unordered_map<void*, HijriDate> g_dates;

constexpr UINT kCalUmAlQura = 23;

// English and Arabic use the names below. Every other language uses the ones
// from ICU, which is part of Windows.
constexpr PCWSTR kMonths[2][12] = {
    {L"Muharram", L"Safar", L"Rabi\u02BB I", L"Rabi\u02BB II", L"Jumada I",
     L"Jumada II", L"Rajab", L"Sha\u02BBban", L"Ramadan", L"Shawwal",
     L"Dhu al-Qi\u02BBdah", L"Dhu al-Hijjah"},
    {L"محرم", L"صفر", L"ربيع\u00A0الأول", L"ربيع\u00A0الثاني",
     L"جمادى\u00A0الأولى", L"جمادى\u00A0الآخرة", L"رجب", L"شعبان", L"رمضان",
     L"شوال", L"ذو\u00A0القعدة", L"ذو\u00A0الحجة"},
};

// Day cells are narrow, so long month names are shortened there.
constexpr PCWSTR kShortMonths[2][12] = {
    {L"Muharr.", L"Safar", L"Rabi I", L"Rabi II", L"Jum. I", L"Jum. II",
     L"Rajab", L"Sha\u02BBban", L"Ramad.", L"Shaww.", L"Dhu Q.", L"Dhu H."},
    {L"محرم", L"صفر", L"ربيع ١", L"ربيع ٢", L"جمادى ١", L"جمادى ٢", L"رجب",
     L"شعبان", L"رمضان", L"شوال", L"القعدة", L"الحجة"},
};

constexpr PCWSTR kLabels[2] = {L"Hijri (Umm al-Qura)",
                               L"التقويم الهجري (أم القرى)"};

struct Occasion {
    int month;
    int day;
    PCWSTR shortName[2];
    PCWSTR longName[2];
};

constexpr Occasion kOccasions[] = {
    {1, 1, {L"Muharr.", L"محرم"}, {L"Islamic new year", L"رأس السنة الهجرية"}},
    {1, 10, {L"Ashura", L"عاشوراء"}, {L"Ashura", L"عاشوراء"}},
    {10, 1, {L"Eid", L"العيد"}, {L"Eid al-Fitr", L"عيد الفطر"}},
    {12, 9, {L"Arafah", L"عرفة"}, {L"Day of Arafah", L"يوم عرفة"}},
    {12, 10, {L"Eid", L"العيد"}, {L"Eid al-Adha", L"عيد الأضحى"}},
};

const Occasion* FindOccasion(const HijriDate& d) {
    if (!g_highlight) {
        return nullptr;
    }
    for (const auto& o : kOccasions) {
        if (o.month == d.month && o.day == d.day) {
            return &o;
        }
    }
    return nullptr;
}

// The few ICU functions needed, loaded at run time.
struct Icu {
    void*(__cdecl* udat_open)(int timeStyle, int dateStyle, const char* locale,
                              const wchar_t* tz, int tzLength,
                              const wchar_t* pattern, int patternLength,
                              int* status);
    void(__cdecl* udat_close)(void* format);
    int(__cdecl* udat_getSymbols)(const void* format, int type, int index,
                                  wchar_t* result, int capacity, int* status);
    int(__cdecl* udat_formatCalendar)(const void* format, void* calendar,
                                      wchar_t* result, int capacity,
                                      void* position, int* status);
    void*(__cdecl* ucal_open)(const wchar_t* tz, int tzLength,
                              const char* locale, int type, int* status);
    void(__cdecl* ucal_close)(void* calendar);
    void(__cdecl* ucal_setDateTime)(void* calendar, int year, int month,
                                    int day, int hour, int minute, int second,
                                    int* status);
    void*(__cdecl* udatpg_open)(const char* locale, int* status);
    void(__cdecl* udatpg_close)(void* generator);
    int(__cdecl* udatpg_getBestPattern)(void* generator,
                                        const wchar_t* skeleton, int length,
                                        wchar_t* result, int capacity,
                                        int* status);
    void*(__cdecl* uldn_open)(const char* locale, int dialectHandling,
                              int* status);
    void(__cdecl* uldn_close)(void* names);
    int(__cdecl* uldn_keyValueDisplayName)(const void* names, const char* key,
                                           const char* value, wchar_t* result,
                                           int capacity, int* status);

    static const Icu* Get() {
        static const Icu* instance = []() -> const Icu* {
            static Icu icu;
            HMODULE module = LoadLibraryExW(L"icu.dll", nullptr,
                                            LOAD_LIBRARY_SEARCH_SYSTEM32);
            bool ok = module != nullptr;
            auto load = [&](auto& function, const char* name) {
                function = reinterpret_cast<std::decay_t<decltype(function)>>(
                    ok ? GetProcAddress(module, name) : nullptr);
                ok = ok && function;
            };
#define LOAD_ICU(name) load(icu.name, #name)
            LOAD_ICU(udat_open);
            LOAD_ICU(udat_close);
            LOAD_ICU(udat_getSymbols);
            LOAD_ICU(udat_formatCalendar);
            LOAD_ICU(ucal_open);
            LOAD_ICU(ucal_close);
            LOAD_ICU(ucal_setDateTime);
            LOAD_ICU(udatpg_open);
            LOAD_ICU(udatpg_close);
            LOAD_ICU(udatpg_getBestPattern);
            LOAD_ICU(uldn_open);
            LOAD_ICU(uldn_close);
            LOAD_ICU(uldn_keyValueDisplayName);
#undef LOAD_ICU
            return ok ? &icu : nullptr;
        }();
        return instance;
    }
};

// Calls an ICU function that fills a buffer; returns an empty string on error.
template <typename F>
std::wstring IcuString(F&& call) {
    wchar_t buffer[256];
    int status = 0;
    int length = call(buffer, static_cast<int>(ARRAYSIZE(buffer)), &status);
    return status <= 0 && length > 0 && length < 256
               ? std::wstring(buffer, length)
               : std::wstring();
}

std::wstring IcuFormat(const std::string& locale, const std::wstring& pattern,
                       const HijriDate& d) {
    const Icu* icu = Icu::Get();
    std::wstring result;
    int status = 0;
    constexpr int kUsePattern = -2;
    void* format = icu->udat_open(kUsePattern, kUsePattern, locale.c_str(),
                                  nullptr, 0, pattern.c_str(), -1, &status);
    void* calendar = icu->ucal_open(nullptr, 0, locale.c_str(), 0, &status);
    if (status <= 0 && format && calendar) {
        icu->ucal_setDateTime(calendar, d.year, d.month - 1, d.day, 12, 0, 0,
                              &status);
        if (status <= 0) {
            result = IcuString([&](wchar_t* buffer, int size, int* error) {
                return icu->udat_formatCalendar(format, calendar, buffer, size,
                                                nullptr, error);
            });
        }
    }
    if (calendar) {
        icu->ucal_close(calendar);
    }
    if (format) {
        icu->udat_close(format);
    }
    return result;
}

// ICU gives some months 29 days where Windows gives them 30, which would turn
// the 30th into the 1st of the next month. So ICU only formats the month and
// year, and the day calculated by Windows is put into the pattern as text.
std::wstring IcuLongDate(const std::string& locale, const std::wstring& pattern,
                         const std::wstring& dayText, const HijriDate& d) {
    std::wstring result;
    bool quoted = false;
    for (size_t i = 0; i < pattern.size(); i++) {
        if (pattern[i] == L'\'') {
            quoted = !quoted;
        }
        if (quoted || pattern[i] != L'd') {
            result += pattern[i];
            continue;
        }
        result += L"'" + dayText + L"'";
        while (i + 1 < pattern.size() && pattern[i + 1] == L'd') {
            i++;
        }
    }
    return IcuFormat(locale, result, {d.year, d.month, 1});
}

// Everything the mod displays, in one language.
struct Text {
    int builtIn = 0;  // Index into the tables above, or -1 when using ICU.
    std::wstring label;
    std::wstring months[12];
    std::wstring shortMonths[12];
    std::wstring days[30];
    std::string icuLocale;
    std::wstring icuPattern;
};

bool IsLanguage(std::wstring_view locale, std::wstring_view language) {
    return locale.substr(0, language.size()) == language &&
           (locale.size() == language.size() || locale[language.size()] == L'-');
}

bool LoadIcuText(std::wstring_view locale, Text* text) {
    const Icu* icu = Icu::Get();
    if (!icu) {
        return false;
    }

    text->builtIn = -1;
    const std::string language(locale.begin(), locale.end());
    text->icuLocale = language + "@calendar=islamic-umalqura";
    const char* icuLocale = text->icuLocale.c_str();

    int status = 0;
    void* generator = icu->udatpg_open(icuLocale, &status);
    if (status > 0 || !generator) {
        return false;
    }
    text->icuPattern = IcuString([&](wchar_t* buffer, int size, int* error) {
        return icu->udatpg_getBestPattern(generator, L"yMMMMd", 6, buffer, size,
                                          error);
    });
    icu->udatpg_close(generator);
    if (text->icuPattern.empty()) {
        return false;
    }

    void* format =
        icu->udat_open(-2, -2, icuLocale, nullptr, 0,
                       text->icuPattern.c_str(), -1, &status);
    if (status > 0 || !format) {
        return false;
    }
    bool ok = true;
    for (int i = 0; i < 12; i++) {
        auto symbol = [&](int type) {
            return IcuString([&](wchar_t* buffer, int size, int* error) {
                return icu->udat_getSymbols(format, type, i, buffer, size,
                                            error);
            });
        };
        constexpr int kMonthNames = 1, kShortMonthNames = 2;
        text->months[i] = symbol(kMonthNames);
        text->shortMonths[i] = symbol(kShortMonthNames);
        ok = ok && !text->months[i].empty() && !text->shortMonths[i].empty();
    }
    icu->udat_close(format);

    for (int i = 0; i < 30; i++) {
        // Formatted as a year, since not every month has a 30th day.
        text->days[i] = IcuFormat(text->icuLocale, L"y", {i + 1, 1, 1});
        ok = ok && !text->days[i].empty();
    }

    status = 0;
    if (void* names = icu->uldn_open(language.c_str(), 0, &status)) {
        text->label = IcuString([&](wchar_t* buffer, int size, int* error) {
            return icu->uldn_keyValueDisplayName(
                names, "calendar", "islamic-umalqura", buffer, size, error);
        });
        icu->uldn_close(names);
    }
    if (text->label.empty() || text->label == L"islamic-umalqura") {
        text->label = kLabels[0];
    }
    return ok;
}

std::shared_ptr<const Text> LoadText(std::wstring_view locale) {
    auto text = std::make_shared<Text>();
    const bool arabic = IsLanguage(locale, L"ar");
    if (!arabic && !IsLanguage(locale, L"en") &&
        LoadIcuText(locale, text.get())) {
        return text;
    }

    *text = {};
    text->builtIn = arabic ? 1 : 0;
    text->label = kLabels[text->builtIn];
    for (int i = 0; i < 12; i++) {
        text->months[i] = kMonths[text->builtIn][i];
        text->shortMonths[i] = kShortMonths[text->builtIn][i];
    }
    for (int i = 0; i < 30; i++) {
        text->days[i] = std::to_wstring(i + 1);
        if (arabic) {
            for (auto& c : text->days[i]) {
                c = static_cast<wchar_t>(c - L'0' + 0x0660);
            }
        }
    }
    return text;
}

std::mutex g_textMutex;
std::shared_ptr<const Text> g_text;

std::shared_ptr<const Text> GetText() {
    std::lock_guard lock(g_textMutex);
    return g_text;
}

std::wstring LongDate(const Text& text, const HijriDate& d) {
    if (text.builtIn < 0) {
        std::wstring date = IcuLongDate(text.icuLocale, text.icuPattern,
                                        text.days[d.day - 1], d);
        if (!date.empty()) {
            return date;
        }
    }
    std::wstring year = std::to_wstring(d.year);
    if (text.builtIn == 1) {
        for (auto& c : year) {
            c = static_cast<wchar_t>(c - L'0' + 0x0660);
        }
    }
    std::wstring date =
        text.days[d.day - 1] + L" " + text.months[d.month - 1] + L" " + year;
    const Occasion* occasion = FindOccasion(d);
    if (occasion && text.builtIn >= 0) {
        date += text.builtIn == 1 ? L"، " : L", ";
        date += occasion->longName[text.builtIn];
    }
    return date;
}

// What a highlighted day cell shows. There are no occasion names for ICU
// languages, so those keep the usual text and are only highlighted.
std::wstring OccasionCellText(const Text& text, const HijriDate& d) {
    const Occasion* occasion = FindOccasion(d);
    if (!occasion) {
        return {};
    }
    if (text.builtIn >= 0) {
        return occasion->shortName[text.builtIn];
    }
    return d.day == 1 ? text.shortMonths[d.month - 1] : text.days[d.day - 1];
}

// Mirrors CALDATETIME from the Windows SDK, which MinGW headers don't provide.
struct CalDateTime {
    UINT calId;
    UINT era;
    UINT year;
    UINT month;
    UINT day;
    UINT dayOfWeek;
    UINT hour;
    UINT minute;
    UINT second;
    ULONG tick;
};

bool ToHijri(int year, int month, int day, HijriDate* out) {
    using Convert_t = BOOL(WINAPI*)(const SYSTEMTIME*, UINT, CalDateTime*);
    static const auto convert = reinterpret_cast<Convert_t>(GetProcAddress(
        GetModuleHandleW(L"kernel32.dll"), "ConvertSystemTimeToCalDateTime"));
    if (!convert) {
        return false;
    }

    SYSTEMTIME st{};
    st.wYear = static_cast<WORD>(year);
    st.wMonth = static_cast<WORD>(month);
    st.wDay = static_cast<WORD>(day);
    st.wHour = 12;

    // The round trip applies the adjustment and fills in the day of week.
    FILETIME ft;
    if (!SystemTimeToFileTime(&st, &ft)) {
        return false;
    }
    ULARGE_INTEGER t;
    t.LowPart = ft.dwLowDateTime;
    t.HighPart = ft.dwHighDateTime;
    t.QuadPart += static_cast<LONGLONG>(g_dayAdjustment) * 864000000000LL;
    ft.dwLowDateTime = t.LowPart;
    ft.dwHighDateTime = t.HighPart;
    if (!FileTimeToSystemTime(&ft, &st)) {
        return false;
    }

    CalDateTime cdt{};
    if (!convert(&st, kCalUmAlQura, &cdt) || cdt.month < 1 || cdt.month > 12 ||
        cdt.day < 1 || cdt.day > 30) {
        return false;
    }
    *out = {static_cast<int>(cdt.year), static_cast<int>(cdt.month),
            static_cast<int>(cdt.day)};
    return true;
}

bool ReadGregorianDate(void* calendarAbi, int* year, int* month, int* day) {
    try {
        winrt::Windows::Globalization::Calendar calendar{nullptr};
        winrt::copy_from_abi(calendar, calendarAbi);
        if (!calendar) {
            return false;
        }
        const auto gregorian =
            winrt::Windows::Globalization::CalendarIdentifiers::Gregorian();
        if (calendar.GetCalendarSystem() != gregorian) {
            calendar = calendar.Clone();
            calendar.ChangeCalendarSystem(gregorian);
        }
        *year = calendar.Year();
        *month = calendar.Month();
        *day = calendar.Day();
        return true;
    } catch (...) {
        Wh_Log(L"Reading the date failed: %08X",
               static_cast<unsigned>(winrt::to_hresult()));
        return false;
    }
}

using SetString_t = HRESULT(WINAPI*)(void* pThis, HSTRING value);
using SetBool_t = HRESULT(WINAPI*)(void* pThis, bool value);
SetString_t SetMonthName;
SetString_t SetDayName;
SetString_t SetLunarHoliday;
SetString_t SetGregorianHoliday;
SetString_t SetSolarTerm;
SetBool_t SetIsFirstDay;

HSTRING MakeString(std::wstring_view s) {
    HSTRING h = nullptr;
    WindowsCreateString(s.data(), static_cast<UINT32>(s.size()), &h);
    return h;
}

void Assign(SetString_t setter, void* model, std::wstring_view value) {
    HSTRING h = MakeString(value);
    setter(model, h);
    WindowsDeleteString(h);
}

using GetLunarData_t = void*(WINAPI*)(void* pThis, void* calendar);
GetLunarData_t GetLunarData_Original;
void* WINAPI GetLunarData_Hook(void* pThis, void* calendar) {
    int year, month, day;
    bool haveDate = ReadGregorianDate(calendar, &year, &month, &day);

    void* model = GetLunarData_Original(pThis, calendar);
    if (!model) {
        return model;
    }
    if (!haveDate || !IsHijriSelected()) {
        std::lock_guard lock(g_datesMutex);
        g_dates.erase(model);
        return model;
    }

    HijriDate d{};
    const bool converted = ToHijri(year, month, day, &d);
    const auto text = GetText();

    // Outside the supported range, show nothing instead of a Chinese date.
    Assign(SetMonthName, model, converted ? text->shortMonths[d.month - 1] : L"");
    Assign(SetDayName, model, converted ? text->days[d.day - 1] : L"");
    Assign(SetLunarHoliday, model, converted ? OccasionCellText(*text, d) : L"");
    Assign(SetGregorianHoliday, model, L"");
    Assign(SetSolarTerm, model, L"");
    SetIsFirstDay(model, converted && d.day == 1);

    std::lock_guard lock(g_datesMutex);
    if (g_dates.size() > 4096) {
        g_dates.clear();
    }
    if (converted) {
        g_dates[model] = d;
    } else {
        g_dates.erase(model);
    }
    return model;
}

using GetDetailedTitle_t = HSTRING(WINAPI*)(void* model);
GetDetailedTitle_t GetDetailedTitle_Original;
HSTRING WINAPI GetDetailedTitle_Hook(void* model) {
    HijriDate d;
    {
        std::lock_guard lock(g_datesMutex);
        auto it = g_dates.find(model);
        if (it == g_dates.end()) {
            return GetDetailedTitle_Original(model);
        }
        d = it->second;
    }

    return MakeString(LongDate(*GetText(), d));
}

// The Settings app: adding Hijri to the list of additional calendars.

namespace wf = winrt::Windows::Foundation;
using ValueList = wf::Collections::IVector<wf::IInspectable>;

std::wstring_view ViewOf(HSTRING s) {
    UINT32 length = 0;
    PCWSTR buffer = WindowsGetStringRawBuffer(s, &length);
    return {buffer, length};
}

using GetInspectable_t = HRESULT(WINAPI*)(void* pThis, void** value);
GetInspectable_t GetPossibleValues_Original;
GetInspectable_t GetValue_Original;

// The built-in options, in order: off, Simplified Chinese, Traditional Chinese.
ValueList BuiltInOptions(void* pThis) {
    ValueList list{nullptr};
    wf::IInspectable raw{nullptr};
    if (SUCCEEDED(GetPossibleValues_Original(pThis, winrt::put_abi(raw))) && raw) {
        list = raw.try_as<ValueList>();
    }
    return list && list.Size() == 3 ? list : nullptr;
}

winrt::hstring BuiltInValue(void* pThis) {
    wf::IInspectable raw{nullptr};
    if (FAILED(GetValue_Original(pThis, winrt::put_abi(raw))) || !raw) {
        return {};
    }
    auto value = raw.try_as<wf::IPropertyValue>();
    return value && value.Type() == wf::PropertyType::String
               ? value.GetString()
               : winrt::hstring{};
}

HRESULT WINAPI GetPossibleValues_Hook(void* pThis, void** value) {
    HRESULT hr = GetPossibleValues_Original(pThis, value);
    if (FAILED(hr) || !value || !*value) {
        return hr;
    }
    try {
        wf::IInspectable result{nullptr};
        winrt::copy_from_abi(result, *value);
        auto list = result.try_as<ValueList>();
        if (list && list.Size() == 3) {
            list.Append(wf::PropertyValue::CreateString(GetText()->label));
        }
    } catch (...) {
        Wh_Log(L"Adding the option failed: %08X",
               static_cast<unsigned>(winrt::to_hresult()));
    }
    return hr;
}

HRESULT WINAPI GetValue_Hook(void* pThis, void** value) {
    HRESULT hr = GetValue_Original(pThis, value);
    if (FAILED(hr) || !value || !*value || !IsHijriSelected()) {
        return hr;
    }
    try {
        auto options = BuiltInOptions(pThis);
        auto current = BuiltInValue(pThis);
        // If the calendar was turned off elsewhere, show it as off.
        if (options && !current.empty() &&
            current != winrt::unbox_value<winrt::hstring>(options.GetAt(0))) {
            auto hijri = wf::PropertyValue::CreateString(GetText()->label);
            static_cast<::IUnknown*>(*value)->Release();
            *value = winrt::detach_abi(hijri);
        }
    } catch (...) {
        Wh_Log(L"Reading the choice failed: %08X",
               static_cast<unsigned>(winrt::to_hresult()));
    }
    return hr;
}

using SetValue_t = HRESULT(WINAPI*)(void* pThis, HSTRING value);
SetValue_t SetValue_Original;
HRESULT WINAPI SetValue_Hook(void* pThis, HSTRING value) {
    try {
        // Anything that isn't a built-in option is ours. The label isn't
        // compared, as it may have changed while the page was open.
        auto options = BuiltInOptions(pThis);
        bool builtIn = !options;
        for (uint32_t i = 0; options && i < options.Size(); i++) {
            builtIn |= winrt::unbox_value<winrt::hstring>(options.GetAt(i)) ==
                       ViewOf(value);
        }
        if (builtIn) {
            Wh_SetIntValue(kSelectedValue, 0);
            return SetValue_Original(pThis, value);
        }

        // The shell only refreshes when the stored value changes, so store
        // whichever Chinese option isn't the current one.
        auto stored = winrt::unbox_value<winrt::hstring>(options.GetAt(2));
        if (stored == BuiltInValue(pThis)) {
            stored = winrt::unbox_value<winrt::hstring>(options.GetAt(1));
        }
        const bool before = IsHijriSelected();
        Wh_SetIntValue(kSelectedValue, 1);
        HRESULT hr = SetValue_Original(
            pThis, static_cast<HSTRING>(winrt::get_abi(stored)));
        if (FAILED(hr)) {
            Wh_SetIntValue(kSelectedValue, before);
        }
        return hr;
    } catch (...) {
        return winrt::to_hresult();
    }
}

bool HookSettings() {
    // Loaded up front so symbols are resolved before the page needs them.
    HMODULE module = LoadLibraryExW(L"SettingsHandlers_nt.dll", nullptr,
                                    LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) {
        Wh_Log(L"SettingsHandlers_nt.dll didn't load: %u", GetLastError());
        return false;
    }

    // SettingsHandlers_nt.dll
    WindhawkUtils::SYMBOL_HOOK hooks[] = {
        {{LR"(protected: virtual long __cdecl SystemSettings::DataModel::CLunarCalendarLanguageSetting::GetPossibleValues(struct IInspectable * *))"},
         &GetPossibleValues_Original,
         GetPossibleValues_Hook},
        {{LR"(protected: virtual long __cdecl SystemSettings::DataModel::CLunarCalendarLanguageSetting::GetValue(struct IInspectable * *))"},
         &GetValue_Original,
         GetValue_Hook},
        {{LR"(protected: virtual long __cdecl SystemSettings::DataModel::CLunarCalendarLanguageSetting::SetValue(struct HSTRING__ *))"},
         &SetValue_Original,
         SetValue_Hook},
    };
    bool ok = WindhawkUtils::HookSymbols(module, hooks, ARRAYSIZE(hooks));
    Wh_Log(L"Hooking Settings: %s", ok ? L"ok" : L"FAILED");
    return ok;
}

bool IsSettingsApp() {
    WCHAR path[MAX_PATH];
    DWORD length = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    PCWSTR name = length ? wcsrchr(path, L'\\') : nullptr;
    return name && _wcsicmp(name + 1, L"SystemSettings.exe") == 0;
}

bool HookClockFlyout(HMODULE module) {
#define MODEL_SETTER(name, type)                                              \
    LR"([thunk]:public: virtual long __cdecl ClockFlyout::Models::LunarDataModel::[ClockFlyout::Models::ILunarDataModel]::__abi_ClockFlyout_Models_ILunarDataModel____abi_set_)" name \
    LR"(`adjustor{8}' ()" type L")"

    // ClockFlyoutExperience.dll
    WindhawkUtils::SYMBOL_HOOK hooks[] = {
        {{LR"(public: virtual struct ClockFlyout::Models::ILunarDataModel ^ __cdecl ClockFlyout::Models::ChineseLunarDataProvider::[ClockFlyout::Models::ILunarDataProvider]::GetLunarDataForGregorianDate(class Windows::Globalization::Calendar ^))"},
         &GetLunarData_Original,
         GetLunarData_Hook},
        {{LR"(class Platform::String ^ __cdecl ClockFlyout::Utilities::LunarHelper::GetDetailedTitle(struct ClockFlyout::Models::ILunarDataModel ^))"},
         &GetDetailedTitle_Original,
         GetDetailedTitle_Hook},
        {{MODEL_SETTER(L"MonthName", L"class Platform::String ^")}, &SetMonthName},
        {{MODEL_SETTER(L"DayName", L"class Platform::String ^")}, &SetDayName},
        {{MODEL_SETTER(L"LunarHoliday", L"class Platform::String ^")}, &SetLunarHoliday},
        {{MODEL_SETTER(L"GregorianHoliday", L"class Platform::String ^")}, &SetGregorianHoliday},
        {{MODEL_SETTER(L"SolarTerm", L"class Platform::String ^")}, &SetSolarTerm},
        {{MODEL_SETTER(L"IsFirstDayInLunarMonth", L"bool")}, &SetIsFirstDay},
    };
#undef MODEL_SETTER

    bool ok = WindhawkUtils::HookSymbols(module, hooks, ARRAYSIZE(hooks));
    Wh_Log(L"Hooking the clock flyout: %s", ok ? L"ok" : L"FAILED");
    return ok;
}

using LoadLibraryExW_t = decltype(&LoadLibraryExW);
LoadLibraryExW_t LoadLibraryExW_Original;
HMODULE WINAPI LoadLibraryExW_Hook(LPCWSTR fileName, HANDLE file, DWORD flags) {
    HMODULE module = LoadLibraryExW_Original(fileName, file, flags);
    if (module && !(reinterpret_cast<ULONG_PTR>(module) & 3) && !g_hooked &&
        GetModuleHandleW(L"ClockFlyoutExperience.dll") == module &&
        !g_hooked.exchange(true)) {
        if (HookClockFlyout(module)) {
            Wh_ApplyHookOperations();
        }
    }
    return module;
}

std::wstring DisplayLanguage() {
    WCHAR languages[512];
    ULONG count = 0;
    ULONG size = ARRAYSIZE(languages);
    if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, languages,
                                    &size) &&
        count > 0) {
        return languages;  // The first entry of a null-separated list.
    }
    return L"en-US";
}

void LoadSettings() {
    PCWSTR setting = Wh_GetStringSetting(L"language");
    std::wstring locale = setting;
    Wh_FreeStringSetting(setting);
    if (locale.empty() || locale == L"auto") {
        locale = DisplayLanguage();
    }
    auto text = LoadText(locale);
    {
        std::lock_guard lock(g_textMutex);
        g_text = std::move(text);
    }

    int adjustment = Wh_GetIntSetting(L"dayAdjustment");
    g_dayAdjustment = adjustment < -2 ? -2 : adjustment > 2 ? 2 : adjustment;
    g_highlight = Wh_GetIntSetting(L"highlightOccasions") != 0;
}

BOOL Wh_ModInit() {
    Wh_Log(L">");
    LoadSettings();

    if (IsSettingsApp()) {
        g_hooked = true;
        return HookSettings();
    }

    if (HMODULE module = GetModuleHandleW(L"ClockFlyoutExperience.dll")) {
        g_hooked = true;
        return HookClockFlyout(module);
    }

    HMODULE kernelBase = GetModuleHandleW(L"kernelbase.dll");
    auto loadLibraryExW = reinterpret_cast<LoadLibraryExW_t>(
        GetProcAddress(kernelBase, "LoadLibraryExW"));
    return WindhawkUtils::SetFunctionHook(loadLibraryExW, LoadLibraryExW_Hook,
                                          &LoadLibraryExW_Original);
}

void Wh_ModAfterInit() {
    // The library may have loaded between the check above and the hook.
    if (!g_hooked) {
        HMODULE module = GetModuleHandleW(L"ClockFlyoutExperience.dll");
        if (module && !g_hooked.exchange(true) && HookClockFlyout(module)) {
            Wh_ApplyHookOperations();
        }
    }
}

void Wh_ModSettingsChanged() {
    LoadSettings();
}
