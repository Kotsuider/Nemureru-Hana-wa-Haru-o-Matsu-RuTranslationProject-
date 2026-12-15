#include <windows.h>
#include <cwchar>
#include <cstring>
#include <memory>
#include <set>
#include <string>
#include <vector>
#if defined(SPRING_GLYPH_TRACE) || defined(SPRING_WIDTH_TRACE)
#include <intrin.h>
#include <cstdio>
#endif

namespace {
wchar_t portableSaveDirectory[MAX_PATH];
void* gameStringConstructor;

__declspec(naked) void BuildPortableSavePath() {
    // The engine passes the destination in EDI and cleans up its own argument.
    // Its string constructor instead expects the destination in EAX and text in EDX.
    __asm {
        mov eax, edi
        lea edx, portableSaveDirectory
        jmp dword ptr [gameStringConstructor]
    }
}
}

void UsePortableSaveDirectory() {
    auto* image = reinterpret_cast<BYTE*>(GetModuleHandleW(nullptr));
    struct SavePathCall {
        DWORD rva;
        BYTE instruction[5];
    };
    constexpr SavePathCall calls[] = {
        {0x660CF, {0xE8, 0x6C, 0xCF, 0x00, 0x00}},
        {0x66920, {0xE8, 0x1B, 0xC7, 0x00, 0x00}},
        {0x66D73, {0xE8, 0xC8, 0xC2, 0x00, 0x00}},
    };
    auto* constructor = image + 0x1040;

    constexpr BYTE constructorStart[] = {0x56, 0x8B, 0xF0, 0x8B, 0xC2, 0x57, 0xC7, 0x46, 0x18};
    if (memcmp(constructor, constructorStart, sizeof(constructorStart)) != 0) {
        return;
    }

    wchar_t path[MAX_PATH];
    const DWORD length = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    if (!length || length >= ARRAYSIZE(path)) return;
    auto* filename = wcsrchr(path, L'\\');
    if (!filename) return;
    *filename = L'\0';
    if (swprintf_s(portableSaveDirectory, L"%ls\\savedata", path) < 0) return;
    if (!CreateDirectoryW(portableSaveDirectory, nullptr) &&
        GetLastError() != ERROR_ALREADY_EXISTS) {
        return;
    }

    gameStringConstructor = constructor;
    for (const auto& site : calls) {
        auto* call = image + site.rva;
        if (memcmp(call, site.instruction, sizeof(site.instruction)) != 0) continue;

        const DWORD displacement = static_cast<DWORD>(
            reinterpret_cast<ULONG_PTR>(&BuildPortableSavePath) -
            reinterpret_cast<ULONG_PTR>(call + sizeof(site.instruction)));
        DWORD protect;
        if (VirtualProtect(call, sizeof(site.instruction), PAGE_EXECUTE_READWRITE, &protect)) {
            memcpy(call + 1, &displacement, sizeof(displacement));
            FlushInstructionCache(GetCurrentProcess(), call, sizeof(site.instruction));
            DWORD ignored;
            VirtualProtect(call, sizeof(site.instruction), protect, &ignored);
        }
    }
}

namespace {
thread_local const void* kernelVersionBlock = nullptr;
thread_local WORD japaneseTranslation[] = {0x0411, 1200};

void FixTokyoNameCheck() {
    // The original function only checks the localized time zone name.
    constexpr DWORD checkRva = 0x65380;
    constexpr BYTE expected[] = {
        0x6A, 0xFF, 0x68, 0x48, 0xF5, 0x73, 0x00, 0x64,
        0xA1, 0x00, 0x00, 0x00, 0x00, 0x50, 0x83, 0xEC
    };
    constexpr BYTE returnTrue[] = {0xB0, 0x01, 0xC3};

    auto* entry = reinterpret_cast<BYTE*>(GetModuleHandleW(nullptr)) + checkRva;
    MEMORY_BASIC_INFORMATION memory{};
    if (!VirtualQuery(entry, &memory, sizeof(memory)) || memory.State != MEM_COMMIT ||
        (memory.Protect & (PAGE_NOACCESS | PAGE_GUARD)) ||
        memcmp(entry, expected, sizeof(expected)) != 0) {
        return;
    }

    DWORD previousProtect;
    if (VirtualProtect(entry, sizeof(returnTrue), PAGE_EXECUTE_READWRITE, &previousProtect)) {
        memcpy(entry, returnTrue, sizeof(returnTrue));
        FlushInstructionCache(GetCurrentProcess(), entry, sizeof(returnTrue));
        DWORD ignored;
        VirtualProtect(entry, sizeof(returnTrue), previousProtect, &ignored);
    }
}
 
} // namespace

namespace {
using EnumFontFamiliesFunction = decltype(&EnumFontFamiliesW);

struct FontNameLess {
    bool operator()(const std::wstring& left, const std::wstring& right) const {
        return _wcsicmp(left.c_str(), right.c_str()) < 0;
    }
};

struct FontEnumeration {
    FONTENUMPROCW callback;
    LPARAM argument;
    std::set<std::wstring, FontNameLess> seen;
};

int CALLBACK ForwardFontFamily(const LOGFONTW* font, const TEXTMETRICW* metrics,
                               DWORD type, LPARAM param) {
    auto& enumeration = *reinterpret_cast<FontEnumeration*>(param);
    if (!(type & TRUETYPE_FONTTYPE) || !enumeration.seen.insert(font->lfFaceName).second) {
        return 1;
    }
    return enumeration.callback(font, metrics, type, enumeration.argument);
}

int WINAPI EnumAllFontFamilies(HDC dc, LPCWSTR family, FONTENUMPROCW callback, LPARAM param) {
    if (family && *family) return EnumFontFamiliesW(dc, family, callback, param);
    LOGFONTW query{};
    query.lfCharSet = DEFAULT_CHARSET;
    FontEnumeration enumeration{callback, param, {}};
    return EnumFontFamiliesExW(dc, &query, ForwardFontFamily,
                               reinterpret_cast<LPARAM>(&enumeration), 0);
}

bool InitializeFontEnumeration() {
    // The font dialog is the engine's only caller of this import.
    constexpr DWORD enumSlotRva = 0x35D0A4;
    auto* image = reinterpret_cast<BYTE*>(GetModuleHandleW(nullptr));
    auto* slot = reinterpret_cast<EnumFontFamiliesFunction*>(image + enumSlotRva);
    if (*slot == &EnumAllFontFamilies) return true;
    const auto gdi = GetModuleHandleW(L"gdi32.dll");
    if (!gdi || *slot != reinterpret_cast<EnumFontFamiliesFunction>(
                             GetProcAddress(gdi, "EnumFontFamiliesW"))) return false;

    DWORD previousProtect;
    if (!VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &previousProtect)) return false;
    InterlockedExchangePointer(reinterpret_cast<PVOID volatile*>(slot),
                               reinterpret_cast<PVOID>(&EnumAllFontFamilies));
    DWORD ignored;
    VirtualProtect(slot, sizeof(*slot), previousProtect, &ignored);
    return true;
}

using CreateFontFunction = decltype(&CreateFontW);
using CreateFontIndirectFunction = decltype(&CreateFontIndirectW);
CreateFontFunction originalCreateFont;
CreateFontIndirectFunction originalCreateFontIndirect;
wchar_t configuredFace[LF_FACESIZE];
int configuredCharset = -1;

int CALLBACK DetectFontCharset(const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM param) {
    *reinterpret_cast<bool*>(param) = true;
    return 0;
}

bool SupportsShiftJis(const wchar_t* face) {
    if (!face || !*face) return true;
    struct CacheEntry {
        wchar_t face[LF_FACESIZE];
        bool supported;
        bool used;
    };
    static CacheEntry cache[16]{};
    static unsigned next = 0;
    for (const auto& entry : cache) {
        if (entry.used && _wcsicmp(entry.face, face) == 0) return entry.supported;
    }

    bool found = false;
    const HDC dc = CreateCompatibleDC(nullptr);
    if (dc) {
        LOGFONTW query{};
        query.lfCharSet = SHIFTJIS_CHARSET;
        wcsncpy_s(query.lfFaceName, face, _TRUNCATE);
        EnumFontFamiliesExW(dc, &query, DetectFontCharset, reinterpret_cast<LPARAM>(&found), 0);
        DeleteDC(dc);
    } else {
        found = true;
    }

    auto& slot = cache[next++ % ARRAYSIZE(cache)];
    wcsncpy_s(slot.face, face, _TRUNCATE);
    slot.supported = found;
    slot.used = true;
    return found;
}

BYTE ResolveCharset(const wchar_t* face, BYTE requested) {
    if (configuredCharset >= 0) return static_cast<BYTE>(configuredCharset);
    if (requested == SHIFTJIS_CHARSET && face && *face && !SupportsShiftJis(face)) {
        return DEFAULT_CHARSET;
    }
    return requested;
}

HFONT WINAPI CreateConfiguredFont(int height, int width, int escapement, int orientation,
                                  int weight, DWORD italic, DWORD underline, DWORD strikeout,
                                  DWORD charset, DWORD outPrecision, DWORD clipPrecision,
                                  DWORD quality, DWORD pitch, LPCWSTR face) {
    const wchar_t* targetFace = configuredFace[0] ? configuredFace : face;
    const BYTE targetCharset = ResolveCharset(targetFace, static_cast<BYTE>(charset));
    return originalCreateFont(height, width, escapement, orientation, weight, italic, underline,
                              strikeout, targetCharset,
                              outPrecision, clipPrecision, quality, pitch,
                              targetFace);
}

HFONT WINAPI CreateConfiguredFontIndirect(const LOGFONTW* lplf) {
    if (!lplf) return originalCreateFontIndirect(lplf);
    LOGFONTW font = *lplf;
    if (configuredFace[0]) {
        wcsncpy_s(font.lfFaceName, configuredFace, _TRUNCATE);
    }
    font.lfCharSet = ResolveCharset(font.lfFaceName, font.lfCharSet);
    return originalCreateFontIndirect(&font);
}

bool InitializeFontOverride() {
    wchar_t path[MAX_PATH];
    const DWORD length = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    if (!length || length >= ARRAYSIZE(path)) return false;
    auto* filename = wcsrchr(path, L'\\');
    if (!filename) return false;
    ++filename;
    const auto capacity = ARRAYSIZE(path) - (filename - path);
    if (wcscpy_s(filename, capacity, L"fontfix.ini") == 0) {
        GetPrivateProfileStringW(L"FontFix", L"FontName", L"", configuredFace, ARRAYSIZE(configuredFace), path);
        configuredCharset = static_cast<int>(GetPrivateProfileIntW(L"FontFix", L"CharSet", -1, path));
        if (configuredCharset < 0 || configuredCharset > 255) configuredCharset = -1;
    }

    auto* image = reinterpret_cast<BYTE*>(GetModuleHandleW(nullptr));
    const auto gdi = GetModuleHandleW(L"gdi32.dll");
    if (!gdi) return false;

    if (configuredFace[0] && !wcspbrk(configuredFace, L"\\/:") &&
        swprintf_s(filename, capacity, L"%ls.ttf", configuredFace) >= 0 &&
        GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) {
        AddFontResourceExW(path, FR_PRIVATE, nullptr);
    }

    auto* slotCreateFont = reinterpret_cast<CreateFontFunction*>(image + 0x35D08C);
    const auto sysCreateFont = reinterpret_cast<CreateFontFunction>(GetProcAddress(gdi, "CreateFontW"));
    if (sysCreateFont && *slotCreateFont == sysCreateFont) {
        DWORD previousProtect;
        if (VirtualProtect(slotCreateFont, sizeof(*slotCreateFont), PAGE_READWRITE, &previousProtect)) {
            originalCreateFont = *slotCreateFont;
            InterlockedExchangePointer(reinterpret_cast<PVOID volatile*>(slotCreateFont),
                                       reinterpret_cast<PVOID>(&CreateConfiguredFont));
            DWORD ignored;
            VirtualProtect(slotCreateFont, sizeof(*slotCreateFont), previousProtect, &ignored);
        }
    }

    auto* slotCreateFontIndirect = reinterpret_cast<CreateFontIndirectFunction*>(image + 0x35D0A8);
    const auto sysCreateFontIndirect = reinterpret_cast<CreateFontIndirectFunction>(GetProcAddress(gdi, "CreateFontIndirectW"));
    if (sysCreateFontIndirect && *slotCreateFontIndirect == sysCreateFontIndirect) {
        DWORD previousProtect;
        if (VirtualProtect(slotCreateFontIndirect, sizeof(*slotCreateFontIndirect), PAGE_READWRITE, &previousProtect)) {
            originalCreateFontIndirect = *slotCreateFontIndirect;
            InterlockedExchangePointer(reinterpret_cast<PVOID volatile*>(slotCreateFontIndirect),
                                       reinterpret_cast<PVOID>(&CreateConfiguredFontIndirect));
            DWORD ignored;
            VirtualProtect(slotCreateFontIndirect, sizeof(*slotCreateFontIndirect), previousProtect, &ignored);
        }
    }

    return (*slotCreateFont == &CreateConfiguredFont || !sysCreateFont) &&
           (*slotCreateFontIndirect == &CreateConfiguredFontIndirect || !sysCreateFontIndirect);
}
}

static bool AllowAdditionalFontCharsets() {
    // EnumFontFamiliesW's callback skips faces whose lfCharSet is not SHIFTJIS_CHARSET.
    constexpr DWORD filterRva = 0x170865;
    constexpr BYTE expected[] = {0x80, 0x78, 0x17, 0x80, 0x0F, 0x85, 0xC4, 0x00, 0x00, 0x00};
    constexpr BYTE fallThrough[] = {0x90, 0x90, 0x90, 0x90, 0x90, 0x90};

    auto* filter = reinterpret_cast<BYTE*>(GetModuleHandleW(nullptr)) + filterRva;
    MEMORY_BASIC_INFORMATION memory{};
    if (!VirtualQuery(filter, &memory, sizeof(memory)) || memory.State != MEM_COMMIT ||
        (memory.Protect & (PAGE_NOACCESS | PAGE_GUARD)) ||
        memcmp(filter, expected, sizeof(expected)) != 0) {
        return false;
    }

    auto* branch = filter + 4;
    DWORD previousProtect;
    if (VirtualProtect(branch, sizeof(fallThrough), PAGE_EXECUTE_READWRITE, &previousProtect)) {
        memcpy(branch, fallThrough, sizeof(fallThrough));
        FlushInstructionCache(GetCurrentProcess(), branch, sizeof(fallThrough));
        DWORD ignored;
        VirtualProtect(branch, sizeof(fallThrough), previousProtect, &ignored);
        return true;
    }
    return false;
}

#if defined(SPRING_GLYPH_TRACE) || defined(SPRING_WIDTH_TRACE)
using GlyphOutlineFunction = decltype(&GetGlyphOutlineW);
GlyphOutlineFunction originalGlyphOutline;
volatile LONG tracedGlyphs;
wchar_t glyphTracePath[MAX_PATH];

DWORD WINAPI TraceGlyphOutline(HDC dc, UINT code, UINT format, LPGLYPHMETRICS metrics,
                               DWORD length, LPVOID buffer, const MAT2* transform) {
    const DWORD result = originalGlyphOutline(dc, code, format, metrics, length, buffer, transform);
    const DWORD error = GetLastError();
#ifdef SPRING_WIDTH_TRACE
    if (code >= 0x0400 && code <= 0x052F && !(format & GGO_GLYPH_INDEX) &&
        result != GDI_ERROR && metrics) {
        const auto game = reinterpret_cast<ULONG_PTR>(GetModuleHandleW(nullptr));
        const auto* stack = static_cast<const ULONG_PTR*>(_AddressOfReturnAddress());
        const auto* stackBase = reinterpret_cast<const ULONG_PTR*>(__readfsdword(4));
        static DWORD seenStacks[32];
        static LONG seenCount = 0;
        DWORD sig = static_cast<DWORD>(stack[0]);
        for (size_t i = 0; i < 1536 && stack + i < stackBase; ++i) {
            const DWORD addr = static_cast<DWORD>(stack[i]);
            if ((addr >= game + 0xA8000 && addr < game + 0xB0000) ||
                (addr >= game + 0xDC000 && addr < game + 0xF1000) ||
                (addr >= game + 0x13F000 && addr < game + 0x158000)) {
                sig ^= addr * 2654435761u;
            }
        }
        bool known = false;
        for (LONG i = 0; i < seenCount && i < 32; ++i) {
            if (seenStacks[i] == sig) { known = true; break; }
        }
        if (!known && seenCount < 32) {
            seenStacks[seenCount++] = sig;
            char row[2048];
            int used = sprintf_s(row, "U+%04X format=%u advance=%d bitmap=%u caller=%08lX\r\n",
                                 code, format, metrics->gmCellIncX, metrics->gmBlackBoxX,
                                 static_cast<unsigned long>(stack[0]));
            for (size_t i = 0; i < 1536 && stack + i < stackBase; ++i) {
                const DWORD addr = static_cast<DWORD>(stack[i]);
                if (((addr >= game + 0xA8000 && addr < game + 0xB0000) ||
                     (addr >= game + 0xDC000 && addr < game + 0xF1000) ||
                     (addr >= game + 0x13F000 && addr < game + 0x158000)) &&
                    used < static_cast<int>(sizeof(row)) - 48) {
                    used += sprintf_s(row + used, sizeof(row) - used, "  +%03X %08lX\r\n",
                                      static_cast<unsigned>(i * sizeof(*stack)),
                                      static_cast<unsigned long>(addr));
                }
            }
            const HANDLE file = CreateFileW(glyphTracePath, FILE_APPEND_DATA,
                                            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file != INVALID_HANDLE_VALUE) {
                DWORD written;
                WriteFile(file, row, static_cast<DWORD>(used), &written, nullptr);
                CloseHandle(file);
            }
        }
    }
#else
    if (code >= 0x0400 && code <= 0x052F && !(format & GGO_GLYPH_INDEX) &&
        result != GDI_ERROR && metrics && InterlockedIncrement(&tracedGlyphs) <= 64) {
        const auto game = reinterpret_cast<ULONG_PTR>(GetModuleHandleW(nullptr));
        const auto* stack = static_cast<const ULONG_PTR*>(_AddressOfReturnAddress());
        const auto* stackBase = reinterpret_cast<const ULONG_PTR*>(__readfsdword(4));
        char row[4096];
        int used = sprintf_s(row, "U+%04X format=%u advance=%d bitmap=%u caller=%08lX\r\n",
                             code, format, metrics->gmCellIncX, metrics->gmBlackBoxX,
                             static_cast<unsigned long>(stack[0]));
        for (size_t i = 0; i < 1536 && stack + i < stackBase; ++i) {
            if (stack[i] >= game + 0x1000 && stack[i] < game + 0x35D000 && used < sizeof(row) - 48) {
                used += sprintf_s(row + used, sizeof(row) - used, "  +%03X %08lX\r\n",
                                  static_cast<unsigned>(i * sizeof(*stack)),
                                  static_cast<unsigned long>(stack[i]));
            }
        }
        const HANDLE file = CreateFileW(glyphTracePath, FILE_APPEND_DATA,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            DWORD written;
            WriteFile(file, row, static_cast<DWORD>(used), &written, nullptr);
            CloseHandle(file);
        }
    }
#endif
    SetLastError(error);
    return result;
}

bool InitializeGlyphTrace() {
    auto* image = reinterpret_cast<BYTE*>(GetModuleHandleW(nullptr));
    auto* slot = reinterpret_cast<GlyphOutlineFunction*>(image + 0x35D0F0);
    if (*slot == &TraceGlyphOutline) return true;
    const auto gdi = GetModuleHandleW(L"gdi32.dll");
    const auto glyphOutline = gdi ?
        reinterpret_cast<GlyphOutlineFunction>(GetProcAddress(gdi, "GetGlyphOutlineW")) : nullptr;
    if (!glyphOutline || *slot != glyphOutline) return false;

    const DWORD length = GetModuleFileNameW(nullptr, glyphTracePath, ARRAYSIZE(glyphTracePath));
    if (!length || length >= ARRAYSIZE(glyphTracePath)) return false;
    auto* filename = wcsrchr(glyphTracePath, L'\\');
    if (!filename || wcscpy_s(filename + 1, ARRAYSIZE(glyphTracePath) - (filename + 1 - glyphTracePath),
                              L"siglus-width-trace.log")) return false;
    DeleteFileW(glyphTracePath);
    DWORD protection;
    if (!VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &protection)) return false;
    originalGlyphOutline = glyphOutline;
    InterlockedExchangePointer(reinterpret_cast<PVOID volatile*>(slot),
                               reinterpret_cast<PVOID>(&TraceGlyphOutline));
    DWORD ignored;
    VirtualProtect(slot, sizeof(*slot), protection, &ignored);
    return true;
}
#endif

namespace {
BYTE* dialogueWidthTable;
BYTE* dialogueWidthResume;
BYTE* dialogueImage;

struct DialogueFontWidths {
    LOGFONTW font{};
    int cyrillic[0x51]{};
    int guillemetLeft{};
    int guillemetRight{};
    int enDash{};
    int emDash{};
    int ellipsis{};
    bool valid{};
};

bool IsMeasuredCharacter(UINT code) {
    return code == 0x401 || code == 0x451 || (code >= 0x410 && code <= 0x44F) ||
           code == 0x00AB || code == 0x00BB ||
           code == 0x2013 || code == 0x2014 || code == 0x2026;
}

int GetCachedWidth(const DialogueFontWidths& entry, UINT code) {
    if (code == 0x00AB) return entry.guillemetLeft;
    if (code == 0x00BB) return entry.guillemetRight;
    if (code == 0x2013) return entry.enDash;
    if (code == 0x2014) return entry.emDash;
    if (code == 0x2026) return entry.ellipsis;
    return entry.cyrillic[code - 0x401];
}

bool ResolveDialogueLogFont(int cellWidth, LOGFONTW& font) {
    // The font renderer reads the selected face from the same settings object.
    const auto* settings = *reinterpret_cast<const BYTE**>(dialogueImage + 0x3F73B0);
    const auto* renderer = *reinterpret_cast<const BYTE**>(dialogueImage + 0x3F7390);
    if (!settings || !renderer) return false;
    const auto* selection = settings + 0x84;
    const DWORD capacity = *reinterpret_cast<const DWORD*>(selection + 0x18);
    const auto* face = capacity < 8 ? reinterpret_cast<const wchar_t*>(selection + 4)
                                    : *reinterpret_cast<const wchar_t* const*>(selection + 4);
    if (!face || !*face) return false;
    font = *reinterpret_cast<const LOGFONTW*>(renderer + 0x0C);
    font.lfHeight = -cellWidth;
    if (wcsncpy_s(font.lfFaceName, configuredFace[0] ? configuredFace : face, _TRUNCATE)) {
        return false;
    }
    font.lfCharSet = ResolveCharset(font.lfFaceName, font.lfCharSet);
    return true;
}

int __cdecl MeasureDialogueCharacter(UINT code, int cellWidth) {
    const int fallback = dialogueWidthTable[code] == 1 ? cellWidth / 2 : cellWidth;
    if (cellWidth <= 0 || cellWidth > 512 || !IsMeasuredCharacter(code)) {
        return fallback;
    }

    LOGFONTW font{};
    if (!ResolveDialogueLogFont(cellWidth, font)) return cellWidth / 2;

    // Layout runs on the game's UI thread. Cache metrics by face, style and size.
    static DialogueFontWidths cache[8];
    static unsigned next;
    for (const auto& entry : cache) {
        if (entry.valid && memcmp(&entry.font, &font, sizeof(font)) == 0) {
            const int advance = GetCachedWidth(entry, code);
            return advance > 0 ? advance : cellWidth / 2;
        }
    }

    const HFONT measureFont = CreateFontIndirectW(&font);
    if (!measureFont) return cellWidth / 2;
    const HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) {
        DeleteObject(measureFont);
        return cellWidth / 2;
    }
    const HGDIOBJ oldFont = SelectObject(dc, measureFont);
    auto& entry = cache[next++ % ARRAYSIZE(cache)];
    entry.font = font;
    entry.valid = oldFont != nullptr && oldFont != HGDI_ERROR;
    if (entry.valid) {
        for (UINT c = 0x401; c <= 0x451; ++c) {
            const wchar_t letter = static_cast<wchar_t>(c);
            SIZE extent{};
            entry.cyrillic[c - 0x401] =
                GetTextExtentPoint32W(dc, &letter, 1, &extent) ? extent.cx : 0;
        }
        const wchar_t gl = L'\u00AB';
        const wchar_t gr = L'\u00BB';
        const wchar_t nd = L'\u2013';
        const wchar_t md = L'\u2014';
        const wchar_t el = L'\u2026';
        SIZE extent{};
        entry.guillemetLeft = GetTextExtentPoint32W(dc, &gl, 1, &extent) ? extent.cx : 0;
        entry.guillemetRight = GetTextExtentPoint32W(dc, &gr, 1, &extent) ? extent.cx : 0;
        entry.enDash = GetTextExtentPoint32W(dc, &nd, 1, &extent) ? extent.cx : 0;
        entry.emDash = GetTextExtentPoint32W(dc, &md, 1, &extent) ? extent.cx : 0;
        entry.ellipsis = GetTextExtentPoint32W(dc, &el, 1, &extent) ? extent.cx : 0;
        SelectObject(dc, oldFont);
    }
    DeleteDC(dc);
    DeleteObject(measureFont);
    const int advance = entry.valid ? GetCachedWidth(entry, code) : 0;
    return advance > 0 ? advance : cellWidth / 2;
}

int __cdecl MeasureCharacterWithSpace(UINT code, int cellWidth, int space) {
    if (cellWidth <= 0 || cellWidth > 512 || !IsMeasuredCharacter(code)) {
        const int total = cellWidth + space;
        return dialogueWidthTable[code] == 1 ? total / 2 : total;
    }
    return MeasureDialogueCharacter(code, cellWidth) + space / 2;
}

int __cdecl MeasureWidth4EFA47(UINT code, int cellWidth, int space, int* halfCount) {
    if (cellWidth <= 0 || cellWidth > 512 || !IsMeasuredCharacter(code)) {
        if (dialogueWidthTable[code] == 1) {
            *halfCount += 1;
            return (cellWidth + 1) / 2 + space;
        }
        *halfCount += 2;
        return cellWidth + space;
    }
    *halfCount += 1;
    return MeasureDialogueCharacter(code, cellWidth) + space;
}

int __cdecl AdjustNameY(int baseY, int cellWidth) {
    if (cellWidth <= 0 || cellWidth > 512) return baseY;
    LOGFONTW font{};
    if (!ResolveDialogueLogFont(cellWidth, font)) return baseY;

    struct NameYCacheEntry {
        LOGFONTW font{};
        int shift = 0;
        bool valid = false;
    };
    static NameYCacheEntry cache[8];
    static unsigned next;
    for (const auto& entry : cache) {
        if (entry.valid && memcmp(&entry.font, &font, sizeof(font)) == 0) {
            return baseY + entry.shift;
        }
    }

    const HFONT measureFont = CreateFontIndirectW(&font);
    if (!measureFont) return baseY;
    const HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) {
        DeleteObject(measureFont);
        return baseY;
    }
    const HGDIOBJ oldFont = SelectObject(dc, measureFont);
    auto& entry = cache[next++ % ARRAYSIZE(cache)];
    entry.font = font;
    entry.shift = 0;
    entry.valid = oldFont != nullptr && oldFont != HGDI_ERROR;
    if (entry.valid) {
        TEXTMETRICW tm{};
        if (GetTextMetricsW(dc, &tm)) {
            GLYPHMETRICS gmCap{};
            MAT2 identity{};
            identity.eM11.value = 1;
            identity.eM22.value = 1;
            int capTop = tm.tmInternalLeading;
            int capHeight = tm.tmAscent - tm.tmInternalLeading;
            if (GetGlyphOutlineW(dc, L'\u041F', GGO_METRICS, &gmCap, 0, nullptr, &identity) != GDI_ERROR ||
                GetGlyphOutlineW(dc, L'H', GGO_METRICS, &gmCap, 0, nullptr, &identity) != GDI_ERROR) {
                capTop = tm.tmAscent - gmCap.gmptGlyphOrigin.y;
                capHeight = static_cast<int>(gmCap.gmBlackBoxY);
            }
            // Center the capital-letter box inside the nameplate interior (~14 px below baseY).
            const int capCenter2x = capTop * 2 + capHeight;
            const int targetCenter2x = (cellWidth * 7) / 6;
            int shift = (targetCenter2x - capCenter2x) / 2;
            if (shift < -8) shift = -8;
            if (shift > 8) shift = 8;
            entry.shift = shift;
        }
        SelectObject(dc, oldFont);
    }
    DeleteDC(dc);
    DeleteObject(measureFont);
    return baseY + entry.shift;
}

BYTE* nameY4E0695Resume;
BYTE* width4A91B2Resume;
BYTE* width4E06D5Resume;
BYTE* width4E2941Resume;
BYTE* width4EFA47Resume;
BYTE* width540026Resume;

__declspec(naked) void MeasureDialogueWidth() {
    __asm {
        pushfd
        pushad
        push dword ptr [ebp + 54h]
        push ecx
        call MeasureDialogueCharacter
        add esp, 8
        mov [esp + 4], eax
        popad
        popfd
        jmp dword ptr [dialogueWidthResume]
    }
}

__declspec(naked) void MeasureWidth_4A91B2() {
    __asm {
        pushfd
        pushad
        push dword ptr [esp + 2ACh]
        push edi
        push ecx
        call MeasureCharacterWithSpace
        add esp, 12
        mov [esp + 1Ch], eax
        popad
        popfd
        jmp dword ptr [width4A91B2Resume]
    }
}

__declspec(naked) void AdjustNameY_4E0695() {
    __asm {
        mov [esp + 24h], eax
        pushfd
        pushad
        push dword ptr [ebp + 30h]
        push dword ptr [ebp + 2Ch]
        call AdjustNameY
        add esp, 8
        mov [esp + 18h], eax
        popad
        popfd
        jmp dword ptr [nameY4E0695Resume]
    }
}

__declspec(naked) void MeasureWidth_4E06D5() {
    __asm {
        pushfd
        pushad
        push dword ptr [ebp + 34h]
        push dword ptr [ebp + 30h]
        push ecx
        call MeasureCharacterWithSpace
        add esp, 12
        add dword ptr [ebp + 28h], eax
        popad
        popfd
        jmp dword ptr [width4E06D5Resume]
    }
}

__declspec(naked) void MeasureWidth_4E2941() {
    __asm {
        pushfd
        pushad
        push dword ptr [esp + 290h]
        push edx
        call MeasureDialogueCharacter
        add esp, 8
        mov [esp + 1Ch], eax
        popad
        popfd
        jmp dword ptr [width4E2941Resume]
    }
}

__declspec(naked) void MeasureWidth_4EFA47() {
    __asm {
        pushfd
        pushad
        lea eax, [esp + 40h]
        push eax
        push dword ptr [ebx + 90h]
        push esi
        push edx
        call MeasureWidth4EFA47
        add esp, 16
        mov [esp + 1Ch], eax
        popad
        popfd
        jmp dword ptr [width4EFA47Resume]
    }
}

__declspec(naked) void MeasureWidth_540026() {
    __asm {
        pushfd
        pushad
        mov ecx, [esp + 0ECh]
        push dword ptr [ecx + 28h]
        push eax
        call MeasureDialogueCharacter
        add esp, 8
        mov [esp + 1Ch], eax
        popad
        popfd
        jmp dword ptr [width540026Resume]
    }
}

bool PatchJumpSite(BYTE* site, const BYTE* expected, size_t expectedSize, void* target) {
    MEMORY_BASIC_INFORMATION memory{};
    if (!VirtualQuery(site, &memory, sizeof(memory)) || memory.State != MEM_COMMIT ||
        (memory.Protect & (PAGE_NOACCESS | PAGE_GUARD)) ||
        memcmp(site, expected, expectedSize) != 0) return false;

    BYTE jump[16]{};
    if (expectedSize < 5 || expectedSize > sizeof(jump)) return false;
    jump[0] = 0xE9;
    const DWORD relative = reinterpret_cast<DWORD>(target) -
                           reinterpret_cast<DWORD>(site + 5);
    memcpy(jump + 1, &relative, sizeof(relative));
    for (size_t i = 5; i < expectedSize; ++i) jump[i] = 0x90;

    DWORD previousProtect;
    if (!VirtualProtect(site, expectedSize, PAGE_EXECUTE_READWRITE, &previousProtect)) return false;
    memcpy(site, jump, expectedSize);
    FlushInstructionCache(GetCurrentProcess(), site, expectedSize);
    DWORD ignored;
    VirtualProtect(site, expectedSize, previousProtect, &ignored);
    return true;
}

bool InitializeDialogueWidth() {
    // At this branch ECX is the UTF-16 code unit. The engine normally puts
    // either a half or a full cell in ESI. It then uses that register both
    // for the right-edge test and to move the pen after writing the glyph.
    auto* image = reinterpret_cast<BYTE*>(GetModuleHandleW(nullptr));
    constexpr BYTE expectedMain[] = {0x80, 0xB9, 0x78, 0x7F, 0xB1, 0x00, 0x01};
    dialogueImage = image;
    dialogueWidthTable = image + 0x717F78;
    dialogueWidthResume = image + 0xDEDA4;
    if (!PatchJumpSite(image + 0xDED8C, expectedMain, sizeof(expectedMain), &MeasureDialogueWidth)) {
        return false;
    }

    constexpr BYTE expected4A91B2[] = {0x80, 0xB9, 0x78, 0x7F, 0xB1, 0x00, 0x01};
    width4A91B2Resume = image + 0xA91D5;
    PatchJumpSite(image + 0xA91B2, expected4A91B2, sizeof(expected4A91B2), &MeasureWidth_4A91B2);

    constexpr BYTE expected4E06D5[] = {0x80, 0xB9, 0x78, 0x7F, 0xB1, 0x00, 0x01};
    width4E06D5Resume = image + 0xE06F7;
    PatchJumpSite(image + 0xE06D5, expected4E06D5, sizeof(expected4E06D5), &MeasureWidth_4E06D5);

    constexpr BYTE expected4E0695[] = {0x8B, 0x4D, 0x2C, 0x89, 0x44, 0x24, 0x24};
    nameY4E0695Resume = image + 0xE069C;
    PatchJumpSite(image + 0xE0695, expected4E0695, sizeof(expected4E0695), &AdjustNameY_4E0695);

    constexpr BYTE expected4E2941[] = {0x80, 0xBA, 0x78, 0x7F, 0xB1, 0x00, 0x01};
    width4E2941Resume = image + 0xE295F;
    PatchJumpSite(image + 0xE2941, expected4E2941, sizeof(expected4E2941), &MeasureWidth_4E2941);

    constexpr BYTE expected4EFA47[] = {0x80, 0xBA, 0x78, 0x7F, 0xB1, 0x00, 0x01};
    width4EFA47Resume = image + 0xEFA72;
    PatchJumpSite(image + 0xEFA47, expected4EFA47, sizeof(expected4EFA47), &MeasureWidth_4EFA47);

    constexpr BYTE expected540027[] = {0x80, 0xB8, 0x78, 0x7F, 0xB1, 0x00, 0x02};
    width540026Resume = image + 0x14004B;
    PatchJumpSite(image + 0x140027, expected540027, sizeof(expected540027), &MeasureWidth_540026);

    return true;
}

void* sceneDataResume = nullptr;
std::vector<std::unique_ptr<BYTE[]>> patchedSceneBuffers;

const BYTE* __fastcall ResolveSceneDataImpl(const BYTE* lexer, DWORD sceneIndex) {
    const auto* dataIndex = *reinterpret_cast<const DWORD* const*>(lexer + 0x38);
    const auto* dataBase = *reinterpret_cast<const BYTE* const*>(lexer + 0x3C);
    const BYTE* original = dataBase + dataIndex[sceneIndex * 2];

    const auto* nameIndex = *reinterpret_cast<const DWORD* const*>(lexer + 0x30);
    const auto* nameBase = *reinterpret_cast<const wchar_t* const*>(lexer + 0x34);
    if (!nameIndex || !nameBase) return original;

    const DWORD nameOffset = nameIndex[sceneIndex * 2];
    const DWORD nameLen = nameIndex[sceneIndex * 2 + 1];
    if (nameLen == 0 || nameLen > 128) return original;

    wchar_t sceneName[132];
    memcpy(sceneName, nameBase + nameOffset, nameLen * sizeof(wchar_t));
    sceneName[nameLen] = L'\0';

    wchar_t gameDir[MAX_PATH];
    const DWORD dirLen = GetModuleFileNameW(nullptr, gameDir, ARRAYSIZE(gameDir));
    if (!dirLen || dirLen >= ARRAYSIZE(gameDir)) return original;
    auto* slash = wcsrchr(gameDir, L'\\');
    if (!slash) return original;
    *slash = L'\0';

    wchar_t candidates[2][MAX_PATH];
    swprintf_s(candidates[0], L"%ls\\patch\\%ls.dat", gameDir, sceneName);
    swprintf_s(candidates[1], L"%ls\\patch\\scene\\%ls.dat", gameDir, sceneName);

    for (const auto& candidate : candidates) {
        const HANDLE file = CreateFileW(candidate, GENERIC_READ, FILE_SHARE_READ, nullptr,
                                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) continue;

        LARGE_INTEGER fileSize{};
        const bool okSize = GetFileSizeEx(file, &fileSize) &&
                            fileSize.QuadPart >= 0x84 &&
                            fileSize.QuadPart <= 64 * 1024 * 1024;
        if (!okSize) {
            CloseHandle(file);
            continue;
        }

        const DWORD size = static_cast<DWORD>(fileSize.QuadPart);
        auto buffer = std::make_unique<BYTE[]>(size);
        DWORD bytesRead = 0;
        const bool okRead = ReadFile(file, buffer.get(), size, &bytesRead, nullptr) &&
                            bytesRead == size;
        CloseHandle(file);
        if (!okRead) continue;

        DWORD headerSize = 0;
        memcpy(&headerSize, buffer.get(), sizeof(headerSize));
        if (headerSize < 0x84 || headerSize > size) continue;

        const BYTE* ptr = buffer.get();
        patchedSceneBuffers.push_back(std::move(buffer));
        return ptr;
    }

    return original;
}

__declspec(naked) void HookSceneData() {
    __asm {
        push eax
        push ecx
        push edx
        mov ecx, eax
        mov edx, ebp
        call ResolveSceneDataImpl
        mov esi, eax
        pop edx
        pop ecx
        pop eax
        jmp dword ptr [sceneDataResume]
    }
}

bool InitializeScenePatchHook() {
    static bool installed = false;
    if (installed) return true;
    auto* image = reinterpret_cast<BYTE*>(GetModuleHandleW(nullptr));
    constexpr BYTE expected[] = {0x8B, 0x48, 0x38, 0x8B, 0x34, 0xE9, 0x03, 0x70, 0x3C};
    sceneDataResume = image + 0x2C8C9;
    if (PatchJumpSite(image + 0x2C8C0, expected, sizeof(expected), &HookSceneData)) {
        installed = true;
        return true;
    }
    return false;
}
}

void RelaunchWithGameLocale();

DWORD WINAPI InitializeGameCompatibility(LPVOID) {
    RelaunchWithGameLocale();
    bool fontListPatched = false;
    bool dialogueWidthPatched = false;
    bool scenePatchInstalled = false;
    for (unsigned attempt = 0; attempt < 400; ++attempt) {
        if (!fontListPatched) fontListPatched = AllowAdditionalFontCharsets();
#if defined(SPRING_GLYPH_TRACE) || defined(SPRING_WIDTH_TRACE)
        const bool traceReady = InitializeGlyphTrace();
#else
        constexpr bool traceReady = true;
#endif
        if (!dialogueWidthPatched) dialogueWidthPatched = InitializeDialogueWidth();
        if (!scenePatchInstalled) scenePatchInstalled = InitializeScenePatchHook();
        if (fontListPatched && InitializeFontEnumeration() && InitializeFontOverride() &&
            traceReady && dialogueWidthPatched && scenePatchInstalled) return 0;
        Sleep(25);
    }
    return 0;
}

namespace {
bool IsSystemKernel(const wchar_t* path) {
    wchar_t systemKernel[MAX_PATH];
    const UINT length = GetSystemDirectoryW(systemKernel, ARRAYSIZE(systemKernel));
    constexpr wchar_t suffix[] = L"\\kernel32.dll";
    if (!path || !length || length + ARRAYSIZE(suffix) > ARRAYSIZE(systemKernel)) {
        return false;
    }
    wcscpy_s(systemKernel + length, ARRAYSIZE(systemKernel) - length, suffix);
    return _wcsicmp(path, systemKernel) == 0;
}
}

extern "C" BOOL WINAPI GameVersionInfo(LPCWSTR path, DWORD handle, DWORD length, LPVOID data) {
    using Function = decltype(&GetFileVersionInfoW);
    static const auto original = reinterpret_cast<Function>(
        GetProcAddress(GetModuleHandleW(L"kernelbase.dll"), "GetFileVersionInfoW"));
    const BOOL success = original(path, handle, length, data);
    kernelVersionBlock = success && IsSystemKernel(path) ? data : nullptr;
    return success;
}

extern "C" BOOL WINAPI GameQueryValue(LPCVOID block, LPCWSTR query, LPVOID* data, PUINT length) {
    using Function = decltype(&VerQueryValueW);
    static const auto original = reinterpret_cast<Function>(
        GetProcAddress(GetModuleHandleW(L"kernelbase.dll"), "VerQueryValueW"));
    const BOOL success = original(block, query, data, length);
    if (success && block == kernelVersionBlock &&
        _wcsicmp(query, L"\\VarFileInfo\\Translation") == 0) {
        FixTokyoNameCheck();

        UsePortableSaveDirectory();
        InitializeScenePatchHook();
        *data = japaneseTranslation;
        *length = sizeof(japaneseTranslation);
    }
    return success;
}

extern "C" DWORD WINAPI GameVersionSize(LPCWSTR path, LPDWORD handle) {
    using Function = decltype(&GetFileVersionInfoSizeW);
    static const auto original = reinterpret_cast<Function>(
        GetProcAddress(GetModuleHandleW(L"kernelbase.dll"), "GetFileVersionInfoSizeW"));
    return original(path, handle);
}

extern "C" BOOL WINAPI GameQueryValueA(LPCVOID block, LPCSTR query, LPVOID* data, PUINT length) {
    using Function = decltype(&VerQueryValueA);
    static const auto original = reinterpret_cast<Function>(
        GetProcAddress(GetModuleHandleW(L"kernelbase.dll"), "VerQueryValueA"));
    return original(block, query, data, length);
}

#pragma comment(linker, "/export:GetFileVersionInfoA=KERNELBASE.GetFileVersionInfoA")
#pragma comment(linker, "/export:GetFileVersionInfoByHandle=KERNELBASE.GetFileVersionInfoByHandle")
#pragma comment(linker, "/export:GetFileVersionInfoExA=KERNELBASE.GetFileVersionInfoExA")
#pragma comment(linker, "/export:GetFileVersionInfoExW=KERNELBASE.GetFileVersionInfoExW")
#pragma comment(linker, "/export:GetFileVersionInfoSizeA=KERNELBASE.GetFileVersionInfoSizeA")
#pragma comment(linker, "/export:GetFileVersionInfoSizeExA=KERNELBASE.GetFileVersionInfoSizeExA")
#pragma comment(linker, "/export:GetFileVersionInfoSizeExW=KERNELBASE.GetFileVersionInfoSizeExW")
#pragma comment(linker, "/export:VerFindFileA=KERNELBASE.VerFindFileA")
#pragma comment(linker, "/export:VerFindFileW=KERNELBASE.VerFindFileW")
#pragma comment(linker, "/export:VerLanguageNameA=KERNEL32.VerLanguageNameA")
#pragma comment(linker, "/export:VerLanguageNameW=KERNEL32.VerLanguageNameW")


