# Kichijoji: a native PC port of SMT1 (PlayStation 1)

A Windows and Linux port of SMT1 (PlayStation 1), the 2001 release. The game's code is translated to C and
runs as a native program. Text is in Japanese, or in English with the fan translation.

You need your own copy of the game. No game data is included.

Status: 0.1 public beta.

## Features

Graphics
- Internal resolution up to 8x (1080p, 1440p, 4K)
- Sub-pixel 3D precision, texture filtering, true colour without dithering
- Frame interpolation up to the display's refresh rate, with no added delay
- Widescreen (16:9 and 21:9) with a field of view setting
- CRT filter with a strength setting
- Starts borderless at the largest size that fits the display; Alt+Enter switches to a window
- Aspect ratio, overscan crop, brightness

Gameplay
- Battle, text and movement speed settings, including skipping battle animations
- Retry a lost battle
- Save states on a hotkey or gamepad button combination
- Autosave on every room change, loaded from the title's LOAD GAME list
- Difficulty: easy, normal, expert, or custom damage, EXP, macca and encounter rate
- Bug fixes in two groups: game-breaking bugs and bugs that change game behaviour
- Rumble

Controls and options
- Keyboard and every connected gamepad at the same time, rebindable, with controller hotplug
- All settings in the game's CONFIG menu, also from CONFIG on the title screen
- QUIT GAME on the title screen and in the system menu; closing the window asks first
- One executable for both languages; the language follows the disc
- English subtitles in movies, from the English patch
- An "original" preset that plays like the PlayStation 1 game

Setup and updates
- First-run setup: finds the disc image (.cue/.bin, .chd, .ecm, .zip, .7z), applies the English patch from a
  .xdelta (or a .zip or .7z holding one), builds the game data
- Automatic updates, signed, with a prompt to restart
- Crash reports, on by default, asked on the first start

## Beta

Release notes and known issues: [docs/release-notes-0.1.1.md](docs/release-notes-0.1.1.md), [docs/release-notes-0.1.md](docs/release-notes-0.1.md). Report bugs with the
[bug report form](https://github.com/tge-was-taken/kichijoji/issues/new?template=bug_report.yml) and ask for changes with the
[feature request form](https://github.com/tge-was-taken/kichijoji/issues/new?template=feature_request.yml). Attach kichijoji.log: it is in the logs folder next to
the game, or in `~/.local/state/kichijoji/logs` for the AppImage.

## System requirements

| | Windows | Linux |
|---|---|---|
| OS | Windows 10 or 11, 64-bit | 64-bit x86 distribution with glibc 2.35 or later (Ubuntu 22.04 or newer) |
| Graphics | A graphics card with Direct3D 12 or Vulkan | A graphics card with Vulkan |
| Storage | 120 MB (30 MB port, 90 MB game files) | 120 MB (30 MB port, 90 MB game files) |
| Game | SMT1 (PlayStation 1), Japanese release (SLPS-03170) as a .cue/.bin, .chd or .ecm image, plain or in a .zip or .7z (not RAR). For English, the English patch v1.1 (.xdelta, applied on first start) or an already patched image | Same |
| Input | Keyboard, or any gamepad SDL supports | Same |

The game checks these on start and during setup, and says what is missing. Setup checks the disc against the known
good copy (the Redump dump of SLPS-03170, or it with the English patch): the English patch needs that exact copy;
without the patch, another copy can still be used after a warning. After setup it checks every game file it wrote.

macOS support is planned.

## Controls

Defaults; change them in settings.toml next to the game.

| PlayStation 1 | Keyboard | Gamepad |
|---|---|---|
| D-pad | Arrow keys | D-pad or left stick |
| Cross | X | A (bottom face button) |
| Circle | Z | B (right face button) |
| Triangle | S | Y (top face button) |
| Square | A | X (left face button) |
| L1, R1 | Q, W | Shoulder buttons |
| L2, R2 | E, R | Triggers |
| Start | Enter | Start |
| Select | Right Shift | Back |
| Save state | F5 | Hold Select + L2 |
| Load state | F8 | Hold Select + R2 |
| Window or borderless | Alt+Enter | |

## Credits

- English translation patch v1.1: translation by Tom; hacking and programming by Fothsid; title screen logo by
  FlashPV; special thanks to Gemini
- CRT filter: Real CRT Phosphor v1.4.3 by gunkun, ported to HLSL (non-commercial use with credit, see
  `src/shaders/crt/LICENSE.txt`)
- [PCSX-Redux](https://github.com/grumpycoders/pcsx-redux): reference behaviour, test recordings, and the sound
  interpolation, noise and envelope tables in the SPU code
- [psx-spx](https://github.com/psx-spx/psx-spx.github.io) by nocash and contributors: hardware documentation
- [ps1dev standards](https://github.com/ps1dev/standards): GPU dump format
- Raikaru's SMT1 (PlayStation 1) decompilation: function names and types used as a cross-check
- Libraries: [SDL3](https://libsdl.org) (zlib), [toml++](https://github.com/marzer/tomlplusplus) by Mark Gillard
  (MIT), [RmlUi](https://github.com/mikke89/RmlUi) (MIT), [FreeType](https://freetype.org) (FreeType License;
  portions copyright The FreeType Project, all rights reserved), Terminus font (SIL OFL 1.1), XZ Embedded (0BSD),
  [libchdr](https://github.com/rtissera/libchdr) (BSD-3-Clause) with miniz (MIT), zstd (BSD-3-Clause) and dr_flac
  (public domain), the [LZMA SDK](https://www.7-zip.org/sdk.html) (public domain),
  [sentry-native](https://github.com/getsentry/sentry-native) (MIT) and Crashpad (Apache-2.0) for crash reports.
  Build only: SDL_shadercross with DirectXShaderCompiler and SPIRV-Cross, llvm-mingw, doctest
- Thanks to the PS1 emulation and reverse-engineering community

This project is not affiliated with the game's publisher.

## License

Own code and documents: CC0-1.0. `src/spu.cpp` is GPL-2.0-or-later (its tables come from PCSX-Redux), so
the program as a whole is GPL-2.0-or-later while it includes that file. The CRT filter in `src/shaders/crt/`
is non-commercial. Game code and data are not licensed by this project; the files are listed in
[LICENSE](LICENSE). Third-party components: [NOTICE](NOTICE) and `LICENSES/`.

## Developers

Building, testing and design: [docs/building.md](docs/building.md).
