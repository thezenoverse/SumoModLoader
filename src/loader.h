#pragma once

#define WIN32_LEAN_AND_MEAN
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>
#include <stdarg.h>

#define SML_VERSION_STRING L"1.2.0"

// Folder inside each mod (and include directory) that mirrors the game's own Data folder.
#define SML_DATA_FOLDER L"Data"

// ----- INI -----
typedef struct Ini Ini;
Ini* IniLoad(const wchar_t* path);
const wchar_t* IniGet(const Ini* ini, const wchar_t* section, const wchar_t* key);
int IniGetInt(const Ini* ini, const wchar_t* section, const wchar_t* key, int fallback);
void IniFree(Ini* ini);

// ----- Logging -----
void LogInit(const wchar_t* type, const wchar_t* filePath);
void Log(const wchar_t* fmt, ...);

// ----- Redirection table -----
void RedirectInit(const wchar_t* gameDirectory);
// Adds every file under `directory` to the table, keyed by `prefix` + its path relative to
// `directory` (e.g. directory "<mod>\\Data", prefix "Data" -> "Data\\foo.toc").
// Files already present (from a higher-priority source) are kept.
int RedirectAddDirectory(const wchar_t* directory, const wchar_t* prefix);
size_t RedirectCount(void);
// Returns a newly allocated full path if `path` (relative or absolute) points inside the game
// directory and a mod provides a replacement; otherwise NULL. Caller frees with free().
wchar_t* RedirectResolveW(const wchar_t* path);
void RedirectForEach(void (*callback)(const wchar_t* key, const wchar_t* value, void* context), void* context);
// Replacement for a path relative to the game directory (any case, '/' or '\\'), or NULL.
const wchar_t* RedirectFindRelative(const wchar_t* relative);
// Lower-case path relative to the game directory ("" for the directory itself), NULL if outside.
wchar_t* RedirectRelativeOf(const wchar_t* path);

// ----- Virtual directories (vfs.c) -----
// The game builds a cache of its folder by listing it (FindFirstFileExA); mod files are merged
// into those listings so the game sees them as if they were unpacked into its Data folder.
void VfsBuild(void);
int VfsIsDirectory(const wchar_t* path);   // a folder that only exists through mods
HANDLE WINAPI Vfs_FindFirstFileExA(LPCSTR name, FINDEX_INFO_LEVELS level, LPVOID data, FINDEX_SEARCH_OPS op, LPVOID filter, DWORD flags);
BOOL WINAPI Vfs_FindNextFileA(HANDLE find, LPWIN32_FIND_DATAA data);
BOOL WINAPI Vfs_FindClose(HANDLE find);
extern HANDLE (WINAPI* Real_FindFirstFileExA)(LPCSTR, FINDEX_INFO_LEVELS, LPVOID, FINDEX_SEARCH_OPS, LPVOID, DWORD);
extern BOOL (WINAPI* Real_FindNextFileA)(HANDLE, LPWIN32_FIND_DATAA);
extern BOOL (WINAPI* Real_FindClose)(HANDLE);

// ----- Game file system (gamefs.c) -----
// Files inside the game's .toc packages are looked up before loose files; files a mod provides
// are hidden from the packages so the game reads the loose (redirected) copy instead.
int GameFsInstall(void);   // 1 once installed (retry until the game's code is unpacked)

// ----- Hooks -----
extern HANDLE (WINAPI* Real_CreateFileW)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
void HooksResolveReal(void);
void HooksInstall(void);
void HooksPatchAllModules(void);

// ----- Mods -----
void ModsEnsureLoaded(void);   // loads mod DLLs (once) and runs their Init/PostInit

// Passed to a mod DLL's optional `void Init(SumoModInfo* info)` / `void PostInit(SumoModInfo* info)`
// exports (cdecl). Fields may be added at the end in future versions; check Version/Size.
typedef struct SumoModInfo
{
    int Size;                    // sizeof(SumoModInfo)
    int Version;                 // 1
    const wchar_t* ModDirectory; // folder containing the mod's mod.ini
    const wchar_t* GameDirectory;
    const wchar_t* ModsDbPath;   // full path to ModsDB.ini
} SumoModInfo;
