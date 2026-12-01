// Sumo Engine Mod Loader - dinput8.dll proxy for Sonic & All-Stars Racing Transformed (PC).
//
// Start-up:
//   1. The game loads dinput8.dll from its own folder (this DLL).
//   2. DllMain reads cpkredir.ini -> ModsDB.ini written by Rutai Mod Manager, indexes the files of
//      every enabled mod and patches the game's file APIs so reads of game files are served from
//      mods instead (highest-priority mod first).
//   3. Mod DLLs listed in mod.ini (DLLFile=) are loaded on the first DirectInput8Create or
//      Direct3DCreate9 call (so renderer mods can replace device creation), or shortly after
//      start-up if the game has called neither yet.
//   4. DirectInput8Create and the COM exports are forwarded to the system dinput8.dll.
#include "loader.h"

HMODULE g_self = NULL;
wchar_t g_gameDirectory[MAX_PATH * 2];

static wchar_t s_modsDbPath[MAX_PATH * 2];
static int s_enabled = 1;

typedef struct ModEntry
{
    wchar_t* root;
    wchar_t* dllFiles; // comma-separated, relative to root
} ModEntry;

static ModEntry* s_mods = NULL;
static int s_modCount = 0;
static volatile LONG s_modDllsLoaded = 0;
static HANDLE s_modDllsDone = NULL;     // set once every mod's Init/PostInit has run
static DWORD s_modDllsThread = 0;
static HANDLE s_dinputCalled = NULL;

// ---------------------------------------------------------------------------------------------
// Logging

static HANDLE s_logHandle = INVALID_HANDLE_VALUE;
static HANDLE s_logFile = INVALID_HANDLE_VALUE;   // console mode also keeps the file
static int s_logConsole = 0;
static CRITICAL_SECTION s_logLock;
static int s_logEnabled = 0;

void LogInit(const wchar_t* type, const wchar_t* filePath)
{
    InitializeCriticalSection(&s_logLock);
    if (!type || !*type)
        return;

    if (_wcsicmp(type, L"console") == 0)
    {
        if (AllocConsole())
        {
            SetConsoleTitleW(L"Sumo Engine Mod Loader");
            s_logHandle = GetStdHandle(STD_OUTPUT_HANDLE);
            s_logConsole = 1;
            s_logEnabled = 1;
        }
        if (filePath && *filePath)
        {
            s_logFile = Real_CreateFileW(filePath, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                FILE_ATTRIBUTE_NORMAL, NULL);
            if (s_logFile != INVALID_HANDLE_VALUE)
                s_logEnabled = 1;
        }
    }
    else if (_wcsicmp(type, L"file") == 0 && filePath && *filePath)
    {
        s_logHandle = Real_CreateFileW(filePath, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL, NULL);
        s_logEnabled = s_logHandle != INVALID_HANDLE_VALUE;
    }
}

void Log(const wchar_t* fmt, ...)
{
    if (!s_logEnabled)
        return;

    wchar_t buffer[2048];
    va_list args;
    va_start(args, fmt);
    int len = _vsnwprintf(buffer, 2045, fmt, args);
    va_end(args);
    if (len < 0)
        len = 2045;
    buffer[len++] = L'\r';
    buffer[len++] = L'\n';
    buffer[len] = 0;

    EnterCriticalSection(&s_logLock);
    DWORD written;
    if (s_logConsole)
        WriteConsoleW(s_logHandle, buffer, (DWORD)len, &written, NULL);
    HANDLE file = s_logConsole ? s_logFile : s_logHandle;
    if (file != INVALID_HANDLE_VALUE)
    {
        char utf8[4096 * 2];
        int bytes = WideCharToMultiByte(CP_UTF8, 0, buffer, len, utf8, sizeof(utf8), NULL, NULL);
        if (bytes > 0)
            WriteFile(file, utf8, (DWORD)bytes, &written, NULL);
    }
    LeaveCriticalSection(&s_logLock);
}

// ---------------------------------------------------------------------------------------------
// Configuration

static void CombinePath(wchar_t* out, size_t outLen, const wchar_t* dir, const wchar_t* rel)
{
    if (!rel)
        rel = L"";
    // Absolute paths ("C:\..." or "\\server\...") are used as-is.
    if ((rel[0] && rel[1] == L':') || (rel[0] == L'\\' && rel[1] == L'\\'))
        _snwprintf(out, outLen, L"%s", rel);
    else
        _snwprintf(out, outLen, L"%s\\%s", dir, rel);
    out[outLen - 1] = 0;

    wchar_t normalized[MAX_PATH * 2];
    DWORD n = GetFullPathNameW(out, MAX_PATH * 2, normalized, NULL);
    if (n && n < MAX_PATH * 2 && n < outLen)
        wcscpy(out, normalized);
}

static void DirectoryOf(wchar_t* path)
{
    wchar_t* slash = wcsrchr(path, L'\\');
    wchar_t* fwd = wcsrchr(path, L'/');
    if (fwd > slash)
        slash = fwd;
    if (slash)
        *slash = 0;
}

static void LoadModsDb(void)
{
    Ini* db = IniLoad(s_modsDbPath);
    if (!db)
    {
        Log(L"No mods database at %s", s_modsDbPath);
        return;
    }

    wchar_t modsDir[MAX_PATH * 2];
    wcscpy(modsDir, s_modsDbPath);
    DirectoryOf(modsDir);

    int count = IniGetInt(db, L"Main", L"ActiveModCount", 0);
    if (count <= 0)
    {
        IniFree(db);
        Log(L"No mods enabled");
        return;
    }

    s_mods = (ModEntry*)calloc((size_t)count, sizeof(ModEntry));
    if (!s_mods)
    {
        IniFree(db);
        return;
    }

    // ActiveMod0 is the top of the list in the manager and has the highest priority, so it is
    // indexed first; files already claimed by a higher-priority mod are not overridden.
    for (int i = 0; i < count; i++)
    {
        wchar_t key[32];
        _snwprintf(key, 32, L"ActiveMod%d", i);
        const wchar_t* id = IniGet(db, L"Main", key);
        const wchar_t* iniRel = id ? IniGet(db, L"Mods", id) : NULL;
        if (!iniRel)
            continue;

        wchar_t modIniPath[MAX_PATH * 2];
        CombinePath(modIniPath, MAX_PATH * 2, modsDir, iniRel);

        Ini* mod = IniLoad(modIniPath);
        if (!mod)
        {
            Log(L"Could not read %s", modIniPath);
            continue;
        }

        wchar_t modRoot[MAX_PATH * 2];
        wcscpy(modRoot, modIniPath);
        DirectoryOf(modRoot);

        const wchar_t* title = IniGet(mod, L"Desc", L"Title");
        Log(L"Mod %d: %s (%s)", i, title ? title : L"(untitled)", modRoot);

        // Each include directory holds a "Data" folder mirroring the game's Data folder
        // (like "disk\\wars_patch" for Sonic Forces in Hedge Mod Manager):
        //   <mod>\\<IncludeDirN>\\Data\\foo.toc  ->  <game>\\Data\\foo.toc
        // Within one mod, later include directories override earlier ones.
        int includeCount = IniGetInt(mod, L"Main", L"IncludeDirCount", -1);
        int files = 0;
        for (int d = (includeCount < 0 ? 0 : includeCount - 1); d >= 0; d--)
        {
            const wchar_t* inc = L".";
            if (includeCount >= 0)
            {
                wchar_t dirKey[32];
                _snwprintf(dirKey, 32, L"IncludeDir%d", d);
                inc = IniGet(mod, L"Main", dirKey);
                if (!inc)
                    continue;
            }

            wchar_t incPath[MAX_PATH * 2];
            CombinePath(incPath, MAX_PATH * 2, modRoot, inc);
            wchar_t dataPath[MAX_PATH * 2];
            _snwprintf(dataPath, MAX_PATH * 2, L"%s\\" SML_DATA_FOLDER, incPath);
            dataPath[MAX_PATH * 2 - 1] = 0;
            files += RedirectAddDirectory(dataPath, SML_DATA_FOLDER);
        }
        Log(L"  %d file(s) indexed", files);

        ModEntry* entry = &s_mods[s_modCount++];
        entry->root = _wcsdup(modRoot);
        const wchar_t* dll = IniGet(mod, L"Main", L"DLLFile");
        entry->dllFiles = (dll && *dll) ? _wcsdup(dll) : NULL;

        IniFree(mod);
    }

    IniFree(db);
    Log(L"%u file(s) redirected in total", (unsigned)RedirectCount());
}

static void LoadConfig(void)
{
    wchar_t cfgPath[MAX_PATH * 2];
    CombinePath(cfgPath, MAX_PATH * 2, g_gameDirectory, L"cpkredir.ini");
    Ini* cfg = IniLoad(cfgPath);

    const wchar_t* logType = cfg ? IniGet(cfg, L"CPKREDIR", L"LogType") : NULL;
    const wchar_t* logFile = cfg ? IniGet(cfg, L"CPKREDIR", L"LogFile") : NULL;
    wchar_t logPath[MAX_PATH * 2];
    CombinePath(logPath, MAX_PATH * 2, g_gameDirectory, (logFile && *logFile) ? logFile : L"SumoModLoader.log");
    LogInit(logType, logPath);

    Log(L"Sumo Engine Mod Loader %s", SML_VERSION_STRING);
    Log(L"Game directory: %s", g_gameDirectory);

    if (!cfg)
    {
        Log(L"cpkredir.ini not found; open Rutai Mod Manager once to create it. Mods disabled.");
        s_enabled = 0;
        return;
    }

    s_enabled = IniGetInt(cfg, L"CPKREDIR", L"Enabled", 1);
    const wchar_t* db = IniGet(cfg, L"CPKREDIR", L"ModsDbIni");
    CombinePath(s_modsDbPath, MAX_PATH * 2, g_gameDirectory, (db && *db) ? db : L"mods\\ModsDB.ini");
    IniFree(cfg);

    if (!s_enabled)
        Log(L"Mod loading disabled in cpkredir.ini");
}

// ---------------------------------------------------------------------------------------------
// Mod DLLs

typedef void (*ModCallback)(SumoModInfo*);

static void LoadModDllsNow(void);

// Loads the mod DLLs once. A caller on another thread while they are loading waits for them, so
// nothing the game does next runs before every mod's Init.
void ModsEnsureLoaded(void)
{
    if (InterlockedExchange(&s_modDllsLoaded, 1))
    {
        if (s_modDllsDone && GetCurrentThreadId() != s_modDllsThread)
            WaitForSingleObject(s_modDllsDone, 15000);
        return;
    }
    s_modDllsThread = GetCurrentThreadId();
    LoadModDllsNow();
    if (s_modDllsDone)
        SetEvent(s_modDllsDone);
}

static void LoadModDllsNow(void)
{
    if (!s_enabled)
        return;

    SumoModInfo* infos = (SumoModInfo*)calloc((size_t)(s_modCount ? s_modCount : 1), sizeof(SumoModInfo));
    HMODULE* modules = NULL;
    int* owners = NULL;
    int moduleCount = 0, moduleCap = 0;
    if (!infos)
        return;

    // Load lowest priority first so higher-priority mods can patch over them.
    for (int i = s_modCount - 1; i >= 0; i--)
    {
        ModEntry* mod = &s_mods[i];
        infos[i].Size = sizeof(SumoModInfo);
        infos[i].Version = 1;
        infos[i].ModDirectory = mod->root;
        infos[i].GameDirectory = g_gameDirectory;
        infos[i].ModsDbPath = s_modsDbPath;

        if (!mod->dllFiles)
            continue;

        wchar_t* list = _wcsdup(mod->dllFiles);
        wchar_t* next = list;
        while (next)
        {
            wchar_t* tok = next;
            wchar_t* comma = wcschr(tok, L',');
            if (comma)
            {
                *comma = 0;
                next = comma + 1;
            }
            else
            {
                next = NULL;
            }

            while (*tok == L' ') tok++;
            size_t tokLen = wcslen(tok);
            while (tokLen && tok[tokLen - 1] == L' ') tok[--tokLen] = 0;
            if (!*tok)
                continue;

            wchar_t dllPath[MAX_PATH * 2];
            CombinePath(dllPath, MAX_PATH * 2, mod->root, tok);

            SetDllDirectoryW(mod->root);
            HMODULE m = LoadLibraryW(dllPath);
            SetDllDirectoryW(NULL);

            if (!m)
            {
                Log(L"Failed to load %s (error %lu)", dllPath, GetLastError());
                continue;
            }
            Log(L"Loaded %s", dllPath);

            if (moduleCount == moduleCap)
            {
                moduleCap = moduleCap ? moduleCap * 2 : 8;
                modules = (HMODULE*)realloc(modules, (size_t)moduleCap * sizeof(HMODULE));
                owners = (int*)realloc(owners, (size_t)moduleCap * sizeof(int));
                if (!modules || !owners)
                    break;
            }
            modules[moduleCount] = m;
            owners[moduleCount] = i;
            moduleCount++;

            ModCallback init = (ModCallback)(void*)GetProcAddress(m, "Init");
            if (init)
                init(&infos[i]);
        }
        free(list);
    }

    for (int k = 0; k < moduleCount; k++)
    {
        ModCallback postInit = (ModCallback)(void*)GetProcAddress(modules[k], "PostInit");
        if (postInit)
            postInit(&infos[owners[k]]);
    }

    // Mods may have loaded more modules; make sure their imports are redirected too.
    HooksPatchAllModules();

    free(modules);
    free(owners);
    // `infos` stays alive: mods may keep the pointer.
}

static DWORD WINAPI FallbackLoaderThread(LPVOID param)
{
    (void)param;
    // Give the game a chance to call DirectInput8Create first (its main thread is then past
    // early initialisation); otherwise load mod DLLs anyway.
    WaitForSingleObject(s_dinputCalled, 5000);
    ModsEnsureLoaded();
    return 0;
}

// ---------------------------------------------------------------------------------------------
// dinput8 proxy

static HMODULE s_realDInput = NULL;

static FARPROC RealExport(const char* name)
{
    if (!s_realDInput)
    {
        wchar_t path[MAX_PATH];
        UINT len = GetSystemDirectoryW(path, MAX_PATH);
        if (!len || len > MAX_PATH - 16)
            return NULL;
        wcscat(path, L"\\dinput8.dll");
        s_realDInput = LoadLibraryW(path);
        if (!s_realDInput)
        {
            Log(L"Failed to load system dinput8.dll (error %lu)", GetLastError());
            return NULL;
        }
    }
    return GetProcAddress(s_realDInput, name);
}

typedef HRESULT (WINAPI* DirectInput8Create_t)(HINSTANCE, DWORD, REFIID, LPVOID*, void*);
typedef HRESULT (WINAPI* DllGetClassObject_t)(REFCLSID, REFIID, LPVOID*);
typedef HRESULT (WINAPI* NoArgs_t)(void);

HRESULT WINAPI Proxy_DirectInput8Create(HINSTANCE inst, DWORD version, REFIID riid, LPVOID* out, void* outer)
{
    if (s_enabled)
        GameFsInstall();
    if (s_dinputCalled)
        SetEvent(s_dinputCalled);
    ModsEnsureLoaded();

    DirectInput8Create_t real = (DirectInput8Create_t)RealExport("DirectInput8Create");
    return real ? real(inst, version, riid, out, outer) : E_FAIL;
}

HRESULT WINAPI Proxy_DllGetClassObject(REFCLSID clsid, REFIID riid, LPVOID* out)
{
    DllGetClassObject_t real = (DllGetClassObject_t)RealExport("DllGetClassObject");
    return real ? real(clsid, riid, out) : E_FAIL;
}

HRESULT WINAPI Proxy_DllCanUnloadNow(void)
{
    NoArgs_t real = (NoArgs_t)RealExport("DllCanUnloadNow");
    return real ? real() : S_FALSE;
}

HRESULT WINAPI Proxy_DllRegisterServer(void)
{
    NoArgs_t real = (NoArgs_t)RealExport("DllRegisterServer");
    return real ? real() : E_FAIL;
}

HRESULT WINAPI Proxy_DllUnregisterServer(void)
{
    NoArgs_t real = (NoArgs_t)RealExport("DllUnregisterServer");
    return real ? real() : E_FAIL;
}

static DWORD WINAPI GameFsThread(LPVOID param)
{
    (void)param;
    for (int i = 0; i < 30000; i++)
    {
        if (GameFsInstall())
            return 0;
        Sleep(1);
    }
    Log(L"Package lookups not hooked (unknown game version?): loose mod files only replace loose game files");
    return 0;
}

// ---------------------------------------------------------------------------------------------

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason != DLL_PROCESS_ATTACH)
        return TRUE;

    g_self = instance;
    DisableThreadLibraryCalls(instance);

    // Game directory = folder of the running executable.
    DWORD len = GetModuleFileNameW(NULL, g_gameDirectory, MAX_PATH * 2);
    if (!len || len >= MAX_PATH * 2)
        return TRUE;
    DirectoryOf(g_gameDirectory);

    HooksResolveReal();
    LoadConfig();
    if (!s_enabled)
        return TRUE;

    RedirectInit(g_gameDirectory);
    LoadModsDb();
    VfsBuild();
    HooksInstall();
    if (!GameFsInstall())
    {
        // The executable's code is still packed (Steam DRM): hook as soon as it is unpacked.
        HANDLE fs = CreateThread(NULL, 0, GameFsThread, NULL, 0, NULL);
        if (fs)
            CloseHandle(fs);
    }

    s_dinputCalled = CreateEventW(NULL, TRUE, FALSE, NULL);
    s_modDllsDone = CreateEventW(NULL, TRUE, FALSE, NULL);
    HANDLE thread = CreateThread(NULL, 0, FallbackLoaderThread, NULL, 0, NULL);
    if (thread)
        CloseHandle(thread);

    return TRUE;
}
