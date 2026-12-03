# Persona 1 PC Recomp

Static recompilation of the 1999 Japanese Windows port of *Megami Ibunroku Persona*
(ASCII, `Persona.exe`) into portable C, running on SDL3 instead of DirectX 6 and DirectShow.

https://github.com/Dagxs/Persona-1-PC-Recomp

Inspired by [persona-digital-collection-recomp](https://github.com/ACR-GD/persona-digital-collection-recomp),
which does the same for the Persona Digital Collection disc; the recompiler and runtime here are
written from scratch.

**No game code or data is included.** The C code is generated from your own copy of the
Japanese Windows release (the disc with `acc\persona\Program\Persona.exe`), and the game data is
read from your disc.

## Disclaimer
This project is mostly Claude doing the work. I am just directing it and testing and there is still heaps to do so please be patient. I don't claim to be an expert I mainly wanted a good way to play the PC port of Persona 1 for myself and figured others may benefit from this too.

If anyone has any problems with that I completely understand, the ps1 version with an emulator still is the best way to play the game entirely, again this is mainly for my personal enjoyment but I see the value it could bring to others too if I share it here.

This is an unofficial fan project, not affiliated with or endorsed by Atlus, SEGA or ASCII.

## Build
Needs Python 3 with `pefile` and `capstone`, clang, CMake, Ninja and SDL3
(on Windows: MSYS2 `mingw-w64-clang-x86_64-sdl3`; on Linux: your distribution's `sdl3` package).

    python -I tools/extract_disc.py "path/to/Persona.cue" data/cd     # disc files + data/Persona.exe
    python -I tools/recomp.py data/Persona.exe gen                    # x86 -> C
    cmake -S . -B build -G Ninja -DCMAKE_C_COMPILER=clang
    cmake --build build
    play.bat                                                          # or ./build/persona1.exe

On Linux, build into `build-linux` (so one folder can hold both builds) and start it with `play.sh`:

    cmake -S . -B build-linux -G Ninja -DCMAKE_C_COMPILER=clang
    cmake --build build-linux
    ./play.sh

Both builds read the same `data/` and share the same `save/` folder. On Linux the game's file
names are matched without regard to case, as on Windows, and the Discord status reaches the
Discord app through its socket in `$XDG_RUNTIME_DIR`.

`extract_disc.py` accepts a `.cue`, a raw `.bin` or an `.iso`; `recomp.py` needs the extracted
`Persona.exe`.

## Installing the game files
The disc never has to be mounted. The game reads its files from a `data/` folder: the one in the
working directory or next to the program if present (as after the build steps above), otherwise
a per-user folder (`%APPDATA%\Persona1Recomp\Persona1\` on Windows,
`~/.local/share/Persona1Recomp/Persona1/` on Linux). If no game files are
found, the launcher offers **Install from disc image...**: pick your `.cue`, `.bin` or `.iso` and
it copies the disc's files there (about 630 MB) after checking that its `Persona.exe` is the
version the build was made from. Without a window: `persona1.exe --install path/to/disc.cue` (`persona1 --install ...` on Linux).
Saves and `settings.ini` go in the matching `save/` folder.

## What works
- The whole game boots and plays from the intro movies through the title screen into the story.
- Graphics: DirectDraw and Direct3D 5 (`IDirect3D2`, HAL device) on a software rasterizer with
  exact edge rules, z-buffer, perspective-correct textures, colour keys and blend modes.
- Sound: every BGM and sound effect (MP3 files played through DirectShow) via minimp3.
- Movies: the MPEG-1 `.STR` movies (DirectShow multimedia streams) via pl_mpeg, with sound.
- Keyboard and SDL gamepads, a launcher and an in-game options menu.

## Launcher and options
A settings screen opens before the game (Play / Quit), and the same menu opens in game with **F10**
or the controller's Home/Guide button (the game pauses). Settings: fullscreen or window, window size
1x-4x, internal resolution 1x-4x, fill-screen or pixel-perfect integer scaling, sharp or smooth
filtering, VSync, controller layout (Western / Japanese), master volume, language (English once
installed), English text speed and whether to show the launcher. They are saved in `save/settings.ini`.

## Controls
Keyboard (the game's own defaults): numpad 8/2/4/6 move, S confirm, Z cancel, W / A the other face
buttons, numpad 7/1/9/3 shoulder buttons, numpad 0 / numpad . select / start. Arrows, Enter
(confirm) and Esc (cancel) also work. Alt+Enter toggles fullscreen.

Gamepad (any SDL-supported controller): D-pad or left stick moves; bottom face button confirms,
right face button cancels, top = triangle, left = square, bumpers/triggers = L1/R1/L2/R2,
Back/Start = select/start. The Japanese layout (right button confirms) is in the options menu.

## English translation
The English text comes from the PS1 fan translation
[ayla6/megami-ibunroku-persona-translation](https://github.com/ayla6/megami-ibunroku-persona-translation)
(MIT), a port of the PSP script, included as the submodule `third_party/persona-translation`
(`git clone --recursive`, or `git submodule update --init`).

**Players need nothing extra:** `assets/english.p1patch` holds the English text as a patch against
your own disc's files (only new data plus "copy from the original" instructions, no game data),
and the game applies it to the installed files at startup. Pick **Language: English** in the
launcher. Covered so far: the story dialogue (all four script files, ~7,300 text boxes), drawn by
a variable-width text engine (`runtime/vwf.c`) of the same design as the PS1 translation's, with
an English text speed option, and English subtitles on the voiced story movies. Still Japanese:
menus, items, skills, battles, dungeons, demon talk.

**Regenerating the patch** (after a translation update):

    python tools/install_english.py third_party/persona-translation data/cd data/en
    python tools/make_en_patch.py data/cd data/en assets/english.p1patch

## Status
- [x] Function discovery without relocations (~26k functions, 83% of .text)
- [x] x86 -> C emitter (integer, x87, string ops, switch tables) with patch points
- [x] Win32 runtime: kernel32, guest threads, files with a virtual CD drive, user32, registry
- [x] DirectDraw + Direct3D software renderer on SDL3
- [x] DirectShow: MP3 music/effects, MPEG-1 movies
- [x] Gamepads, launcher, in-game options
- [x] Internal resolution 1x-4x (multithreaded rasterizer; 2x runs near full speed, 3x/4x need a fast CPU)
- [x] English story dialogue (variable-width font), shipped as a patch applied on startup
- [ ] English: faster printing (two letters per frame), menus, battles, names, dungeons, subtitles
- [ ] Play-testing beyond the opening

## Debugging
Environment variables: `P1_TRACE=1` logs every Win32 and COM call; `P1_WATCHDOG=secs` reports
where each guest thread is; `P1_HEADLESS=1` runs without a window; `P1_KEYS="frame:vk:down,..."`
scripts key presses; `P1_SHOT=dir` dumps frames; `P1_FRAMES=n` exits after n frames;
`P1_CD` / `P1_SAVE` / `P1_EXE` override paths. Configuring with `-DCMAKE_C_FLAGS=-DP1_WATCHREAD`
adds `P1_WATCH_LO` / `P1_WATCH_LEN`, which report the guest functions that read a memory range.

## Credits and licences
This project's code is under the MIT licence (`LICENSE`). It covers the recompiler and runtime
only: *Persona* and its data belong to their rights holders, and you need your own copy of the game.
- minimp3 (CC0) and pl_mpeg (MIT) in `third_party/`.
- English text and font: the PS1 translation above (MIT); its licence and contributors are copied
  into `data/en/` by the installer.
- The PS1 decompilation [daanhenke/persona-psx](https://github.com/daanhenke/persona-psx) (GPLv3)
  is used only as a reference for understanding the original code; none of it is copied here.
