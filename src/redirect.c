// Maps game-relative file paths (case-insensitive) to replacement files provided by mods.
#include "loader.h"

typedef struct Slot
{
    wchar_t* key;   // lower-case path relative to the game directory, '\' separators
    wchar_t* value; // full path of the replacement file
} Slot;

static Slot* s_slots = NULL;
static size_t s_capacity = 0;
static size_t s_count = 0;
static wchar_t s_gameDirLower[MAX_PATH * 2];
static size_t s_gameDirLen = 0;

static unsigned int Hash(const wchar_t* s)
{
    unsigned int h = 2166136261u;
    for (; *s; s++)
    {
        h ^= (unsigned int)*s;
        h *= 16777619u;
    }
    return h;
}

static void ToLowerInPlace(wchar_t* s)
{
    size_t len = 0;
    for (wchar_t* p = s; *p; p++, len++)
    {
        if (*p == L'/')
            *p = L'\\';
    }
    // Locale-independent lower-casing that also covers non-ASCII names (é, ü, ...),
    // so lookups behave like NTFS' case-insensitive matching.
    if (len && !LCMapStringW(LOCALE_INVARIANT, LCMAP_LOWERCASE, s, (int)len, s, (int)len))
    {
        for (wchar_t* p = s; *p; p++)
            *p = (wchar_t)towlower(*p);
    }
}

static int Grow(void)
{
    size_t newCap = s_capacity ? s_capacity * 2 : 1024;
    Slot* slots = (Slot*)calloc(newCap, sizeof(Slot));
    if (!slots)
        return 0;

    for (size_t i = 0; i < s_capacity; i++)
    {
        if (!s_slots[i].key)
            continue;
        size_t j = Hash(s_slots[i].key) & (newCap - 1);
        while (slots[j].key)
            j = (j + 1) & (newCap - 1);
        slots[j] = s_slots[i];
    }

    free(s_slots);
    s_slots = slots;
    s_capacity = newCap;
    return 1;
}

static Slot* Find(const wchar_t* key)
{
    if (!s_capacity)
        return NULL;
    size_t i = Hash(key) & (s_capacity - 1);
    while (s_slots[i].key)
    {
        if (wcscmp(s_slots[i].key, key) == 0)
            return &s_slots[i];
        i = (i + 1) & (s_capacity - 1);
    }
    return NULL;
}

static void Insert(const wchar_t* relative, const wchar_t* full)
{
    wchar_t* key = _wcsdup(relative);
    if (!key)
        return;
    ToLowerInPlace(key);

    if (Find(key))
    {
        free(key);
        return; // a higher-priority mod already provides this file
    }

    if ((s_count + 1) * 2 > s_capacity && !Grow())
    {
        free(key);
        return;
    }

    size_t i = Hash(key) & (s_capacity - 1);
    while (s_slots[i].key)
        i = (i + 1) & (s_capacity - 1);
    s_slots[i].key = key;
    s_slots[i].value = _wcsdup(full);
    s_count++;
}

void RedirectInit(const wchar_t* gameDirectory)
{
    wcsncpy(s_gameDirLower, gameDirectory, MAX_PATH * 2 - 2);
    s_gameDirLower[MAX_PATH * 2 - 2] = 0;
    ToLowerInPlace(s_gameDirLower);
    s_gameDirLen = wcslen(s_gameDirLower);
    if (s_gameDirLen && s_gameDirLower[s_gameDirLen - 1] != L'\\')
    {
        s_gameDirLower[s_gameDirLen++] = L'\\';
        s_gameDirLower[s_gameDirLen] = 0;
    }
}

static int Walk(const wchar_t* root, size_t rootLen, const wchar_t* dir, const wchar_t* prefix)
{
    wchar_t pattern[MAX_PATH * 2];
    _snwprintf(pattern, MAX_PATH * 2, L"%s\\*", dir);
    pattern[MAX_PATH * 2 - 1] = 0;

    WIN32_FIND_DATAW fd;
    HANDLE find = FindFirstFileW(pattern, &fd);
    if (find == INVALID_HANDLE_VALUE)
        return 0;

    int added = 0;
    do
    {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0)
            continue;

        wchar_t full[MAX_PATH * 2];
        _snwprintf(full, MAX_PATH * 2, L"%s\\%s", dir, fd.cFileName);
        full[MAX_PATH * 2 - 1] = 0;

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        {
            // Manager/loader internals never map onto game files.
            if (_wcsicmp(fd.cFileName, L".rutaimm") == 0 || _wcsicmp(fd.cFileName, L".hedgemm") == 0)
                continue;
            added += Walk(root, rootLen, full, prefix);
        }
        else
        {
            const wchar_t* relative = full + rootLen + 1;
            wchar_t key[MAX_PATH * 2];
            if (prefix && *prefix)
                _snwprintf(key, MAX_PATH * 2, L"%s\\%s", prefix, relative);
            else
                _snwprintf(key, MAX_PATH * 2, L"%s", relative);
            key[MAX_PATH * 2 - 1] = 0;
            size_t before = s_count;
            Insert(key, full);
            added += (int)(s_count - before);
        }
    } while (FindNextFileW(find, &fd));

    FindClose(find);
    return added;
}

int RedirectAddDirectory(const wchar_t* directory, const wchar_t* prefix)
{
    wchar_t root[MAX_PATH * 2];
    DWORD len = GetFullPathNameW(directory, MAX_PATH * 2, root, NULL);
    if (!len || len >= MAX_PATH * 2)
        return 0;
    while (len > 3 && (root[len - 1] == L'\\' || root[len - 1] == L'/'))
        root[--len] = 0;

    DWORD attr = GetFileAttributesW(root);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY))
        return 0;

    return Walk(root, len, root, prefix);
}

size_t RedirectCount(void)
{
    return s_count;
}

wchar_t* RedirectResolveW(const wchar_t* path)
{
    if (!s_count || !path || !*path)
        return NULL;

    // Leave devices, pipes and other special namespaces alone.
    if (path[0] == L'\\' && path[1] == L'\\' && (path[2] == L'.' || path[2] == L'?') && path[3] == L'\\')
    {
        if (path[2] == L'.')
            return NULL;
        path += 4; // "\\?\C:\..." -> "C:\..."
        if (_wcsnicmp(path, L"UNC\\", 4) == 0)
            return NULL;
    }

    wchar_t full[MAX_PATH * 2];
    DWORD len = GetFullPathNameW(path, MAX_PATH * 2, full, NULL);
    if (!len || len >= MAX_PATH * 2 || len <= s_gameDirLen)
        return NULL;

    ToLowerInPlace(full);
    if (wcsncmp(full, s_gameDirLower, s_gameDirLen) != 0)
        return NULL;

    Slot* slot = Find(full + s_gameDirLen);
    return slot ? _wcsdup(slot->value) : NULL;
}

void RedirectForEach(void (*callback)(const wchar_t* key, const wchar_t* value, void* context), void* context)
{
    for (size_t i = 0; i < s_capacity; i++)
        if (s_slots[i].key)
            callback(s_slots[i].key, s_slots[i].value, context);
}

const wchar_t* RedirectFindRelative(const wchar_t* relative)
{
    if (!s_count || !relative)
        return NULL;
    wchar_t key[MAX_PATH * 2];
    wcsncpy(key, relative, MAX_PATH * 2 - 1);
    key[MAX_PATH * 2 - 1] = 0;
    ToLowerInPlace(key);
    Slot* slot = Find(key);
    return slot ? slot->value : NULL;
}

// Lower-case, '\\' separators, relative to the game directory ("" for the directory itself);
// NULL when the path is outside it. Caller frees.
wchar_t* RedirectRelativeOf(const wchar_t* path)
{
    wchar_t full[MAX_PATH * 2];
    DWORD len = GetFullPathNameW(path, MAX_PATH * 2, full, NULL);
    if (!len || len >= MAX_PATH * 2)
        return NULL;
    ToLowerInPlace(full);
    while (len > 0 && full[len - 1] == L'\\')
        full[--len] = 0;
    if (len + 1 == s_gameDirLen && wcsncmp(full, s_gameDirLower, len) == 0)
        return _wcsdup(L"");
    if (len <= s_gameDirLen || wcsncmp(full, s_gameDirLower, s_gameDirLen) != 0)
        return NULL;
    return _wcsdup(full + s_gameDirLen);
}
