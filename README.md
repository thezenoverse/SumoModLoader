# Sumo Engine Mod Loader

`dinput8.dll` proxy for **Sonic & All-Stars Racing Transformed** (32-bit, Direct3D 9).
Rutai Mod Manager installs it into the game folder; you normally don't touch it directly.

## Start-up sequence

1. The game loads `dinput8.dll` from its folder.
2. `DllMain` reads `<game>\cpkredir.ini`:
   - `[CPKREDIR] Enabled` – `0` disables everything except the DirectInput forwarding.
   - `[CPKREDIR] ModsDbIni` – path to `ModsDB.ini` (default `mods\ModsDB.ini`).
   - `[CPKREDIR] LogType` – `console` opens a log window, `file` writes `LogFile` (default `SumoModLoader.log`).
3. Every enabled mod (`[Main] ActiveMod0..N` → `[Mods] <id>=<path to mod.ini>`) is indexed.
   Only each include directory's `Data` folder is indexed: `<mod>\<IncludeDirN>\Data\x` replaces
   `<game>\Data\x`. `ActiveMod0` has the highest priority. Within a mod, higher `IncludeDirN` wins.
4. Import tables of the game executable, DLLs in the game folder and the C runtime are patched so
   these calls are served from the index:
   `CreateFileA/W` (read-only opens), `GetFileAttributesA/W`, `GetFileAttributesExA/W`.
   `LoadLibrary*` is hooked too, so modules loaded later are patched as well.
5. Mod DLLs (`[Main] DLLFile=a.dll,b.dll`) load on the game's first `DirectInput8Create`
   call, or 5 seconds after start-up if that hasn't happened yet.
6. `DirectInput8Create`, `DllGetClassObject`, `DllCanUnloadNow`, `DllRegisterServer` and
   `DllUnregisterServer` are forwarded to `System32\dinput8.dll` (SysWOW64 on 64-bit Windows).

   `FindFirstFileExA` / `FindNextFileA` / `FindClose` are hooked too: every folder that holds a
   mod file lists the mod's files and sub-folders, including folders that only exist in mods.

### Unpacked (loose) mods

The game keeps most of its data in packages (`Data\GameAssets.toc` + `.M00`/`.M01`,
`Data\Frontend.toc`, `Data\GameData.toc`), and its file system searches those before loose
files, which is why unpacking the game normally means deleting the `.toc` files. The loader
does it at run time instead, without touching the game's files:

- The game builds a cache of its folder by listing it; mod files are merged into those listings
  (above), so the loose-file device knows about them.
- Every package lookup goes through one function (`0x8F4F60`); a file a mod provides is reported
  as not in the package, so the game falls through to the loose copy, which `CreateFileA` then
  opens from the mod. Folders are left alone.

So a mod holds files exactly where an unpacked game has them, e.g.
`<mod>\Data\localcharacters\alexkidd\alexkidd.cpu.spc`. The hook is only installed when the
executable's code matches the Steam release (it waits for the Steam DRM to unpack it).

## Mod DLL API

All exports are optional and use `cdecl`:

```c
typedef struct SumoModInfo
{
    int Size;                    // sizeof(SumoModInfo)
    int Version;                 // 1
    const wchar_t* ModDirectory; // folder containing mod.ini
    const wchar_t* GameDirectory;
    const wchar_t* ModsDbPath;
} SumoModInfo;

__declspec(dllexport) void Init(SumoModInfo* info);     // after the DLL loads
__declspec(dllexport) void PostInit(SumoModInfo* info); // after every mod's Init ran
```

DLLs load lowest priority first, so higher-priority mods can patch over lower ones.

## Building

```sh
make            # build/SumoModLoader.dll
make install    # refresh ../RutaiModManager/RutaiModManager/Resources/ModLoader/EmbeddedLoaders.zip
                # (the manager's offline fallback; MANAGER_RES=... for another checkout)
```

Requires MinGW-w64 for i686 (`apt install gcc-mingw-w64-i686 zip` on Debian/Ubuntu, or the
`mingw-w64-i686-gcc` package in MSYS2). The DLL links only `kernel32` and `msvcrt`, so players don't need
a Visual C++ runtime for the loader itself.

## Releasing

[Rutai Mod Manager](https://github.com/thezenoverse/RutaiModManager) checks
`releases/latest/download/Loaders.ini` from this repository when it starts. When `LoaderVersion`
differs from the installed `dinput8.dll`'s product version, it shows `LoaderChangelog` (`\n` for a
new line) and offers to download `releases/latest/download/SumoModLoader.dll`. So a release needs
both files, and the versions have to agree:

1. Bump the version in `src/version.rc` (`SML_VER`, `SML_VER_STR`) and `src/loader.h` (`SML_VERSION_STRING`).
2. Set `LoaderVersion` and `LoaderChangelog` in `Loaders.ini`.
3. Commit, then push a tag `v<version>` (for example `v1.1.0`). The Release workflow builds the DLL,
   checks the tag against `Loaders.ini` and `loader.h`, and publishes both files as the release.

Releases (not pushes to `main`) are what players get, so `main` can hold work in progress.
`make install` and a manager commit only refresh the manager's built-in fallback copy.
