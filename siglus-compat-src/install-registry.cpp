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

decltype(&CreateFileW) originalCreateFileW;
decltype(&GetFileAttributesW) originalGetFileAttributesW;
decltype(&GetFileAttributesExW) originalGetFileAttributesExW;
decltype(&FindFirstFileW) originalFindFirstFileW;

bool HasSuffixInsensitive(const wchar_t* text, const wchar_t* suffix) {
    const size_t textLen = wcslen(text);
    const size_t suffixLen = wcslen(suffix);
    return textLen >= suffixLen && _wcsicmp(text + textLen - suffixLen, suffix) == 0;
}

bool TryExistingPatchFile(const wchar_t* candidate, wchar_t (&outPath)[MAX_PATH]) {
    if (!originalGetFileAttributesW) return false;
    const DWORD attrs = originalGetFileAttributesW(candidate);
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        return false;
    }
    return wcscpy_s(outPath, candidate) == 0;
}

bool ResolvePatchFilePath(LPCWSTR path, wchar_t (&outPath)[MAX_PATH]) {
    if (!path || !*path || !gameDirectory[0]) return false;

    const wchar_t* p = path;
    if (wcsncmp(p, L"\\\\?\\", 4) == 0) p += 4;

    wchar_t normalized[MAX_PATH];
    size_t len = 0;
    for (; p[len] && len < ARRAYSIZE(normalized) - 1; ++len) {
        normalized[len] = (p[len] == L'/') ? L'\\' : p[len];
    }
    if (p[len] != L'\0') return false;
    normalized[len] = L'\0';

    const wchar_t* rel = nullptr;
    const size_t dirLen = wcslen(gameDirectory);
    if (len > dirLen && normalized[dirLen] == L'\\' &&
        _wcsnicmp(normalized, gameDirectory, dirLen) == 0) {
        rel = normalized + dirLen + 1;
    } else if (normalized[0] != L'\\' && !wcschr(normalized, L':')) {
        rel = normalized;
        while (rel[0] == L'.' && rel[1] == L'\\') rel += 2;
    } else {
        return false;
    }

    while (*rel == L'\\') ++rel;
    if (!*rel || _wcsnicmp(rel, L"patch\\", 6) == 0) return false;

    const wchar_t* lastSlash = wcsrchr(rel, L'\\');
    const wchar_t* fileName = lastSlash ? (lastSlash + 1) : rel;
    if (!*fileName) return false;

    const bool isGameexe = (_wcsicmp(fileName, L"Gameexe.dat") == 0);
    const bool isG00 = HasSuffixInsensitive(fileName, L".g00");
    if (!isGameexe && !isG00) return false;

    wchar_t candidate[MAX_PATH];
    if (swprintf_s(candidate, L"%ls\\patch\\%ls", gameDirectory, rel) > 0 &&
        TryExistingPatchFile(candidate, outPath)) {
        return true;
    }
    if (fileName != rel &&
        swprintf_s(candidate, L"%ls\\patch\\%ls", gameDirectory, fileName) > 0 &&
        TryExistingPatchFile(candidate, outPath)) {
        return true;
    }
    return false;
}

HANDLE WINAPI HookCreateFileW(LPCWSTR fileName, DWORD desiredAccess, DWORD shareMode,
                              LPSECURITY_ATTRIBUTES securityAttributes, DWORD creationDisposition,
                              DWORD flagsAndAttributes, HANDLE templateFile) {
    const bool readOnly = (desiredAccess & (GENERIC_WRITE | FILE_WRITE_DATA | FILE_APPEND_DATA | DELETE)) == 0;
    const bool openExisting = (creationDisposition == OPEN_EXISTING || creationDisposition == OPEN_ALWAYS);
    if (readOnly && openExisting) {
        wchar_t redirected[MAX_PATH];
        if (ResolvePatchFilePath(fileName, redirected)) {
            return originalCreateFileW(redirected, desiredAccess, shareMode, securityAttributes,
                                       creationDisposition, flagsAndAttributes, templateFile);
        }
    }
    return originalCreateFileW(fileName, desiredAccess, shareMode, securityAttributes,
                               creationDisposition, flagsAndAttributes, templateFile);
}

DWORD WINAPI HookGetFileAttributesW(LPCWSTR fileName) {
    wchar_t redirected[MAX_PATH];
    if (ResolvePatchFilePath(fileName, redirected)) {
        return originalGetFileAttributesW(redirected);
    }
    return originalGetFileAttributesW(fileName);
}

BOOL WINAPI HookGetFileAttributesExW(LPCWSTR fileName, GET_FILEEX_INFO_LEVELS infoLevelId,
                                     LPVOID fileInformation) {
    wchar_t redirected[MAX_PATH];
    if (ResolvePatchFilePath(fileName, redirected)) {
        return originalGetFileAttributesExW(redirected, infoLevelId, fileInformation);
    }
    return originalGetFileAttributesExW(fileName, infoLevelId, fileInformation);
}

HANDLE WINAPI HookFindFirstFileW(LPCWSTR fileName, LPWIN32_FIND_DATAW findFileData) {
    if (fileName && !wcspbrk(fileName, L"*?")) {
        wchar_t redirected[MAX_PATH];
        if (ResolvePatchFilePath(fileName, redirected)) {
            return originalFindFirstFileW(redirected, findFileData);
        }
    }
    return originalFindFirstFileW(fileName, findFileData);
}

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
    const bool hasInstallKey = ReadInstallKey();

    if (MH_Initialize() != MH_OK) return;

    bool anyHook = false;
    const HMODULE kernel = GetModuleHandleW(L"kernelbase.dll")
                               ? GetModuleHandleW(L"kernelbase.dll")
                               : GetModuleHandleW(L"kernel32.dll");
    if (kernel) {
        if (Hook(kernel, "CreateFileW", HookCreateFileW, originalCreateFileW)) anyHook = true;
        if (Hook(kernel, "GetFileAttributesW", HookGetFileAttributesW, originalGetFileAttributesW)) anyHook = true;
        if (Hook(kernel, "GetFileAttributesExW", HookGetFileAttributesExW, originalGetFileAttributesExW)) anyHook = true;
        if (Hook(kernel, "FindFirstFileW", HookFindFirstFileW, originalFindFirstFileW)) anyHook = true;
    }

    const HMODULE advapi = hasInstallKey ? GetModuleHandleW(L"advapi32.dll") : nullptr;
    if (advapi) {
        if (Hook(advapi, "RegOpenKeyExA", OpenInstallA, openA) &&
            Hook(advapi, "RegOpenKeyExW", OpenInstallW, openW) &&
            Hook(advapi, "RegQueryValueExA", QueryInstallA, queryA) &&
            Hook(advapi, "RegQueryValueExW", QueryInstallW, queryW) &&
            Hook(advapi, "RegCloseKey", CloseInstall, closeKey)) {
            anyHook = true;
        }
    }

    if (!anyHook || MH_ApplyQueued() != MH_OK) {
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


