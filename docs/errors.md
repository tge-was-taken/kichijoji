# Error handling

## Rules
1. Every error is shown in the UI in words a player can screenshot: what failed, where in the game, what to do next,
   and the log file's path. Never a silent exit.
2. Every error and warning goes to a text log a player can upload.
3. Crash reports leave the machine only through the Sentry backend in public release builds, when the player leaves them
   on (the default). Every other build, and a public build with them off, writes the report to a file only.

## Kinds of error
| Kind | Examples | Handling |
|---|---|---|
| Startup | disc folder missing, a game file missing, no GPU device or one lacking the renderer's texture formats, Windows older than 10 or glibc older than 2.35, too little free space for setup, TOML malformed | Dialog (RmlUi, `src/dialog.cpp`, in a window of its own) naming the file or device and the fix; exit code 1. Headless and driver runs only log it. A malformed TOML falls back to defaults with a warning instead |
| Recoverable at run time | memory card write fails, audio device lost, gamepad unplugged | Logged; the game goes on (card: the game's own error path, audio: reopen the device, pad: disconnected state) |
| Game fault | a translated function reads or writes outside game memory, `a2cBadRead`, a libc copy or fill (`memcpy`, `strcpy` ...) whose range is not game memory (`a2cCheckRange` names the address), an unknown command in a packet, an abort stub reached | Fatal: crash report (below). Names the game function (IDB name) and the game address |
| Null page access, player run | a game read or write of addresses below 0x10000 (PS1 kernel RAM, not mapped by the port) on the game thread of a run with a window and no `--script` | The read gives 0, the write is dropped, the game goes on. The first access per code site is logged as a warning, written to `null-access-STAMP-N.txt` and, in a public build, sent to Sentry as a warning event. Every other run (headless, driver, soak, sweeps, ctest) treats it as a host fault. Known bugs still get their own fix in patch.c |
| Host fault | SIGSEGV, SIGBUS, SIGILL, SIGFPE, abort, an unhandled C++ exception, a Windows SEH exception | Fatal: crash report |
| Hang | no vblank for 10 s while windowed | Fatal: crash report with every thread's stack |

## Crash report
Written by one unit, `crash.cpp`, the only place that installs handlers (signals and an alternate stack on POSIX,
SetUnhandledExceptionFilter on Windows, std::set_terminate).
- Contents: build id, version and commit, OS, GPU and driver, settings; the fault (kind, address, signal or exception
  code); the stack of the faulting thread with function names (the port's symbols, which are the IDB names for game
  code) and file:line where debug info is present; the game state (scene kind, map and position, event and battle
  state, overlay slots, frame and vblank count); the last 200 log lines.
- Where: `crash-YYYYMMDD-HHMMSS.txt` in the log folder, next to the log.
- Shown: the crash screen, a new process of the same executable (the .AppImage file in an AppImage) started with
  `--crash-pid=PID --crash-screen=REPORT` and the run's arguments, since the crashed process's window and GPU device
  may be broken.
  It opens no log and shows the report's cause and place, the report file name and Restart, Copy report, Open folder and
  Quit as an RmlUi dialog (`src/crash_screen.cpp`). Restart starts the game with the same arguments (less `--crash=`)
  and `--load-autosave`, so it resumes at the last autosave, once the crashed process (PID) has ended and released
  the memory card and save locks (at most 10 s). The crashed process exits right after starting the crash screen. Only a
  player run (a window, no `--script`) starts the crash screen; headless and driver runs exit right after the report.
  Tests: ctest `crash-screen` (an offscreen abort, `--dialog-answer=0` presses Restart, the new run loads the
  autosave); in `tools/bin/verify windows-tests`: `crash-box` (`tests/crash_box.ps1`, a windowed abort: exit 3, the
  crash screen's window visible, Quit ends it), `crash-driver` (a windowed abort under the driver exits within 10 s),
  and each `crash-KIND` run must exit within 30 s.
- The handler is written to work when the heap or the renderer is broken: a preallocated buffer, no allocation in the
  signal path (the crash screen's command line is built at start), the report written first and the crash screen
  started after.

## Null page safety net
`crash.cpp`: the fault handler (SIGSEGV, or the vectored handler on Windows) decodes the faulting instruction's ModRM
memory operand, adds the address of `nullZone` (128 KiB of zeros in the executable's .bss, below 4 GiB) to its base
register (or its index register divided by the scale), sets the trap flag and returns. The instruction runs against
`nullZone`; the single step trap (SIGTRAP, EXCEPTION_SINGLE_STEP) puts the register back unless the instruction loaded
it, and clears the bytes a write changed. Instructions without a ModRM operand (string copies, absolute addresses)
still crash. The handler only records the site (atomics); `reportNullAccesses`, called by the window loop, symbolizes,
logs and sends it. Tests: ctest `null-access` (player run, two sites logged once each, reads give 0) and
`crash-nullread` (headless, exit 3); `null-access` and `crash-nullread` in `tools/bin/verify windows-tests`.

## Log
- One logger, `log.cpp`: levels error, warning, info, debug; each line has time, thread and unit. Replaces the scattered
  `std::fprintf(stderr, ...)` calls.
- Written to `kichijoji.log` in the log folder (rotated: the last 5 runs kept) and to stderr.
- Log folder: `logs` beside the executable, created on start. Everything stays beside the exe (portable): no user data
  folder fallback. When the folder is not writable the startup error box says so.
- Error text names the failing call with `__func__`.

## Debug info
- Windows: every build is compiled with `-g -gcodeview` and linked with a PDB, `kichijoji.pdb`, shipped beside `kichijoji.exe`.
  The crash report loads it through DbgHelp (SymInitialize with the exe folder, StackWalk64, SymFromAddr,
  SymGetLineFromAddr64), so stacks have function names and file:line.
- Linux: release builds keep debug info in `kichijoji.debug` (objcopy --only-keep-debug, gnu debuglink) beside `kichijoji`. The
  report names frames with addr2line when it is installed, else dladdr.
- Windows host faults on the game thread (a switched stack) reach the report through a vectored exception handler, which
  runs before the stack is searched for handlers.

## Implementation
Startup and faults: `log.cpp`, `crash.cpp`, startup messages (no disc, wrong file size, log folder not writable, no GPU
device), `--crash=KIND` (segv, abort, fpe, trap, terminate, badread, badwrite; option `SMT_CRASH_TEST`) and the ctests
`crash-*` and `startup-*`. A game fault ends in `abort`, so the cause line is the last error log line.

Run time:
- Hang: a watch thread (`startHangWatch`, windowed runs and `--crash=hang`) reads the vblank count published by the
  vblank thread every 100 ms. When it does not change for `--hang-seconds` (default 10), it writes a crash report whose
  main stack is the game thread's and which lists every other thread ("Other threads"). Linux: SIGUSR2 to each thread
  of `/proc/self/task`, the handler stores a backtrace. Windows: each thread is suspended in turn and walked with
  RtlVirtualUnwind (no allocation while suspended; a fault in the unwind data ends that stack). A game loop that
  still calls VSync is not a hang by this definition. Test: ctest `crash-hang` (`--crash=hang --hang-seconds=3`),
  and `crash-hang` in `tools/bin/verify windows-tests`.
- Memory card: `Card::save` reports a failed write (`CardResult::ioError`, libmcrd result 2), the image is put back
  as it was and the game takes its own error path; the failure is logged. A card file that exists but cannot be read
  leaves the card out (no card, so the game never offers to format it over the file); a short file logs a warning.
  Tests: `card` (failed write, unreadable file).
- Audio: SDL_EVENT_AUDIO_DEVICE_REMOVED calls `Audio::handleDeviceLost`: logs, opens the default device again.
  When that fails the vblanks run on the host clock (the game goes on without sound) and an open is tried every 120
  vblanks. Test: `audio` (dummy driver, a lost device, simulated failed opens).
- Gamepad: removing the gamepad logs a warning and `Pad::setConnected(false)`: PadGetState reports disconnected and the
  port buffer holds 0xFF until a mapped key or a gamepad is used. Test: `pad`. The window events themselves (a real
  unplug) were not exercised.
- Log folder: a windowed run creates `logs/` beside the exe and writes `kichijoji.log` there (checked on Linux and, by
  `tools/bin/verify windows-tests`, on Windows). A headless run creates none unless `--log-dir` is given; that is by design
  (tests and tools run headless from any folder), so the headless Windows test runs leave no `logs/`.

## Sentry
- sentry-native 0.17.7 with the crashpad backend, linked statically only in public release builds
  (`SMT_PUBLIC_RELEASE`, the tag builds of the release workflow); `crashpad_handler` ships beside kichijoji. tools/setup.cs
  builds both into tools/sentry and tools/sentry-mingw.
- Choice: the first start asks on the ONLINE screen (`online.crash_reports`, default on); changeable on the ONLINE
  options page. Off means sentry is never started: no crashpad_handler, no network.
- On: crash.cpp's handlers stay in front. A fault writes the report (also as `logs/last-crash.txt`), shows the message,
  then goes to crashpad, which writes a minidump and sends it with last-crash.txt and kichijoji.log. A terminate or a hang
  has no fault context and is sent as an event with the same attachments. The crashpad database is `logs/crash-uploads`.
- No user name, host name or IP address (the project scrubs IPs); the release is `kichijoji@VERSION`. The DSN is the CMake
  cache variable `SMT_SENTRY_DSN`; the environment variable SENTRY_DSN overrides it (the tests use a closed local port).
- The release workflow uploads kichijoji.pdb, kichijoji.exe, kichijoji and kichijoji.debug to Sentry (SENTRY_AUTH_TOKEN secret).

## Setup checks
- Disc: setup hashes the data track (so a .chd, .ecm or archive matches its .bin) against the Redump Japanese dump
  and it with the English patch. With the patch anything else is refused. Without it, an unknown disc is refused once;
  Start again on the setup screen uses it (`SetupInput::allowUnknownDisc`). `--setup` refuses it.
- Install: before `manifest.tsv` is written, every file is read back and hashed against `installedFiles`
  (`src/disc_image.cpp`). A file that differs on the disc gets the unknown disc message; one that differs only on the
  drive gets a write message. Either way no manifest is written, so the next start goes back to setup. Not run at
  start, so modded files still load.
- Requirements (`src/requirements.cpp`): OS version at start, GPU driver and texture formats when the device is made,
  free space before setup (files of an earlier setup count as free). Each failure logs and shows a message box.
  Tests: `requirements`, `disc_image`, `setup`.
- Every dialog of the port (startup errors, memory card notices and problems, the update restart, setup errors) is a
  `DialogScreen` (res/ui/dialog.rml): a window of its own through `runDialog`, or over the setup screen's document.
  Arrows, Enter and Esc (the cancel button) drive it; PageUp, PageDown, the shoulder buttons and the wheel scroll its
  text, below which the update restart shows the release notes (Markdown headings, items and paragraphs laid out).
  `setup` unit tests press its buttons offscreen. The setup
  screen chooses files with `FileBrowser` (res/ui/files.rml, over its document): folders and the matching files,
  Enter opens or chooses, Backspace goes up, Esc cancels; above a root it lists the drives on Windows.

## Tests
- Each fatal kind has a hidden `--crash=KIND` option (debug builds only) and a ctest that runs it and checks the exit
  code, the report file and its sections. The crash screen is skipped in headless and driver runs.
- Startup errors: a ctest per message (missing disc, missing file, bad TOML).
