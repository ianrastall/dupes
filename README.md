# Dupes

Finds duplicate files on Windows, and moves the ones you pick to the Recycle Bin.

**[Download the latest release](https://github.com/ianrastall/dupes/releases/latest)** for 64-bit Windows 10 (1809 or later) or Windows 11. It installs for your user account only, so it needs no administrator rights. The installer is not signed, so Windows SmartScreen may warn about it.

## What it does

- Compares files by content, not by name or date.
- Reads several files at once, folder by folder, which makes first scans of hard disks several times faster.
- Selects all but the newest or the oldest file of each group in one go, or whatever you tick.

## How it keeps your files safe

- At least one copy in every group always stays.
- Right before a file is moved, it and a copy that stays are checked again. If either changed since the scan, the file is left alone.
- Files are only ever moved to the Recycle Bin. One that doesn't fit there is left where it is.
- Files in the Windows and Program Files folders can't be selected.

## How it is built

| Folder | Contents |
|---|---|
| `include`, `src` | The scanner: a C17 library that only reads |
| `cli` | `dupes`, a command-line front end that only lists duplicates |
| `engine` | C++23: scanning and recycling in the background, and the rules for selecting |
| `gui` | The app: Qt 6 and QML, with view models that are tested without a window |
| `installer` | Inno Setup script, and the staging of Qt and the licences |
| `third_party/blake3` | The official BLAKE3 C code |

A scan groups files by size, then by a BLAKE3 hash of their first and last 64 KiB, and then by a hash of the whole file.

### Scanner, command line and tests

Needs CMake 3.25 or later, Ninja and Clang:

```
cmake --preset release
cmake --build --preset release
ctest --preset release
```

GCC and Visual Studio 2022 or later work too, without the presets. The `recycle` test puts a few temporary files in the real Recycle Bin and removes them again.

### App and installer

In an [MSYS2](https://www.msys2.org) UCRT64 shell:

```
pacman -S mingw-w64-ucrt-x86_64-{clang,cmake,ninja,qt6-base,qt6-declarative}
cmake --preset release -DDUPE_BUILD_GUI=ON
cmake --build --preset release
ctest --preset release
```

With [Inno Setup 6](https://jrsoftware.org/isinfo.php) installed, this makes `build/release/dupes-<version>-setup.exe`:

```
cmake --build --preset release --target installer
```

## Licence

Dupes itself is in the public domain under the [Unlicense](LICENSE). The components below are not covered by it.

## Third-party components

BLAKE3 is included under its own licences, see `third_party/blake3`. The installed app comes with unmodified MSYS2 builds of Qt and other libraries. Their licences are in its `licenses` folder.
