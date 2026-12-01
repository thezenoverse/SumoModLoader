// File API hooks installed by patching import address tables (IAT) of the game's modules.
#include "loader.h"
#include <tlhelp32.h>

HANDLE (WINAPI* Real_CreateFileW)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE) = NULL;
static HANDLE (WINAPI* Real_CreateFileA)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE) = NULL;
static DWORD (WINAPI* Real_GetFileAttributesW)(LPCWSTR) = NULL;
static DWORD (WINAPI* Real_GetFileAttributesA)(LPCSTR) = NULL;
static BOOL (WINAPI* Real_GetFileAttributesExW)(LPCWSTR, GET_FILEEX_INFO_LEVELS, LPVOID) = NULL;
static BOOL (WINAPI* Real_GetFileAttributesExA)(LPCSTR, GET_FILEEX_INFO_LEVELS, LPVOID) = NULL;
static HMODULE (WINAPI* Real_LoadLibraryA)(LPCSTR) = NULL;
static HMODULE (WINAPI* Real_LoadLibraryW)(LPCWSTR) = NULL;
static HMODULE (WINAPI* Real_LoadLibraryExA)(LPCSTR, HANDLE, DWORD) = NULL;
static HMODULE (WINAPI* Real_LoadLibraryExW)(LPCWSTR, HANDLE, DWORD) = NULL;

static HMODULE s_self = NULL;
static wchar_t s_gameDir[MAX_PATH * 2];
static CRITICAL_SECTION s_patchLock;
static int s_installed = 0;

static wchar_t* AnsiToWide(LPCSTR s)
{
    if (!s)
        return NULL;
    int len = MultiByteToWideChar(CP_ACP, 0, s, -1, NULL, 0);
    if (len <= 0)
        return NULL;
    wchar_t* w = (wchar_t*)malloc((size_t)len * sizeof(wchar_t));
    if (w)
        MultiByteToWideChar(CP_ACP, 0, s, -1, w, len);
    return w;
}

static wchar_t* ResolveA(LPCSTR path)
{
    wchar_t* wide = AnsiToWide(path);
    if (!wide)
        return NULL;
    wchar_t* resolved = RedirectResolveW(wide);
    free(wide);
    return resolved;
}

static void LogRedirect(const wchar_t* api, const wchar_t* to)
{
    Log(L"[%s] -> %s", api, to);
}

// ---------------------------------------------------------------------------------------------
// Hooks

static HANDLE WINAPI Hook_CreateFileW(LPCWSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa,
    DWORD disposition, DWORD flags, HANDLE templ)
{
    // Only redirect reads of existing files; never let the game write into a mod folder.
    if (!(access & (GENERIC_WRITE | FILE_WRITE_DATA | FILE_APPEND_DATA | DELETE)) &&
        (disposition == OPEN_EXISTING || disposition == OPEN_ALWAYS))
    {
        wchar_t* redirected = RedirectResolveW(name);
        if (redirected)
        {
            LogRedirect(L"CreateFileW", redirected);
            HANDLE h = Real_CreateFileW(redirected, access, share, sa, OPEN_EXISTING, flags, templ);
            free(redirected);
            if (h != INVALID_HANDLE_VALUE)
                return h;
        }
    }
    return Real_CreateFileW(name, access, share, sa, disposition, flags, templ);
}

static HANDLE WINAPI Hook_CreateFileA(LPCSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa,
    DWORD disposition, DWORD flags, HANDLE templ)
{
    if (!(access & (GENERIC_WRITE | FILE_WRITE_DATA | FILE_APPEND_DATA | DELETE)) &&
        (disposition == OPEN_EXISTING || disposition == OPEN_ALWAYS))
    {
        wchar_t* redirected = ResolveA(name);
        if (redirected)
        {
            LogRedirect(L"CreateFileA", redirected);
            HANDLE h = Real_CreateFileW(redirected, access, share, sa, OPEN_EXISTING, flags, templ);
            free(redirected);
            if (h != INVALID_HANDLE_VALUE)
                return h;
        }
    }
    return Real_CreateFileA(name, access, share, sa, disposition, flags, templ);
}

static DWORD WINAPI Hook_GetFileAttributesW(LPCWSTR name)
{
    wchar_t* redirected = RedirectResolveW(name);
    if (redirected)
    {
        DWORD r = Real_GetFileAttributesW(redirected);
        free(redirected);
        if (r != INVALID_FILE_ATTRIBUTES)
            return r;
    }
    DWORD r = Real_GetFileAttributesW(name);
    if (r == INVALID_FILE_ATTRIBUTES && VfsIsDirectory(name))
        return FILE_ATTRIBUTE_DIRECTORY;
    return r;
}

static DWORD WINAPI Hook_GetFileAttributesA(LPCSTR name)
{
    wchar_t* redirected = ResolveA(name);
    if (redirected)
    {
        DWORD r = Real_GetFileAttributesW(redirected);
        free(redirected);
        if (r != INVALID_FILE_ATTRIBUTES)
            return r;
    }
    DWORD r = Real_GetFileAttributesA(name);
    if (r == INVALID_FILE_ATTRIBUTES)
    {
        wchar_t* wide = AnsiToWide(name);
        int dir = wide && VfsIsDirectory(wide);
        free(wide);
        if (dir)
            return FILE_ATTRIBUTE_DIRECTORY;
    }
    return r;
}

static BOOL WINAPI Hook_GetFileAttributesExW(LPCWSTR name, GET_FILEEX_INFO_LEVELS level, LPVOID info)
{
    wchar_t* redirected = RedirectResolveW(name);
    if (redirected)
    {
        BOOL r = Real_GetFileAttributesExW(redirected, level, info);
        free(redirected);
        if (r)
            return r;
    }
    return Real_GetFileAttributesExW(name, level, info);
}

static BOOL WINAPI Hook_GetFileAttributesExA(LPCSTR name, GET_FILEEX_INFO_LEVELS level, LPVOID info)
{
    wchar_t* redirected = ResolveA(name);
    if (redirected)
    {
        BOOL r = Real_GetFileAttributesExW(redirected, level, info);
        free(redirected);
        if (r)
            return r;
    }
    return Real_GetFileAttributesExA(name, level, info);
}

// Modules loaded after start-up get their imports patched too.
static HMODULE WINAPI Hook_LoadLibraryA(LPCSTR name)
{
    HMODULE m = Real_LoadLibraryA(name);
    if (m) HooksPatchAllModules();
    return m;
}

static HMODULE WINAPI Hook_LoadLibraryW(LPCWSTR name)
{
    HMODULE m = Real_LoadLibraryW(name);
    if (m) HooksPatchAllModules();
    return m;
}

static HMODULE WINAPI Hook_LoadLibraryExA(LPCSTR name, HANDLE file, DWORD flags)
{
    HMODULE m = Real_LoadLibraryExA(name, file, flags);
    if (m && !(flags & (LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE | LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE)))
        HooksPatchAllModules();
    return m;
}

static HMODULE WINAPI Hook_LoadLibraryExW(LPCWSTR name, HANDLE file, DWORD flags)
{
    HMODULE m = Real_LoadLibraryExW(name, file, flags);
    if (m && !(flags & (LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE | LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE)))
        HooksPatchAllModules();
    return m;
}

// ---------------------------------------------------------------------------------------------
// Direct3DCreate9: mod DLLs are loaded before the game creates its Direct3D device, so a mod can
// replace device creation (e.g. a Direct3D 11 renderer) by patching the executable's import.

typedef void* (WINAPI* Direct3DCreate9_t)(UINT);
static Direct3DCreate9_t Real_Direct3DCreate9 = NULL;
static void** s_exeD3DSlot = NULL;
static volatile LONG s_d3dChaining = 0;

static void* WINAPI Hook_Direct3DCreate9(UINT sdk)
{
    ModsEnsureLoaded();
    // A mod that patched the import chains back to us: run its hook once, then the real one.
    void* current = s_exeD3DSlot ? *s_exeD3DSlot : NULL;
    if (current && current != (void*)Hook_Direct3DCreate9 && InterlockedCompareExchange(&s_d3dChaining, 1, 0) == 0)
    {
        void* result = ((Direct3DCreate9_t)current)(sdk);
        InterlockedExchange(&s_d3dChaining, 0);
        return result;
    }
    return Real_Direct3DCreate9 ? Real_Direct3DCreate9(sdk) : NULL;
}

static void ResolveD3D9(void)
{
    if (Real_Direct3DCreate9)
        return;
    HMODULE d3d9 = GetModuleHandleW(L"d3d9.dll");
    if (d3d9)
        Real_Direct3DCreate9 = (Direct3DCreate9_t)(void*)GetProcAddress(d3d9, "Direct3DCreate9");
}

// ---------------------------------------------------------------------------------------------
// IAT patching

typedef struct HookDef
{
    const char* name;
    void* hook;
    void** real;
    void* altReal[2]; // export addresses in kernel32 / kernelbase, for matching bound imports
} HookDef;

static HookDef s_hooks[] =
{
    { "CreateFileW",         (void*)Hook_CreateFileW,         (void**)&Real_CreateFileW,         { 0 } },
    { "CreateFileA",         (void*)Hook_CreateFileA,         (void**)&Real_CreateFileA,         { 0 } },
    { "GetFileAttributesW",  (void*)Hook_GetFileAttributesW,  (void**)&Real_GetFileAttributesW,  { 0 } },
    { "GetFileAttributesA",  (void*)Hook_GetFileAttributesA,  (void**)&Real_GetFileAttributesA,  { 0 } },
    { "GetFileAttributesExW",(void*)Hook_GetFileAttributesExW,(void**)&Real_GetFileAttributesExW,{ 0 } },
    { "GetFileAttributesExA",(void*)Hook_GetFileAttributesExA,(void**)&Real_GetFileAttributesExA,{ 0 } },
    { "FindFirstFileExA",    (void*)Vfs_FindFirstFileExA,     (void**)&Real_FindFirstFileExA,    { 0 } },
    { "FindNextFileA",       (void*)Vfs_FindNextFileA,        (void**)&Real_FindNextFileA,       { 0 } },
    { "FindClose",           (void*)Vfs_FindClose,            (void**)&Real_FindClose,           { 0 } },
    { "LoadLibraryA",        (void*)Hook_LoadLibraryA,        (void**)&Real_LoadLibraryA,        { 0 } },
    { "LoadLibraryW",        (void*)Hook_LoadLibraryW,        (void**)&Real_LoadLibraryW,        { 0 } },
    { "LoadLibraryExA",      (void*)Hook_LoadLibraryExA,      (void**)&Real_LoadLibraryExA,      { 0 } },
    { "LoadLibraryExW",      (void*)Hook_LoadLibraryExW,      (void**)&Real_LoadLibraryExW,      { 0 } },
};

#define HOOK_COUNT (sizeof(s_hooks) / sizeof(s_hooks[0]))

void HooksResolveReal(void)
{
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    HMODULE kb = GetModuleHandleW(L"kernelbase.dll");
    for (size_t i = 0; i < HOOK_COUNT; i++)
    {
        void* k = (void*)GetProcAddress(k32, s_hooks[i].name);
        void* b = kb ? (void*)GetProcAddress(kb, s_hooks[i].name) : NULL;
        if (!*s_hooks[i].real)
            *s_hooks[i].real = k ? k : b;
        s_hooks[i].altReal[0] = k;
        s_hooks[i].altReal[1] = b;
    }
}

static int PatchSlot(void** slot, void* value)
{
    DWORD old;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old))
        return 0;
    *slot = value;
    VirtualProtect(slot, sizeof(void*), old, &old);
    return 1;
}

static int PatchModule(HMODULE module)
{
    BYTE* base = (BYTE*)module;
    IMAGE_DOS_HEADER* dos = (IMAGE_DOS_HEADER*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE)
        return 0;
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
        return 0;

    IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress || !dir.Size)
        return 0;

    int patched = 0;
    int isExe = module == GetModuleHandleW(NULL);
    for (IMAGE_IMPORT_DESCRIPTOR* imp = (IMAGE_IMPORT_DESCRIPTOR*)(base + dir.VirtualAddress); imp->Name; imp++)
    {
        IMAGE_THUNK_DATA* iat = (IMAGE_THUNK_DATA*)(base + imp->FirstThunk);
        IMAGE_THUNK_DATA* names = imp->OriginalFirstThunk ? (IMAGE_THUNK_DATA*)(base + imp->OriginalFirstThunk) : NULL;

        for (int n = 0; iat[n].u1.Function; n++)
        {
            void** slot = (void**)&iat[n].u1.Function;
            const char* importName = NULL;
            if (names && !IMAGE_SNAP_BY_ORDINAL(names[n].u1.Ordinal))
                importName = (const char*)((IMAGE_IMPORT_BY_NAME*)(base + names[n].u1.AddressOfData))->Name;

            if (isExe && Real_Direct3DCreate9 && *slot == (void*)Real_Direct3DCreate9)
            {
                if (PatchSlot(slot, (void*)Hook_Direct3DCreate9))
                {
                    s_exeD3DSlot = slot;
                    patched++;
                }
                continue;
            }

            for (size_t h = 0; h < HOOK_COUNT; h++)
            {
                if (*slot == s_hooks[h].hook)
                    break; // already patched

                // Only take over slots that still point at the real Windows function. A slot that
                // a mod DLL has already chained onto (it points at the mod's hook) is left alone,
                // so re-patching after LoadLibrary never knocks other hooks out.
                int match = *slot && (*slot == s_hooks[h].altReal[0] || *slot == s_hooks[h].altReal[1]);
                (void)importName;
                if (match)
                {
                    patched += PatchSlot(slot, s_hooks[h].hook);
                    break;
                }
            }
        }
    }
    return patched;
}

// Which modules get their imports redirected: the game executable, anything shipped in the
// game folder (other than this loader), and the C runtimes the game may do its file I/O through.
static int ShouldPatch(HMODULE module, const wchar_t* path, int isExe)
{
    if (module == s_self)
        return 0;
    if (isExe)
        return 1;

    size_t gameLen = wcslen(s_gameDir);
    if (gameLen && _wcsnicmp(path, s_gameDir, gameLen) == 0)
        return 1;

    const wchar_t* file = wcsrchr(path, L'\\');
    file = file ? file + 1 : path;
    return _wcsnicmp(file, L"msvcr", 5) == 0 || _wcsnicmp(file, L"msvcp", 5) == 0 ||
        _wcsicmp(file, L"ucrtbase.dll") == 0;
}

typedef BOOL (WINAPI* EnumProcessModules_t)(HANDLE, HMODULE*, DWORD, LPDWORD);

static void PatchOne(HMODULE module, HMODULE exe)
{
    // Resolve the path without holding s_patchLock: GetModuleFileNameW can take the loader lock,
    // and LoadLibrary hooks may run on threads that already own it.
    wchar_t path[MAX_PATH * 2];
    DWORD len = GetModuleFileNameW(module, path, MAX_PATH * 2);
    if (!len || len >= MAX_PATH * 2)
        return;

    if (!ShouldPatch(module, path, module == exe))
        return;

    EnterCriticalSection(&s_patchLock);
    int n = PatchModule(module);
    LeaveCriticalSection(&s_patchLock);

    if (n)
    {
        const wchar_t* file = wcsrchr(path, L'\\');
        Log(L"Patched %d import(s) in %s", n, file ? file + 1 : path);
    }
}

void HooksPatchAllModules(void)
{
    if (!s_installed)
        return;
    ResolveD3D9();

    HMODULE exe = GetModuleHandleW(NULL);
    static EnumProcessModules_t enumModules = NULL;
    if (!enumModules)
        enumModules = (EnumProcessModules_t)(void*)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "K32EnumProcessModules");

    HMODULE modules[1024];
    DWORD needed = 0;
    if (enumModules && enumModules(GetCurrentProcess(), modules, sizeof(modules), &needed))
    {
        DWORD count = needed / sizeof(HMODULE);
        if (count > 1024)
            count = 1024;
        for (DWORD i = 0; i < count; i++)
            PatchOne(modules[i], exe);
        return;
    }

    // Pre-Windows 7 fallback.
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE)
    {
        PatchOne(exe, exe);
        return;
    }

    MODULEENTRY32W me;
    me.dwSize = sizeof(me);
    if (Module32FirstW(snap, &me))
    {
        do
        {
            PatchOne(me.hModule, exe);
        } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);
}

void HooksInstall(void)
{
    extern HMODULE g_self;
    extern wchar_t g_gameDirectory[];
    s_self = g_self;
    wcsncpy(s_gameDir, g_gameDirectory, MAX_PATH * 2 - 1);
    s_gameDir[MAX_PATH * 2 - 1] = 0;

    InitializeCriticalSection(&s_patchLock);
    HooksResolveReal();
    s_installed = 1;
    HooksPatchAllModules();
}
