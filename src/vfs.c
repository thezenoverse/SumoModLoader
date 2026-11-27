// Virtual directory listings: mod files appear in the game folder's listings.
//
// S&ASRT keeps a cache of the files in its folder (the "BuildDirectoryCache" job, which lists
// every folder with FindFirstFileExA / FindNextFileA) and only opens loose files that are in it.
// Every folder that holds a mod file gets the mod's files and sub-folders added to its listing
// (with the mod file's size and times), including folders that only exist in mods, such as
// Data\fecharacters in a packed install.
#include "loader.h"

HANDLE (WINAPI* Real_FindFirstFileExA)(LPCSTR, FINDEX_INFO_LEVELS, LPVOID, FINDEX_SEARCH_OPS, LPVOID, DWORD) = NULL;
BOOL (WINAPI* Real_FindNextFileA)(HANDLE, LPWIN32_FIND_DATAA) = NULL;
BOOL (WINAPI* Real_FindClose)(HANDLE) = NULL;

typedef struct Child
{
    wchar_t* name;   // original case
    wchar_t* lower;
    const wchar_t* file;   // replacement file; NULL for a folder
} Child;

typedef struct Dir
{
    wchar_t* key;   // lower-case, relative to the game folder ("" for the folder itself)
    Child* children;
    int count, capacity;
} Dir;

static Dir* s_dirs = NULL;
static int s_dirCount = 0, s_dirCapacity = 0;

static Dir* FindDir(const wchar_t* key)
{
    for (int i = 0; i < s_dirCount; i++)
        if (wcscmp(s_dirs[i].key, key) == 0)
            return &s_dirs[i];
    return NULL;
}

static Dir* GetDir(const wchar_t* key)
{
    Dir* d = FindDir(key);
    if (d)
        return d;
    if (s_dirCount == s_dirCapacity)
    {
        int cap = s_dirCapacity ? s_dirCapacity * 2 : 64;
        Dir* dirs = (Dir*)realloc(s_dirs, (size_t)cap * sizeof(Dir));
        if (!dirs)
            return NULL;
        s_dirs = dirs;
        s_dirCapacity = cap;
    }
    d = &s_dirs[s_dirCount++];
    memset(d, 0, sizeof(*d));
    d->key = _wcsdup(key);
    return d;
}

static void AddChild(Dir* d, const wchar_t* name, const wchar_t* lower, const wchar_t* file)
{
    for (int i = 0; i < d->count; i++)
        if (wcscmp(d->children[i].lower, lower) == 0)
            return;
    if (d->count == d->capacity)
    {
        int cap = d->capacity ? d->capacity * 2 : 8;
        Child* c = (Child*)realloc(d->children, (size_t)cap * sizeof(Child));
        if (!c)
            return;
        d->children = c;
        d->capacity = cap;
    }
    Child* c = &d->children[d->count++];
    c->name = _wcsdup(name);
    c->lower = _wcsdup(lower);
    c->file = file;
}

// key: "data\\fecharacters\\alexkidd_fe\\alexkidd_fe.cpu.spc" (lower case);
// value: "<mod>\\Data\\fecharacters\\alexkidd_fe\\alexkidd_fe.cpu.spc" (its tail has the original case).
static void AddFile(const wchar_t* key, const wchar_t* value, void* context)
{
    (void)context;
    size_t keyLen = wcslen(key), valueLen = wcslen(value);
    if (valueLen < keyLen)
        return;
    const wchar_t* original = value + valueLen - keyLen;

    wchar_t lower[MAX_PATH * 2], name[MAX_PATH * 2];
    wcsncpy(lower, key, MAX_PATH * 2 - 1);
    lower[MAX_PATH * 2 - 1] = 0;
    wcsncpy(name, original, MAX_PATH * 2 - 1);
    name[MAX_PATH * 2 - 1] = 0;

    // Every level: its parent folder lists it.
    int isFile = 1;
    for (;;)
    {
        wchar_t* sepLower = wcsrchr(lower, L'\\');
        wchar_t* sepName = wcsrchr(name, L'\\');
        wchar_t childLower[MAX_PATH], childName[MAX_PATH];
        wcsncpy(childLower, sepLower ? sepLower + 1 : lower, MAX_PATH - 1);
        childLower[MAX_PATH - 1] = 0;
        wcsncpy(childName, sepName ? sepName + 1 : name, MAX_PATH - 1);
        childName[MAX_PATH - 1] = 0;
        if (sepLower) *sepLower = 0; else lower[0] = 0;
        if (sepName) *sepName = 0; else name[0] = 0;
        Dir* d = GetDir(lower);   // the parent
        if (!d)
            return;
        AddChild(d, childName, childLower, isFile ? value : NULL);
        isFile = 0;
        if (!sepLower)
            break;
    }
}

void VfsBuild(void)
{
    RedirectForEach(AddFile, NULL);
    Log(L"Virtual folders: %d folder(s) list mod files", s_dirCount);
}

int VfsIsDirectory(const wchar_t* path)
{
    if (!s_dirCount || !path)
        return 0;
    wchar_t* rel = RedirectRelativeOf(path);
    if (!rel)
        return 0;
    int found = FindDir(rel) != NULL;
    free(rel);
    return found;
}

// ---- listings ----

#define VFIND_MAGIC 0x444E4946u   // "FIND"

typedef struct VFind
{
    unsigned int magic;
    WIN32_FIND_DATAA* entries;
    int count, next;
    struct VFind* link;
} VFind;

static VFind* s_finds = NULL;
static CRITICAL_SECTION s_findLock;
static LONG s_lockReady = 0;

static void LockInit(void)
{
    if (InterlockedCompareExchange(&s_lockReady, 1, 0) == 0)
        InitializeCriticalSection(&s_findLock);
}

static VFind* TakeFind(HANDLE h, int remove)
{
    VFind* found = NULL;
    EnterCriticalSection(&s_findLock);
    for (VFind** p = &s_finds; *p; p = &(*p)->link)
    {
        if ((HANDLE)*p == h)
        {
            found = *p;
            if (remove)
                *p = found->link;
            break;
        }
    }
    LeaveCriticalSection(&s_findLock);
    return found;
}

static int Push(VFind* f, int* capacity, const WIN32_FIND_DATAA* e)
{
    if (f->count == *capacity)
    {
        int cap = *capacity ? *capacity * 2 : 32;
        WIN32_FIND_DATAA* n = (WIN32_FIND_DATAA*)realloc(f->entries, (size_t)cap * sizeof(*n));
        if (!n)
            return 0;
        f->entries = n;
        *capacity = cap;
    }
    f->entries[f->count++] = *e;
    return 1;
}

static void FillFromFile(WIN32_FIND_DATAA* e, const wchar_t* file)
{
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (GetFileAttributesExW(file, GetFileExInfoStandard, &a))
    {
        e->dwFileAttributes = a.dwFileAttributes & ~FILE_ATTRIBUTE_DIRECTORY;
        e->ftCreationTime = a.ftCreationTime;
        e->ftLastAccessTime = a.ftLastAccessTime;
        e->ftLastWriteTime = a.ftLastWriteTime;
        e->nFileSizeHigh = a.nFileSizeHigh;
        e->nFileSizeLow = a.nFileSizeLow;
    }
    else
        e->dwFileAttributes = FILE_ATTRIBUTE_NORMAL;
}

HANDLE WINAPI Vfs_FindFirstFileExA(LPCSTR name, FINDEX_INFO_LEVELS level, LPVOID data, FINDEX_SEARCH_OPS op, LPVOID filter, DWORD flags)
{
    static volatile LONG seen = 0;
    if (name && InterlockedIncrement(&seen) <= 5)
        Log(L"FindFirstFileExA %hs", name);
    if (!s_dirCount || !name || op != FindExSearchNameMatch || !data)
        return Real_FindFirstFileExA(name, level, data, op, filter, flags);

    // Only whole-folder listings ("<dir>/*.*" or "<dir>\\*") are merged.
    const char* sep = strrchr(name, '/');
    const char* sep2 = strrchr(name, '\\');
    if (!sep || (sep2 && sep2 > sep))
        sep = sep2;
    if (!sep || (strcmp(sep + 1, "*.*") != 0 && strcmp(sep + 1, "*") != 0))
        return Real_FindFirstFileExA(name, level, data, op, filter, flags);

    char dirA[MAX_PATH * 2];
    size_t dirLen = (size_t)(sep - name);
    if (dirLen >= sizeof(dirA))
        return Real_FindFirstFileExA(name, level, data, op, filter, flags);
    memcpy(dirA, name, dirLen);
    dirA[dirLen] = 0;
    wchar_t dirW[MAX_PATH * 2];
    if (!MultiByteToWideChar(CP_ACP, 0, dirLen ? dirA : ".", -1, dirW, MAX_PATH * 2))
        return Real_FindFirstFileExA(name, level, data, op, filter, flags);
    wchar_t* rel = RedirectRelativeOf(dirW);
    Dir* dir = rel ? FindDir(rel) : NULL;
    free(rel);
    if (!dir)
        return Real_FindFirstFileExA(name, level, data, op, filter, flags);

    LockInit();
    VFind* f = (VFind*)calloc(1, sizeof(VFind));
    if (!f)
        return Real_FindFirstFileExA(name, level, data, op, filter, flags);
    f->magic = VFIND_MAGIC;
    int capacity = 0;

    // The real entries, with sizes and times of the files mods replace.
    WIN32_FIND_DATAA e;
    HANDLE real = Real_FindFirstFileExA(name, level, &e, op, filter, flags);
    if (real != INVALID_HANDLE_VALUE)
    {
        do
        {
            wchar_t lower[MAX_PATH];
            if (MultiByteToWideChar(CP_ACP, 0, e.cFileName, -1, lower, MAX_PATH))
            {
                CharLowerW(lower);
                for (int i = 0; i < dir->count; i++)
                    if (dir->children[i].file && wcscmp(dir->children[i].lower, lower) == 0)
                        FillFromFile(&e, dir->children[i].file);
            }
            Push(f, &capacity, &e);
        } while (Real_FindNextFileA(real, &e));
        Real_FindClose(real);
    }
    else
    {
        // a folder only mods have
        memset(&e, 0, sizeof(e));
        e.dwFileAttributes = FILE_ATTRIBUTE_DIRECTORY;
        strcpy(e.cFileName, ".");
        Push(f, &capacity, &e);
        strcpy(e.cFileName, "..");
        Push(f, &capacity, &e);
    }

    // What mods add.
    for (int i = 0; i < dir->count; i++)
    {
        const Child* c = &dir->children[i];
        char nameA[MAX_PATH];
        if (!WideCharToMultiByte(CP_ACP, 0, c->name, -1, nameA, MAX_PATH, NULL, NULL))
            continue;
        int present = 0;
        for (int k = 0; k < f->count && !present; k++)
            present = _stricmp(f->entries[k].cFileName, nameA) == 0;
        if (present)
            continue;
        memset(&e, 0, sizeof(e));
        strcpy(e.cFileName, nameA);
        if (c->file)
            FillFromFile(&e, c->file);
        else
            e.dwFileAttributes = FILE_ATTRIBUTE_DIRECTORY;
        Push(f, &capacity, &e);
    }

    if (!f->count)
    {
        free(f->entries);
        free(f);
        SetLastError(ERROR_FILE_NOT_FOUND);
        return INVALID_HANDLE_VALUE;
    }

    static volatile LONG logged = 0;
    if (InterlockedIncrement(&logged) <= 40)
        Log(L"Listing %hs: %d entr%s (mod files merged)", name, f->count, f->count == 1 ? L"y" : L"ies");
    memcpy(data, &f->entries[0], sizeof(WIN32_FIND_DATAA));
    f->next = 1;
    EnterCriticalSection(&s_findLock);
    f->link = s_finds;
    s_finds = f;
    LeaveCriticalSection(&s_findLock);
    SetLastError(ERROR_SUCCESS);
    return (HANDLE)f;
}

BOOL WINAPI Vfs_FindNextFileA(HANDLE find, LPWIN32_FIND_DATAA data)
{
    if (s_lockReady)
    {
        VFind* f = TakeFind(find, 0);
        if (f)
        {
            if (f->next >= f->count)
            {
                SetLastError(ERROR_NO_MORE_FILES);
                return FALSE;
            }
            *data = f->entries[f->next++];
            return TRUE;
        }
    }
    return Real_FindNextFileA(find, data);
}

BOOL WINAPI Vfs_FindClose(HANDLE find)
{
    if (s_lockReady)
    {
        VFind* f = TakeFind(find, 1);
        if (f)
        {
            free(f->entries);
            free(f);
            return TRUE;
        }
    }
    return Real_FindClose(find);
}
