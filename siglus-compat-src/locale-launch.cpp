#include <windows.h>
#include <cwchar>

namespace {
struct LocaleEnvironment {
    ULONG ansiCodePage;
    ULONG oemCodePage;
    ULONG locale;
    ULONG charset;
    ULONG hookUiLanguage;
    WCHAR defaultFace[LF_FACESIZE];
    LONG bias;
    WCHAR standardName[32];
    SHORT standardStart[8];
    LONG standardBias;
    WCHAR daylightName[32];
    SHORT daylightStart[8];
    LONG daylightBias;
    ULONGLONG registryEntryCount;
};

struct EmulatorProcess : PROCESS_INFORMATION {
    void* firstLoadDll;
};

using CreateLocaleProcess = DWORD (WINAPI*)(
    LocaleEnvironment*, PCWSTR, PCWSTR, PCWSTR, ULONG, LPSTARTUPINFOW,
    EmulatorProcess*, LPSECURITY_ATTRIBUTES, LPSECURITY_ATTRIBUTES, PVOID, HANDLE);

struct RegistryTimeZone {
    LONG bias;
    LONG standardBias;
    LONG daylightBias;
    SYSTEMTIME standardDate;
    SYSTEMTIME daylightDate;
};

bool ReadTimeZone(const wchar_t* name, LocaleEnvironment& locale) {
    wchar_t key[256];
    if (swprintf_s(key, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Time Zones\\%ls", name) < 0) {
        return false;
    }
    RegistryTimeZone zone{};
    DWORD size = sizeof(zone);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, L"TZI", RRF_RT_REG_BINARY, nullptr, &zone, &size)
        != ERROR_SUCCESS || size != sizeof(zone)) {
        return false;
    }
    size = sizeof(locale.standardName);
    RegGetValueW(HKEY_LOCAL_MACHINE, key, L"Std", RRF_RT_REG_SZ, nullptr, locale.standardName, &size);
    size = sizeof(locale.daylightName);
    RegGetValueW(HKEY_LOCAL_MACHINE, key, L"Dlt", RRF_RT_REG_SZ, nullptr, locale.daylightName, &size);
    locale.bias = zone.bias;
    locale.standardBias = zone.standardBias;
    locale.daylightBias = zone.daylightBias;
    return true;
}
}

void RelaunchWithGameLocale() {
    wchar_t exe[MAX_PATH];
    const DWORD length = GetModuleFileNameW(nullptr, exe, ARRAYSIZE(exe));
    if (!length || length >= ARRAYSIZE(exe)) return;
    const auto filename = wcsrchr(exe, L'\\');
    if (!filename || _wcsicmp(filename + 1, L"SiglusEngine.exe") != 0) return;

    constexpr wchar_t section[] = L"LocaleEmulator";
    wchar_t ini[MAX_PATH];
    wchar_t loaderPath[MAX_PATH];
    const auto directoryLength = static_cast<int>(filename - exe + 1);
    if (swprintf_s(ini, L"%.*lsfontfix.ini", directoryLength, exe) < 0 ||
        swprintf_s(loaderPath, L"%.*lsLoaderDll.dll", directoryLength, exe) < 0) return;
    if (!GetPrivateProfileIntW(section, L"Enable", 1, ini)) return;

    LocaleEnvironment locale{};
    locale.ansiCodePage = GetPrivateProfileIntW(section, L"CodePage", 932, ini);
    if (GetACP() == locale.ansiCodePage) return;
    locale.oemCodePage = locale.ansiCodePage;
    locale.locale = GetPrivateProfileIntW(section, L"Locale", 1041, ini);
    locale.charset = GetPrivateProfileIntW(section, L"CharSet", SHIFTJIS_CHARSET, ini);
    wchar_t zone[128];
    GetPrivateProfileStringW(section, L"TimeZone", L"Tokyo Standard Time", zone, ARRAYSIZE(zone), ini);
    if (!ReadTimeZone(zone, locale)) return;
    const bool wait = GetPrivateProfileIntW(section, L"WaitForExit", 0, ini) != 0;

    constexpr wchar_t relaunchMarker[] = L"SPRING_COME_LOCALE_CHILD";
    if (GetEnvironmentVariableW(relaunchMarker, nullptr, 0)) return;

    const HMODULE loader = LoadLibraryExW(loaderPath, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!loader) return;
    const auto create = reinterpret_cast<CreateLocaleProcess>(GetProcAddress(loader, "LeCreateProcess"));
    EmulatorProcess child{};
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    GetStartupInfoW(&startup);
    if (create && SetEnvironmentVariableW(relaunchMarker, L"1")) {
        const DWORD result = create(&locale, exe, GetCommandLineW(), nullptr, 0, &startup, &child,
                                    nullptr, nullptr, nullptr, nullptr);
        SetEnvironmentVariableW(relaunchMarker, nullptr);
        if (result == ERROR_SUCCESS) {
            CloseHandle(child.hThread);
            if (wait) WaitForSingleObject(child.hProcess, INFINITE);
            CloseHandle(child.hProcess);
            ExitProcess(0);
        }
    }
    FreeLibrary(loader);
}
