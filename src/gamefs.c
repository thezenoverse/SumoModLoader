// Loose mod files over the game's .toc packages, at run time.
//
// The game's file system is a list of devices searched from the last registered to the first:
// the three packages (data/gameassets.toc, data/frontend.toc, data/gamedata.toc) come after the
// loose-file device, so a file inside a package always wins over a loose copy. That is why
// unpacking the game means removing the .toc files.
//
// Every package lookup goes through one function (0x8F4F60, thiscall(package, path, 0, 0) where
// path is the game's string object {char* text; ...; +0x0C length},
// returning the package's entry or NULL; entry +4 bit 0 = folder). Files a mod provides are
// reported as missing there, so the game falls through to the loose-file device, which lists
// the mod files (vfs.c) and opens them through the redirected CreateFileA (hooks.c). Folders are
// left alone. Nothing on disk is changed.
#include "loader.h"

#define ADDR_PACKAGE_FIND 0x008F4F60
static const BYTE s_findEntry[7] = { 0x6A, 0xFF, 0x68, 0xE8, 0x30, 0x95, 0x00 };   // push -1 / push 0x9530E8

typedef void* (__attribute__((thiscall)) *PackageFind_t)(void* package, const void* path, int a, int b);

// The game's string: +0x00 text, +0x0C length (0: empty, text may be unset).
static int PathText(const void* path, char* out, size_t outSize)
{
    if (!path)
        return 0;
    const char* text = *(const char* const*)path;
    int len = *(const int*)((const BYTE*)path + 0x0C);
    if (!text || len <= 0 || (size_t)len >= outSize)
        return 0;
    memcpy(out, text, (size_t)len);
    out[len] = 0;
    return 1;
}
static BYTE* s_trampoline = NULL;
static volatile LONG s_installed = 0;
static volatile LONG s_logged = 0;
static volatile LONG s_hidden = 0;

// The package's path for a file, as a path under the game folder: tried as given and under Data.
static const wchar_t* ModFileFor(const char* path)
{
    wchar_t rel[MAX_PATH * 2];
    if (!MultiByteToWideChar(CP_ACP, 0, path, -1, rel, MAX_PATH * 2 - 8))
        return NULL;
    const wchar_t* p = rel;
    while (*p == L'/' || *p == L'\\' || (p[0] == L'.' && (p[1] == L'/' || p[1] == L'\\')))
        p += (*p == L'.') ? 2 : 1;
    const wchar_t* file = RedirectFindRelative(p);
    if (file)
        return file;
    wchar_t withData[MAX_PATH * 2 + 8];
    _snwprintf(withData, MAX_PATH * 2 + 8, L"data\\%s", p);
    withData[MAX_PATH * 2 + 7] = 0;
    file = RedirectFindRelative(withData);
    if (file)
        return file;
    // relative to the package ("gameassets/...")
    const wchar_t* sep = wcspbrk(p, L"/\\");
    if (sep)
    {
        _snwprintf(withData, MAX_PATH * 2 + 8, L"data\\%s", sep + 1);
        withData[MAX_PATH * 2 + 7] = 0;
        file = RedirectFindRelative(withData);
    }
    return file;
}

static void* __fastcall Hook_PackageFind(void* package, void* edx, const void* path, int a, int b)
{
    (void)edx;
    void* entry = ((PackageFind_t)(void*)s_trampoline)(package, path, a, b);
    char text[MAX_PATH * 2];
    if (!entry || (*((BYTE*)entry + 4) & 1) || !PathText(path, text, sizeof(text)))
        return entry;
    if (InterlockedIncrement(&s_logged) <= 12)
        Log(L"Package lookup: %hs", text);
    const wchar_t* file = ModFileFor(text);
    if (file)
    {
        if (InterlockedIncrement(&s_hidden) <= 200)
            Log(L"[Package] %hs -> %s", text, file);
        return NULL;
    }
    return entry;
}

int GameFsInstall(void)
{
    if (s_installed)
        return 1;
    if (!RedirectCount())
        return 1;   // nothing to do
    BYTE* target = (BYTE*)ADDR_PACKAGE_FIND;
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery(target, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT)
        return 0;
    if (memcmp(target, s_findEntry, sizeof(s_findEntry)) != 0)
        return 0;   // not this game version, or its code isn't unpacked yet
    if (InterlockedExchange(&s_installed, 1))
        return 1;

    s_trampoline = (BYTE*)VirtualAlloc(NULL, 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!s_trampoline)
        return 0;
    memcpy(s_trampoline, s_findEntry, sizeof(s_findEntry));
    s_trampoline[7] = 0xE9;
    *(LONG*)(s_trampoline + 8) = (LONG)((DWORD)(target + 7) - (DWORD)(s_trampoline + 12));

    DWORD old;
    VirtualProtect(target, 7, PAGE_EXECUTE_READWRITE, &old);
    BYTE patch[7] = { 0xE9, 0, 0, 0, 0, 0x90, 0x90 };
    *(LONG*)(patch + 1) = (LONG)((DWORD)Hook_PackageFind - (DWORD)(target + 5));
    memcpy(target, patch, sizeof(patch));
    VirtualProtect(target, 7, old, &old);
    FlushInstructionCache(GetCurrentProcess(), target, 7);
    Log(L"Package lookups hooked: mod files are loaded loose");
    return 1;
}
