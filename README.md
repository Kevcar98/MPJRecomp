# MPJ Recomp

A static recompilation of MPJ 2.2.0 (Nintendo Switch) to Windows x64.

This repository holds **no game code, no game data and no keys**. The recomp is built on your PC from **your own copy**
of the game: the translator reads your copy, writes C, and compiles it with the toolchain that comes with the release.

Not affiliated with or endorsed by Nintendo. You need to own the game.

## How to play

You need:
- Your own copy of MPJ with update **2.2.0**, dumped from your own Switch and **extracted**: a
  folder with `exefs` and `romfs` in it. Packaged files (NSP, XCI, NUP) are not read; this project never asks for
  or uses keys.
- Windows 10 or 11, x64, a GPU with Vulkan 1.3, about 3 GB free while building (about 0.5 GB stays).

Unzip the release (`MPJRecomp-vX.Y.Z-Windows-x64.zip`) and start `MPJRecomp.exe`. The first time (and after each new
release) a small window asks for your extracted game folder and builds it with a progress bar (15 to 60 minutes), then
Play.
After that, `MPJRecomp.exe` starts the game straight away. From a command prompt the same works without the window:

```
MPJRecomp.exe --prepare --game "D:\path\to\your\extracted\game"
MPJRecomp.exe
```

The game is built into `recompdata\` beside the program.
Everything the game writes (saves, settings, logs) stays in `recompdata\work\`: saves in `save\`, settings in
`mpj.ini` and `config\`, logs in `run\`.

## What is in here

| Folder | What |
|---|---|
| `translation/` | The translator (Python, standard library only): loader (reads the game's modules), analysis (finds functions), lifter (AArch64 to C) |
| `system/` | The system layer: `mpj.exe`, `mpjrt.dll` (kernel calls, services, memory, threads, the console SDK functions it replaces) |
| `graphics/` | The graphics layer (NVN on Vulkan), from Witch Time (see `graphics/wt/UPSTREAM.md`) |
| `input/`, `audio/` | Controllers (SDL3) and audio |
| `builder/` | `MPJRecomp.exe` (builds and plays), `setup.py` (the build from the player's copy) |
| `tools/` | Developer tools (key check, release packaging, emulator comparison, online play helpers) |
| `docs/` | Playing online between two PCs, remote play |

The game's own functions and data are never named in the source: they are found in your copy at build time by a hash
of the name or of the function's bytes (`translation/lifter/hlekeys.py`, `system/hle/overrides.txt`).

## Building from source (developers)

Needs: [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) (x86_64), CMake, Ninja, the Vulkan SDK (headers and
`vulkan-1.lib`), SDL3 (mingw devel package), Python 3, and optionally glslang 16.2.0 built static with llvm-mingw
(otherwise the Vulkan SDK's glslang DLLs are used).

1. Copy your paths into `mpj_paths.ini` at the repo root (not tracked):
   ```
   dump = D:\path\to\your\extracted\game
   work = D:\path\to\a\work\folder
   tools = D:\path\to\tools          ; llvm-mingw\, SDL3\, glslang-16.2.0\
   path = C:\path\to\cmake\bin;C:\path\to\ninja
   ```
2. Configure and build the runtime:
   `cmake -G Ninja -S system -B <work>\build\system -DCMAKE_TOOLCHAIN_FILE=<repo>\cmake\llvm-mingw.cmake`, then
   `cmake --build <work>\build\system`.
3. Translate and build the game modules: `python -m translation.loader`, `python -m translation.analysis`,
   `python -m translation.lifter emit` (each with `--dump` / `--work` or from `mpj_paths.ini`), then
   `ninja -C <work>\gen`.
4. Run: `<work>\gen\bin\mpj.exe`.

`tools\make_release.ps1 -Zip` assembles the release (the builder, the runtime built here, the toolchain).

## Licence

GPL-3.0-or-later (see `LICENSE`). Code from other projects and its licences: `THIRD_PARTY.md`.
