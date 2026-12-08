# Packaging

The package holds no game data or art: the game data comes from the player's disc image on first start.

## Application icon
- Source: `res/icon/kichijoji.svg`, an own drawing (CC0, `res/icon/LICENSE`), with `kichijoji.ico` (16 to 256 pixels) and
  `kichijoji.png` (256x256) rendered from it.
- Use: the PNG is embedded in the executable (`#embed`) and set as the window icon at startup (`SDL_LoadPNG_IO`,
  `SDL_SetWindowIcon`); a compositor without window icons gets an info line in the log. Windows: the ICO is linked as
  resource 1 (windres), so Explorer and the taskbar show it. Linux: `build/<preset>/kichijoji.desktop` points at the
  executable and the PNG. macOS (`.icns`) later.

## First-run setup
The program ships no game data. At startup (`src/setup.cpp`) the disc folder (`--disc`, `data/` beside the
executable on Windows) must pass its check; otherwise the program looks beside the executable for a disc image (a
`.cue`, `.bin` or `.iso` with an ISO 9660 volume, a `.chd`, `.ecm`, or a `.zip` or `.7z` holding one) and an English
patch (`.xdelta`, or a `.zip` or `.7z` holding one), or takes them from `--setup=IMAGE [--patch=FILE]`.
`src/disc_file.cpp` reads them into memory as the raw image: a `.chd` gives its first track's 2352-byte sectors
(libchdr), an `.ecm` is rebuilt sector by sector and checked against its EDC, an archive gives the file its `.cue`
names, else its largest `.chd`, `.bin`, `.iso`, `.img` or `.ecm` (miniz for `.zip`, the LZMA SDK for `.7z`, which
decodes the file's whole solid block). RAR is refused: unrar's license is not free. The setup screen shows the
percent of the input read. Setup (`src/disc_image.cpp`) accepts the Japanese disc (SLPS-03170), the disc already
patched to English 1.1, or the Japanese raw `.bin` plus the patch, which it applies itself (VCDIFF with LZMA sections,
`src/vcdiff.cpp`, XZ Embedded): the whole image's sha256 must be the redump Japanese bin, and each patch window has an
adler32. The version is told by the EXE's and DATA.BIN's sha256; the disc files and `manifest.tsv` are written as
`build disc` writes them. An `.iso` lacks the movies' form 2 sectors and is refused.

When that finds nothing or setup fails, a windowed start shows the setup screen (`src/setup_screen.cpp`) before the
game's window: an RmlUi document (`res/ui/setup.rml`, `res/ui/screen.rcss`) drawn by `src/ui.cpp` at 640x400 on
the SDL GPU device and scaled by whole numbers into its own window, with Terminus (TTF) at 16 px (OFL,
`res/fonts`) since the game's font is on the disc. Rows: disc image, English patch (each opens a
file browser, `src/file_browser.cpp`; dropped files fill them too), Start (runs setup on a thread), Quit. Keyboard, mouse and
gamepad (D-pad, South selects, West clears). The first-run online screen (`res/ui/online.rml`) works the same way.
Headless runs fail with the message instead.

At each start `fillGameData` (`src/game.cpp`) copies the EXE text, the overlays and (English) the decrypted patch
into the game data, which the executable holds zeroed, and writes the 3294 pointer words from the fixup tables
(`tools/data.cs`, `smtTable_fills`): positions and link-time addresses only, no disc bytes.

## Packages
`cmake --build --preset PRESET --target package` writes `build/PRESET/package`: the exe (`kichijoji.exe` and `kichijoji.pdb`
on Windows, `kichijoji` on Linux), `README.txt` (`docs/readme.txt.in` filled in for the OS), `LICENSE.txt`, `NOTICE.txt`,
`LICENSES` and `real-crt-phosphor`, and in a public release `crashpad_handler`. It holds no game data. Copy it over an
existing install to update: the packager does not touch `data/`, `saves/`, `logs/` or settings files there.
`tools/bin/verify --package` also writes `settings.example.toml` (every setting with its default) with
`kichijoji --write-settings=FILE`.

The `dist` target writes the release files to `build/PRESET/dist`, named `kichijoji-VERSION-OS-x86_64` (VERSION is the one
the title screen shows, `smtVersion`), and copies the symbols to `dist/symbols` (`kichijoji` and `kichijoji.debug`; `kichijoji.exe`,
`kichijoji.pdb` and `kichijoji.map`). Windows: a `.zip` and a `.tar.xz` (the self update's archive).

Linux: an `.AppImage`. The AppDir holds `usr/bin/kichijoji` (and `crashpad_handler` in a public release), `AppRun` linked to
it, `kichijoji.desktop` and `kichijoji.png` (`res/icon`), and the rest of the package in `usr/share/doc/kichijoji`; `build dist` packs
it with `mksquashfs` (zstd) behind the AppImage type 2 runtime that `tools/setup.cs` fetches (pinned, sha256). The
mount is read only, so when `$APPIMAGE` is set (`Config::appImage`) the game files are `$XDG_DATA_HOME/kichijoji/data`, the
saves `$XDG_DATA_HOME/kichijoji/saves`, the settings `$XDG_CONFIG_HOME/kichijoji/settings.toml` and the logs
`$XDG_STATE_HOME/kichijoji/logs` (defaults `~/.local/share`, `~/.config`, `~/.local/state`); setup looks for the disc image
beside the `.AppImage` file. The AppImage does not update itself (automatic updates are forced off): the user downloads
the next one. SDL3 is linked statically, so the exe needs only libc, libm, libstdc++ and libgcc_s; `crashpad_handler`
needs libcurl (`libcurl.so.4`) to send crash reports. Without FUSE, `APPIMAGE_EXTRACT_AND_RUN=1` runs it.
