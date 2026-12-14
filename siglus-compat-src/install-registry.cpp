#include <windows.h>
#include <MinHook.h>
#include <cstring>
#include <cwchar>

void UsePortableSaveDirectory();

namespace {
int virtualInstallKey;
const HKEY installKey = reinterpret_cast<HKEY>(&virtualInstallKey);
char keyNameA[256];
wchar_t keyNameW[256];
wchar_t gameDirectory[MAX_PATH];
wchar_t setupDirectory[MAX_PATH];

decltype(&RegOpenKeyExA) openA;
decltype(&RegOpenKeyExW) openW;
decltype(&RegQueryValueExA) queryA;
decltype(&RegQueryValueExW) queryW;
decltype(&RegCloseKey) closeKey;

bool ReadInstallKey() {
    wchar_t iniPath[MAX_PATH];
    if (swprintf_s(iniPath, L"%ls\\reg.ini", gameDirectory) < 0) {
        return false;
    }
    const HANDLE file = CreateFileW(iniPath, GENERIC_READ, FILE_SHARE_READ, nullptr,
                                   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }

    char line[512]{};
    DWORD size = 0;
    const BOOL read = ReadFile(file, line, sizeof(line) - 1, &size, nullptr);
    CloseHandle(file);
    if (!read || strncmp(line, "#REGNAME", 8) != 0) {
        return false;
    }
    const char* first = strchr(line, '"');
    const char* last = first ? strchr(first + 1, '"') : nullptr;
    if (!last || strncmp(first + 1, "130cm\\\\", 7) != 0) {
        return false;
    }
    const char* title = first + 8;
    const int prefixLength = sprintf_s(keyNameA, "SOFTWARE\\130cm\\");
    const size_t titleLength = last - title;
    if (titleLength == 0 || titleLength >= sizeof(keyNameA) - prefixLength) {
        return false;
    }
    memcpy(keyNameA + prefixLength, title, titleLength);
    return MultiByteToWideChar(932, MB_ERR_INVALID_CHARS, keyNameA, -1,
                               keyNameW, ARRAYSIZE(keyNameW)) != 0;
}

LSTATUS WINAPI OpenInstallA(HKEY parent, LPCSTR name, DWORD options, REGSAM access, PHKEY result) {
    if (parent == HKEY_LOCAL_MACHINE && name && result && _stricmp(name, keyNameA) == 0) {
        UsePortableSaveDirectory();
        *result = installKey;
        return ERROR_SUCCESS;
    }
    return openA(parent, name, options, access, result);
}

LSTATUS WINAPI OpenInstallW(HKEY parent, LPCWSTR name, DWORD options, REGSAM access, PHKEY result) {
    if (parent == HKEY_LOCAL_MACHINE && name && result && _wcsicmp(name, keyNameW) == 0) {
        UsePortableSaveDirectory();
        *result = installKey;
        return ERROR_SUCCESS;
    }
    return openW(parent, name, options, access, result);
}

LPCWSTR InstallValue(LPCWSTR name) {
    if (!name) return nullptr;
    if (_wcsicmp(name, L"exe_dir") == 0 || _wcsicmp(name, L"dat_dir") == 0) return gameDirectory;
    if (_wcsicmp(name, L"setup_dir") == 0) return setupDirectory;
    if (_wcsicmp(name, L"dat_setup") == 0) return L"full";
    return nullptr;
}

LSTATUS ReturnString(const void* value, DWORD bytes, LPDWORD type, LPBYTE data, LPDWORD size) {
    if (!size) return ERROR_INVALID_PARAMETER;
    const DWORD capacity = data ? *size : 0;
    if (type) *type = REG_SZ;
    *size = bytes;
    if (!data) return ERROR_SUCCESS;
    if (capacity < bytes) return ERROR_MORE_DATA;
    memcpy(data, value, bytes);
    return ERROR_SUCCESS;
}

LSTATUS WINAPI QueryInstallW(HKEY key, LPCWSTR name, LPDWORD reserved,
                            LPDWORD type, LPBYTE data, LPDWORD size) {
    if (key != installKey) return queryW(key, name, reserved, type, data, size);
    if (reserved) return ERROR_INVALID_PARAMETER;
    const auto value = InstallValue(name);
    if (!value) return ERROR_FILE_NOT_FOUND;
    return ReturnString(value, static_cast<DWORD>((wcslen(value) + 1) * sizeof(wchar_t)),
                        type, data, size);
}

LSTATUS WINAPI QueryInstallA(HKEY key, LPCSTR name, LPDWORD reserved,
                            LPDWORD type, LPBYTE data, LPDWORD size) {
    if (key != installKey) return queryA(key, name, reserved, type, data, size);
    if (reserved) return ERROR_INVALID_PARAMETER;
    wchar_t wideName[32];
    if (!name || !MultiByteToWideChar(CP_ACP, 0, name, -1, wideName, ARRAYSIZE(wideName))) {
        return ERROR_FILE_NOT_FOUND;
    }
    const auto value = InstallValue(wideName);
    if (!value) return ERROR_FILE_NOT_FOUND;
    char encoded[MAX_PATH * 2];
    const int bytes = WideCharToMultiByte(932, 0, value, -1, encoded, ARRAYSIZE(encoded),
                                          nullptr, nullptr);
    if (!bytes) return static_cast<LSTATUS>(GetLastError());
    return ReturnString(encoded, bytes, type, data, size);
}

LSTATUS WINAPI CloseInstall(HKEY key) {
    return key == installKey ? ERROR_SUCCESS : closeKey(key);
}

template <typename Function>
bool Hook(HMODULE module, const char* name, Function detour, Function& original) {
    auto target = reinterpret_cast<void*>(GetProcAddress(module, name));
    void* trampoline = nullptr;
    if (!target || MH_CreateHook(target, reinterpret_cast<void*>(detour), &trampoline) != MH_OK) {
        return false;
    }
    original = reinterpret_cast<Function>(trampoline);
    return MH_QueueEnableHook(target) == MH_OK;
}
}

void InitializeInstallRegistry() {
    const DWORD length = GetModuleFileNameW(nullptr, gameDirectory, ARRAYSIZE(gameDirectory));
    if (!length || length >= ARRAYSIZE(gameDirectory)) return;
    auto filename = wcsrchr(gameDirectory, L'\\');
    if (!filename || _wcsicmp(filename + 1, L"SiglusEngine.exe") != 0) return;
    *filename = L'\0';

    wcscpy_s(setupDirectory, gameDirectory);
    auto parent = wcsrchr(setupDirectory, L'\\');
    if (parent && parent != setupDirectory + 2) *parent = L'\0';
    if (!ReadInstallKey()) return;

    const HMODULE advapi = GetModuleHandleW(L"advapi32.dll");
    if (!advapi || MH_Initialize() != MH_OK) return;
    if (!Hook(advapi, "RegOpenKeyExA", OpenInstallA, openA) ||
        !Hook(advapi, "RegOpenKeyExW", OpenInstallW, openW) ||
        !Hook(advapi, "RegQueryValueExA", QueryInstallA, queryA) ||
        !Hook(advapi, "RegQueryValueExW", QueryInstallW, queryW) ||
        !Hook(advapi, "RegCloseKey", CloseInstall, closeKey) ||
        MH_ApplyQueued() != MH_OK) {
        MH_Uninitialize();
    }
}

DWORD WINAPI InitializeGameCompatibility(LPVOID);

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        // The packed engine restores its original code after loading this DLL.
        if (HANDLE worker = CreateThread(nullptr, 0, InitializeGameCompatibility, nullptr, 0, nullptr)) {
            CloseHandle(worker);
        }
        InitializeInstallRegistry();
    }
    return TRUE;
}


