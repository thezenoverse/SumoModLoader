// Minimal UTF-8 INI reader matching the format Rutai Mod Manager writes
// (cpkredir.ini, ModsDB.ini, mod.ini). Values may be wrapped in double quotes.
#include "loader.h"

typedef struct IniEntry
{
    wchar_t* section;
    wchar_t* key;
    wchar_t* value;
} IniEntry;

struct Ini
{
    IniEntry* entries;
    int count;
    int capacity;
};

static wchar_t* DupRange(const wchar_t* begin, const wchar_t* end)
{
    while (begin < end && iswspace(*begin)) begin++;
    while (end > begin && iswspace(end[-1])) end--;
    if (end - begin >= 2 && begin[0] == L'"' && end[-1] == L'"')
    {
        begin++;
        end--;
    }

    size_t len = (size_t)(end - begin);
    wchar_t* out = (wchar_t*)malloc((len + 1) * sizeof(wchar_t));
    if (!out)
        return NULL;
    memcpy(out, begin, len * sizeof(wchar_t));
    out[len] = 0;
    return out;
}

static void Add(Ini* ini, const wchar_t* section, wchar_t* key, wchar_t* value)
{
    if (ini->count == ini->capacity)
    {
        int newCap = ini->capacity ? ini->capacity * 2 : 64;
        IniEntry* grown = (IniEntry*)realloc(ini->entries, (size_t)newCap * sizeof(IniEntry));
        if (!grown)
        {
            free(key);
            free(value);
            return;
        }
        ini->entries = grown;
        ini->capacity = newCap;
    }

    IniEntry* e = &ini->entries[ini->count++];
    e->section = _wcsdup(section ? section : L"");
    e->key = key;
    e->value = value;
}

Ini* IniLoad(const wchar_t* path)
{
    HANDLE file = Real_CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return NULL;

    DWORD size = GetFileSize(file, NULL);
    if (size == INVALID_FILE_SIZE || size > 16 * 1024 * 1024)
    {
        CloseHandle(file);
        return NULL;
    }

    char* bytes = (char*)malloc(size + 1);
    DWORD read = 0;
    if (!bytes || !ReadFile(file, bytes, size, &read, NULL))
    {
        free(bytes);
        CloseHandle(file);
        return NULL;
    }
    CloseHandle(file);
    bytes[read] = 0;

    // Skip UTF-8 BOM
    const char* text = bytes;
    int textLen = (int)read;
    if (textLen >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF)
    {
        text += 3;
        textLen -= 3;
    }

    UINT codePage = CP_UTF8;
    int wideLen = MultiByteToWideChar(codePage, MB_ERR_INVALID_CHARS, text, textLen, NULL, 0);
    if (wideLen <= 0)
    {
        // Not valid UTF-8; fall back to the system code page.
        codePage = CP_ACP;
        wideLen = MultiByteToWideChar(codePage, 0, text, textLen, NULL, 0);
    }

    wchar_t* wide = (wchar_t*)malloc(((size_t)wideLen + 1) * sizeof(wchar_t));
    if (!wide)
    {
        free(bytes);
        return NULL;
    }
    MultiByteToWideChar(codePage, 0, text, textLen, wide, wideLen);
    wide[wideLen] = 0;
    free(bytes);

    Ini* ini = (Ini*)calloc(1, sizeof(Ini));
    if (!ini)
    {
        free(wide);
        return NULL;
    }

    wchar_t* section = _wcsdup(L"");
    wchar_t* line = wide;
    while (line && *line)
    {
        wchar_t* next = wcschr(line, L'\n');
        wchar_t* end = next ? next : line + wcslen(line);
        if (end > line && end[-1] == L'\r')
            end--;

        wchar_t* p = line;
        while (p < end && iswspace(*p)) p++;

        if (p < end && *p == L'[')
        {
            wchar_t* close = p + 1;
            while (close < end && *close != L']') close++;
            free(section);
            section = DupRange(p + 1, close);
        }
        else if (p < end && *p != L';' && *p != L'#')
        {
            wchar_t* eq = p;
            while (eq < end && *eq != L'=') eq++;
            if (eq < end)
                Add(ini, section, DupRange(p, eq), DupRange(eq + 1, end));
        }

        line = next ? next + 1 : NULL;
    }

    free(section);
    free(wide);
    return ini;
}

const wchar_t* IniGet(const Ini* ini, const wchar_t* section, const wchar_t* key)
{
    if (!ini)
        return NULL;

    // Last definition wins, like most INI readers.
    for (int i = ini->count - 1; i >= 0; i--)
    {
        const IniEntry* e = &ini->entries[i];
        if (e->key && e->section && _wcsicmp(e->section, section) == 0 && _wcsicmp(e->key, key) == 0)
            return e->value;
    }
    return NULL;
}

int IniGetInt(const Ini* ini, const wchar_t* section, const wchar_t* key, int fallback)
{
    const wchar_t* v = IniGet(ini, section, key);
    if (!v || !*v)
        return fallback;
    if (_wcsicmp(v, L"true") == 0)
        return 1;
    if (_wcsicmp(v, L"false") == 0)
        return 0;
    return _wtoi(v);
}

void IniFree(Ini* ini)
{
    if (!ini)
        return;
    for (int i = 0; i < ini->count; i++)
    {
        free(ini->entries[i].section);
        free(ini->entries[i].key);
        free(ini->entries[i].value);
    }
    free(ini->entries);
    free(ini);
}
