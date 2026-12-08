# Building and developing

x86-64 build of SMT1 (PlayStation 1, SLPS_031.70) from asm2c translations of the game and native replacements
of the PsyQ libraries over SDL3 and SDL GPU. Design: [docs/design.md](design.md).

## Setup

Needs the .NET 11 SDK (`~/.dotnet`, `export PATH=$HOME/.dotnet:$PATH`), clang-23 with lld-23, compiler-rt and llvm-23-dev
(the ptr32 marker and pass build against it), ninja, the development headers SDL3 uses on Linux (X11, Wayland,
PipeWire, PulseAudio, ALSA, libudev, dbus), and under WSL Mesa dzn for Vulkan.

```
dotnet tools/setup.cs     # CMake 4.5.1 into tools/cmake, SDL3 into tools/sdl3, C# tools published to tools/bin
```

## Where things are

- SDL3 3.4.16: built from source by `dotnet tools/setup.cs` into `tools/sdl3` (Linux, `SMT_SDL3`) and
  `tools/sdl3-mingw` (Windows), linked statically. Redux: source and binary in `~/src/pcsx-redux` (branch smt-trace, `pcsx-redux`).
- Built C# tools: `tools/bin` (`dotnet tools/setup.cs`; `export PATH=$HOME/.dotnet:$PATH`).
- Tool settings (paths, lanes, extra arguments) are command-line options, listed in each tool's header (`tools/driver.cs`, `tools/verify.cs`); the tools read no environment variables of their own.
- Work data (catalog, runtime traces, sweep runs, Redux recordings): `~/.local/state/smt-decomp-work` (`--work` of the driver).
- Disc files and IDA input: `$IDA_INPUT`. The IDB (`combined.i64`) is on Windows under the folder above `$IDA_INPUT`, reached through the IDA MCP, not opened from Linux.

## Disc

`build disc` extracts the files the port reads from the retail image (raw 2352 or 2048 byte sectors), checks the
EXE and DATA.BIN hashes and writes `SYSTEM.CNF`, `SLPS_031.70`, the overlays `data000N.bin`, `DATA.BIN`, the 7 movies
(`*.STR`, 2336-byte mode 2 sectors: the raw sector without sync and header) and `manifest.tsv` (sector size in its
`sector` column):

```
tools/bin/build disc DISC_IMAGE.bin build/disc
```

## Build and test

```
tools/bin/cmake --preset linux64-debug        # also linux64-tsan, linux64-release, linux64-check (access check)
tools/bin/cmake --build --preset linux64-debug
tools/bin/ctest --preset linux64-debug
tools/bin/ctest --preset linux64-debug -L unit   # labels (tests/CMakeLists.txt): unit, game, data, crash, slow
tools/bin/verify                                  # release, debug, replay, Windows tests, package; skips unchanged steps
tools/bin/verify --tsan                           # also the tsan threads subset; use it for threading changes
tools/bin/verify --full                           # release check: every step, tsan all tests, --force
```

Configure runs `tools/bin/data write` and `data layout` over the IDB export (`SMT_EXPORT`, default
`~/.local/state/smt-decomp-work/data/port/export`) and the disc files (`SMT_DISC`, default `build/disc`) into
`build/<preset>/data`. The build writes the driver's tables (`build/<preset>/driver/catalog_tables.h`, `tools/bin/sweep
header`) from the game catalog (`SMT_CATALOG`, default `~/.local/state/smt-decomp-work/data/catalog`). ctest runs the config, memory, vblank and ptr32 tests (doctest, fetched to `build/deps` at
configure), the data check (`data check` over the linked `kichijoji`) and the boot test: `kichijoji --headless --frames=120`
must report 120 frames, 240 vblanks and none dropped.

Configure also runs `tools/bin/asm2c` into `build/<preset>/asm2c`. In the release preset ctest runs `replay` over
`SMT_VECTORS` (default `~/.local/state/smt-decomp-work/data/port/vectors/vectors.bin`, about 30 minutes):

```
build/linux64-release/replay [-j JOBS] VECTORS OUT [NAME...]    # OUT/results.tsv, OUT/functions.tsv
```

## Windows

`dotnet tools/setup.cs` also fetches llvm-mingw and builds SDL3 with it. From WSL or Linux:

```
tools/bin/cmake --preset win64-release
tools/bin/cmake --build --preset win64-release
tools/bin/cmake --build --preset win64-release --target package    # build/win64-release/package: exe, README, licenses
tools/bin/verify windows-tests [DIR]                                 # unit tests and a boot on the Windows host (WSL interop)
```

Copy the package folder to Windows and run `kichijoji.exe`. The package holds no game data: the first start sets up
`data/` from a disc image beside the exe or from `--setup=IMAGE [--patch=FILE]` (docs/packaging.md).

## Run

```
build/linux64-release/kichijoji [--headless] [--frames=N] [--scale=N] [--disc=DIR] [--setup=IMAGE [--patch=FILE]] [--script=FILE] [--dump-frame=N[,N...]]
    [--dump-screen] [--dump-window[=WxH]] [--write-dump=FILE] [--write-dump-from=N] [--play-dump=FILE] [--play-until=N] [--cut-dump=FILE]
    [--settings=FILE] [--GROUP.KEY=VALUE]
```

`--load-autosave` boots into the last autosave (docs/settings.md "Autosave"). `--headless` runs without a window, with vblanks as fast as the game thread waits; `--frames=N` ends after N
frames; `--scale=N` sets the window size (`--display.scale=N`). `--disc=DIR` names the disc files (default
`SMT_DISC`); `--setup=IMAGE` extracts them there first from a disc image, with `--patch=FILE` the English patch applied
to the Japanese image; `--dump-data=FILE` writes the game data after the startup fill and exits (the `data` test). Settings (docs/settings.md) come from `settings.toml`
beside the executable, written with the defaults and each setting's description on the first windowed run and applied
again when it changes; `--settings=FILE` reads another file, and `--GROUP.KEY=VALUE` overrides one setting for the run
without writing it. Headless runs read no settings file unless given `--settings`. Windowed runs pace vblanks by the host clock at 59.826 Hz. Under WSL the
window needs `DISPLAY=:0`, `WAYLAND_DISPLAY=wayland-0` and `XDG_RUNTIME_DIR`. The debug build reports leaks
inside the Vulkan driver at exit; run it with `ASAN_OPTIONS=detect_leaks=0`. `--script=FILE` runs a driver
script (`driver/README.md`) and writes its result lines to `result.txt`; `--dump-frame` writes VRAM to
`vram-N.bin` after each listed frame (`A-B` lists a range), at 1x whatever the internal scale, and with `--dump-screen`
the frame shown to `screen-N.png` at the internal scale, with `--dump-window` as the window shows it at `display.scale` (`--dump-window=WxH`: a window of that size) to
`window-N.png`. `--render.internal_scale=N` (1-8) draws at N times the PS1's
resolution, `--render.dithering=off` draws in true colour without the dither pattern,
`--render.geometry_precision=subpixel` draws 3D corners at the GTE's sub-pixel positions and `--render.texture_filtering=bilinear` smooths
3D textures (neither in dump play). `--display.brightness=N` (50-200 %), `--display.overscan_crop=safe_area` and
`--display.screen_filter=sharp_bilinear` change only the window's picture; `--display.screen_filter=crt` draws it as
a CRT (Real CRT Phosphor by gunkun, license in `src/shaders/crt/`) with `display.crt_mask` and
`display.crt_curvature`. The `phase-*` tests run the
scripts in `SMT_PHASES` (default `~/.local/state/smt-decomp-work/data/port/phases/redux`) against Redux's VRAM.

GPU dumps (PCSX-Redux's format): `--write-dump=FILE` records the game's GPU traffic, from boot or after
frame `--write-dump-from=N`. `--play-dump=FILE` plays a dump instead of the game (headless; `--dump-frame` then counts
vsyncs); `--play-until=N` stops after GP0 command N, writes `vram-command-N.bin` and with `--cut-dump=FILE` the dump
cut there. `tools/redux_gpudump.lua` records and plays dumps in Redux, `tools/bin/gpudump compare` counts differing
pixels per vsync and `gpudump bisect` finds the first command that differs (see the tool's header). Pixels one 5-bit
step apart are Redux's dither and blend order; `compare`'s `over_step` column and `bisect --over-step`
leave them out.

| Path | Holds |
|---|---|
| `include/`, `src/` | Config, game data section (`memory`), vblank clock, display, GPU device, window (platform), the root (`main.cpp`, `runtime.cpp`), the services (`cd`, `pad`, `card`, `spu`) and the native bodies of replace.tsv rows under their IDB names and prototypes (in the unit of their service, `bios.cpp` for the BIOS, `libc.c` for names libc defines; `patch.c`) |
| `cmake/` | `ptr32tools.cmake`: builds the ptr32 marker and pass, defines the marking launcher |
| `tests/` | every test, registered in `tests/CMakeLists.txt`; doctest units, `*.cmake` game-run checks; `ptr32_game.c` is a marked unit |
| `tools/` | `setup.cs`, `build.cs` (disc extraction, `link-game`, `package`), `asm2c.cs` (game code translation, replay vectors), `ptr32cc.cs` (compiler launcher for marked C), `data.cs` (game data blocks, layout asserts, linked data check), `framediff.cs`, `audiodiff.cs` and `gpudump.cs` (VRAM, audio and GPU dump comparisons with Redux), `sweep.cs` (the driver's catalog tables, sweep id lists and coverage; `driver/sweeps.md`), `driver.cs` (Redux and port runs, lanes, sweeps, result tables), `bench.cs` (headless, windowed and WPR timing of the scenes in `tools/bench/scenes.tsv`), `primitive_match.cs` (primitive identity across frames, docs/settings.md), `ptr32/` (marker, pass, accepted pointer results), `ida/export.py` (read-only IDB export for the data writer and asm2c), `verify.cs` (build and test every preset, Windows tests, package; `dotnet publish tools/verify.cs -o tools/bin`; default skips tsan, `--tsan` for thread changes, `--full` for a release check) |
| `res/` | `icon/`: the application icon (SVG, ICO, PNG; CC0) |
| `driver/` | The in-game test driver, its scripts and the Redux build (`driver/README.md`) |
| `docs/` | Design and plan |

## IDB export

The IDB export runs one part at a time, read only (`segments`, `functions`, `names`, `pointers`, `jumptables`,
`types`), into a Windows temp directory created first, then copied to the export directory:

```
(echo 'PART = "names"'; echo 'OUT_DIR = r"C:\Temp\smt-port-export"'; cat tools/ida/export.py) > build/ida/run.py
python3 ~/.claude/skills/ida-instances/scripts/ida.py --timeout 240 py 13338 build/ida/run.py
```
