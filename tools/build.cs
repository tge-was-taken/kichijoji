// Build steps of Kichijoji (tools/setup.cs publishes it as tools/bin/build, native AOT).
//
//     build disc IMAGE OUT     reads the disc image (raw 2352-byte or 2048-byte sectors), checks that its boot EXE and
//                              DATA.BIN are the retail files combined.i64 was built from, and writes OUT/SYSTEM.CNF,
//                              OUT/SLPS_031.70, OUT/DATA.BIN, OUT/data000N.bin (the 8 code overlays, DATA.BIN entries
//                              0-7), the movies OUT/*.STR as 2336-byte mode 2 sectors (subheader on, raw images only)
//                              and OUT/manifest.tsv (file, first sector or -, size on the disc, sha256, bytes per sector).
//                              From the English patch disc also OUT/enpatch.bin: the patch's code and data as the PS1
//                              runs them at 801281B8 (DATA.BIN entry 10's last pack file, decrypted)
//     build package OUT NAME=PATH...  copies each PATH to OUT/NAME: a file, or a folder's *.txt files. No game data
//     build dist [--content DIR] VERSIONC PACKAGE OS OUT [SYMBOLS...]  writes the release files of the package folder to OUT, named
//                              kichijoji-VERSION-OS-x86_64 (VERSION from smtVersion in VERSIONC): for windows a .zip and a
//                              .tar.xz, for linux an .AppImage (mksquashfs from PATH, the runtime that setup.cs fetches
//                              to tools/appimage-runtime); and copies SYMBOLS to OUT/symbols.
//                              --content copies DIR (a disc image, maybe the .xdelta) into the AppImage for private use
//     build link-game OBJECTS EXPORTS OUT  the game objects listed in OBJECTS linked -r into OUT (an archive of renamed objects for COFF), every symbol but the
//                              data blocks, tables, the driver's hooks (driver_*) and the functions listed in EXPORTS
//                              (replace.tsv rows, which native bodies outside OUT define) made local, so game data names (stack, environ) do not meet the host's
//     build release-archive DIR OUT  writes DIR/release-files.txt (every file in DIR, itself too) and packs DIR as its top
//                              folder into OUT: a .tar.xz (ustar, xz with CRC32 for the self update) or a .zip
//     build release-json VERSION NOTES OUT ARCHIVE...  writes the release.json of the self update: version, notes, and
//                              each kichijoji-VERSION-OS-ARCH.tar.xz archive with its size and sha256
//     build configure PRESET ASSETS    runs cmake --preset PRESET with the SMT_* data paths set from the unpacked assets
//                              folder ASSETS (default $SMT_ASSETS); cmake is tools/bin/cmake, else the one on PATH

using System.Diagnostics;
using System.Formats.Tar;
using System.IO.Compression;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

try
{
    return args switch
    {
        ["disc", var image, var output] => WriteDisc(image, output),
        ["package", var output, .. var files] when files.Length > 0 => BuildPackage(output, files),
        ["dist", "--content", var content, var versionC, var package, var os, var output, .. var symbols] =>
            WriteDist(versionC, package, os, output, symbols, content),
        ["dist", var versionC, var package, var os, var output, .. var symbols] =>
            WriteDist(versionC, package, os, output, symbols, null),
        ["link-game", var objects, var exports, var output] => LinkGame(objects, exports, output),
        ["release-archive", var folder, var output] => WriteReleaseArchive(folder, output),
        ["release-json", var version, var notes, var output, .. var archives] when archives.Length > 0 =>
            WriteReleaseJson(version, notes, output, archives),
        ["configure", var preset, var assets] => Configure(preset, assets),
        _ => PrintUsage(),
    };
}
catch (Exception e) when (e is InvalidOperationException or IOException)
{
    Console.Error.WriteLine(e.Message);
    return 1;
}

// No game data: the program extracts it from the player's disc image on first start.
static int BuildPackage(string output, string[] files)
{
    Directory.CreateDirectory(output);
    foreach (string file in files)
    {
        string[] parts = file.Split('=', 2);
        if (parts.Length != 2)
            return PrintUsage();
        string copy = Path.Combine(output, parts[0]);
        if (File.Exists(parts[1]))
        {
            File.Copy(parts[1], copy, true);
            continue;
        }
        Directory.CreateDirectory(copy);
        foreach (string text in Directory.GetFiles(parts[1], "*.txt"))
            File.Copy(text, Path.Combine(copy, Path.GetFileName(text)), true);
    }
    return 0;
}

static int WriteDist(string versionC, string package, string os, string output, string[] symbols, string? content)
{
    // const char smtVersion[] = "VERSION";
    string[] quoted = File.ReadAllText(versionC).Split('"');
    if (quoted.Length != 3)
        throw new InvalidOperationException($"{nameof(WriteDist)}: no version string in {versionC}");
    string version = quoted[1];
    string name = $"kichijoji-{version}-{os}-x86_64";
    if (Directory.Exists(output))
        Directory.Delete(output, true);
    Directory.CreateDirectory(output);
    string folder = Path.Combine(output, name);
    if (os == "linux")
    {
        WriteAppImage(package, folder, Path.Combine(output, name + ".AppImage"), content);
    }
    else
    {
        CopyFolder(package, folder);
        WriteReleaseArchive(folder, Path.Combine(output, name + ".zip"));
        WriteReleaseArchive(folder, Path.Combine(output, name + ".tar.xz"));
    }
    if (symbols.Length > 0)
    {
        string symbolFolder = Path.Combine(output, "symbols");
        Directory.CreateDirectory(symbolFolder);
        foreach (string symbol in symbols)
            File.Copy(symbol, Path.Combine(symbolFolder, Path.GetFileName(symbol)), true);
    }
    foreach (string file in Directory.GetFiles(output).Order(StringComparer.Ordinal))
        Console.WriteLine($"{new FileInfo(file).Length,12} {Path.GetRelativePath(output, file)}");
    return 0;
}

// The AppDir: the programs in usr/bin, AppRun linked to kichijoji, the desktop entry and icon at the top, the rest of the
// package in usr/share/doc/kichijoji. Then the runtime followed by the squashfs of the AppDir.
static void WriteAppImage(string package, string appDir, string output, string? content)
{
    string bin = Path.Combine(appDir, "usr", "bin");
    string doc = Path.Combine(appDir, "usr", "share", "doc", "kichijoji");
    Directory.CreateDirectory(bin);
    CopyFolder(package, doc);
    foreach (string program in new[] { "kichijoji", "crashpad_handler" })
        if (File.Exists(Path.Combine(doc, program)))
            File.Move(Path.Combine(doc, program), Path.Combine(bin, program));
    if (content != null)
        CopyFolder(content, Path.Combine(appDir, "usr", "share", "kichijoji-content"));
    File.Move(Path.Combine(doc, "kichijoji.png"), Path.Combine(appDir, "kichijoji.png"));
    File.CreateSymbolicLink(Path.Combine(appDir, ".DirIcon"), "kichijoji.png");
    File.CreateSymbolicLink(Path.Combine(appDir, "AppRun"), "usr/bin/kichijoji");
    File.WriteAllText(Path.Combine(appDir, "kichijoji.desktop"),
        "[Desktop Entry]\nType=Application\nName=Kichijoji\nExec=kichijoji\nIcon=kichijoji\nCategories=Game;\n");
    string runtime = Path.Combine(AppContext.BaseDirectory, "..", "appimage-runtime", "runtime-x86_64");
    string image = output + ".squashfs";
    File.Delete(image);
    RunChecked("mksquashfs", [appDir, image, "-root-owned", "-noappend", "-comp", "zstd", "-quiet", "-no-progress"]);
    using (var file = File.Create(output))
    {
        using (var head = File.OpenRead(runtime))
            head.CopyTo(file);
        using var body = File.OpenRead(image);
        body.CopyTo(file);
    }
    File.Delete(image);
    File.SetUnixFileMode(output, File.GetUnixFileMode(output) | UnixFileMode.UserExecute | UnixFileMode.GroupExecute |
        UnixFileMode.OtherExecute);
}

static void CopyFolder(string source, string destination)
{
    Directory.CreateDirectory(destination);
    foreach (string file in Directory.GetFiles(source))
        File.Copy(file, Path.Combine(destination, Path.GetFileName(file)), true);
    foreach (string folder in Directory.GetDirectories(source))
        CopyFolder(folder, Path.Combine(destination, Path.GetFileName(folder)));
}

static int WriteReleaseArchive(string folder, string output)
{
    folder = Path.GetFullPath(folder);
    string top = Path.GetFileName(folder);
    const string listName = "release-files.txt";
    var names = Directory.GetFiles(folder, "*", SearchOption.AllDirectories)
        .Select(path => Path.GetRelativePath(folder, path).Replace('\\', '/'))
        .Where(name => name != listName)
        .Append(listName)
        .Order(StringComparer.Ordinal)
        .ToList();
    File.WriteAllText(Path.Combine(folder, listName), string.Join('\n', names) + "\n");
    File.Delete(output);
    if (output.EndsWith(".zip", StringComparison.Ordinal))
    {
        using var zip = ZipFile.Open(output, ZipArchiveMode.Create);
        foreach (string name in names)
            zip.CreateEntryFromFile(Path.Combine(folder, name), $"{top}/{name}", CompressionLevel.SmallestSize);
        return 0;
    }
    if (!output.EndsWith(".tar.xz", StringComparison.Ordinal))
        throw new InvalidOperationException($"{nameof(WriteReleaseArchive)}: {output} is not a .tar.xz or .zip");
    // XZ Embedded in the game checks CRC32 only.
    var start = new ProcessStartInfo("xz", ["-9", "--check=crc32", "-c"])
    {
        RedirectStandardInput = true,
        RedirectStandardOutput = true,
    };
    using var process = Process.Start(start) ?? throw new InvalidOperationException($"{nameof(WriteReleaseArchive)}: cannot start xz");
    using var file = File.Create(output);
    var copy = process.StandardOutput.BaseStream.CopyToAsync(file);
    using (var tar = new TarWriter(process.StandardInput.BaseStream, TarEntryFormat.Ustar, leaveOpen: true))
        foreach (string name in names)
            tar.WriteEntry(Path.Combine(folder, name), $"{top}/{name}");
    process.StandardInput.Close();
    copy.GetAwaiter().GetResult();
    process.WaitForExit();
    if (process.ExitCode != 0)
        throw new InvalidOperationException($"{nameof(WriteReleaseArchive)}: xz exited with {process.ExitCode}");
    return 0;
}

static int WriteReleaseJson(string version, string notes, string output, string[] archives)
{
    using var stream = File.Create(output);
    using var json = new Utf8JsonWriter(stream, new JsonWriterOptions { Indented = true });
    json.WriteStartObject();
    json.WriteNumber("format", 1);
    json.WriteString("game", "smt1");    // the id the released updaters check
    json.WriteString("version", version);
    json.WriteString("notes", notes);
    json.WriteStartArray("files");
    foreach (string archive in archives)
    {
        // kichijoji-VERSION-OS-ARCH.tar.xz
        string name = Path.GetFileName(archive);
        string prefix = $"kichijoji-{version}-";
        const string suffix = ".tar.xz";
        string[] parts = name.StartsWith(prefix, StringComparison.Ordinal) && name.EndsWith(suffix, StringComparison.Ordinal)
            ? name[prefix.Length..^suffix.Length].Split('-') : [];
        if (parts.Length != 2)
            throw new InvalidOperationException($"{nameof(WriteReleaseJson)}: {name} is not {prefix}OS-ARCH{suffix}");
        using var file = File.OpenRead(archive);
        json.WriteStartObject();
        json.WriteString("os", parts[0]);
        json.WriteString("arch", parts[1]);
        json.WriteString("name", name);
        json.WriteNumber("size", file.Length);
        json.WriteString("sha256", Convert.ToHexStringLower(SHA256.HashData(file)));
        json.WriteEndObject();
    }
    json.WriteEndArray();
    json.WriteEndObject();
    return 0;
}

static int Configure(string preset, string assets)
{
    string cmake = Path.Combine("tools", "bin", OperatingSystem.IsWindows() ? "cmake.exe" : "cmake");
    var start = new ProcessStartInfo(File.Exists(cmake) ? cmake : "cmake") { UseShellExecute = false };
    foreach (string arg in new[]
    {
        "--preset", preset,
        $"-DSMT_DISC={Path.Combine(assets, "disc")}",
        $"-DSMT_DISC_EN={Path.Combine(assets, "data", "ps1en", "disc")}",
        $"-DSMT_DISC_IMAGE={Path.Combine(assets, "data", "ps1", "image", "smt1-jp.bin")}",
        $"-DSMT_ENGLISH_PATCH={Path.Combine(assets, "data", "ps1", "image", "smt1-en-v1.1.xdelta")}",
        $"-DSMT_EXPORT={Path.Combine(assets, "data", "port", "export")}",
        $"-DSMT_CATALOG={Path.Combine(assets, "data", "catalog")}",
        $"-DSMT_VECTORS={Path.Combine(assets, "data", "port", "vectors", "vectors.bin")}",
        $"-DSMT_TITLE_FRAME={Path.Combine(assets, "data", "port", "frames", "title-615", "vram-01.bin")}",
        $"-DSMT_GPU_DUMPS={Path.Combine(assets, "data", "port", "gpudump")}",
        $"-DSMT_PHASES={Path.Combine(assets, "data", "port", "phases", "redux")}",
        $"-DSMT_TITLE_AUDIO={Path.Combine(assets, "data", "port", "audio", "redux-title", "redux.wav")}",
    })
        start.ArgumentList.Add(arg);
    using var process = Process.Start(start)!;
    process.WaitForExit();
    return process.ExitCode;
}

static int PrintUsage()
{
    Console.Error.WriteLine("usage: build disc IMAGE OUT | build package OUT NAME=PATH... | build dist VERSIONC PACKAGE OS OUT [SYMBOLS...] | build link-game OBJECTS EXPORTS OUT | build configure PRESET ASSETS   | build release-archive DIR OUT | build release-json VERSION NOTES OUT ARCHIVE... (see tools/build.cs)");
    return 2;
}

static int LinkGame(string objects, string exports, string output)
{
    string[] inputs = File.ReadAllLines(objects).Where(l => l.Length > 0).ToArray();
    using (var first = File.OpenRead(inputs[0]))
    {
        // IMAGE_FILE_MACHINE_AMD64: lld has no -r for COFF, so the game objects stay separate in an archive.
        if (first.ReadByte() == 0x64 && first.ReadByte() == 0x86)
            return LinkGameArchive(inputs, exports, output);
    }
    RunChecked("ld.lld-23", ["-r", "-o", output, .. inputs]);
    // ASan's registration flag is a common symbol; made local it becomes an absolute 8.
    RunChecked("llvm-objcopy-23", ["--wildcard", "-G", "smtData_*", "-G", "smtImage_*", "-G", "smtTable_*", "-G", "driver_*",
        "-G", "___asan_globals_registered", $"--keep-global-symbols={exports}", output]);
    return 0;
}

// The COFF form of link-game: every global the host does not use is renamed game.NAME in every object, so game
// names (stack, environ) do not meet the host's, and the objects go into an archive the link takes whole.
static int LinkGameArchive(string[] inputs, string exports, string output)
{
    var kept = File.ReadAllLines(exports).Where(l => l.Length > 0).ToHashSet();
    var renames = new HashSet<string>();
    foreach (string input in inputs)
        foreach (string name in RunCapture("llvm-nm-23", ["--defined-only", "--extern-only", "-j", input]))
            if (!kept.Contains(name) && !name.StartsWith("smtData_") && !name.StartsWith("smtImage_") && !name.StartsWith("smtTable_")
                && !name.StartsWith("driver_"))
                renames.Add(name);
    string directory = output + ".d";
    if (Directory.Exists(directory))
        Directory.Delete(directory, true);
    Directory.CreateDirectory(directory);
    string map = Path.Combine(directory, "renames.txt");
    File.WriteAllLines(map, renames.Select(n => $"{n} game.{n}"));
    var renamed = new List<string>();
    foreach (string input in inputs)
    {
        string path = Path.Combine(directory, Path.GetFileName(input));
        RunChecked("llvm-objcopy-23", [$"--redefine-syms={map}", input, path]);
        renamed.Add(path);
    }
    File.Delete(output);
    RunChecked("llvm-ar-23", ["qc", output, .. renamed]);
    Directory.Delete(directory, true);
    return 0;
}

static string[] RunCapture(string file, string[] arguments)
{
    var start = new ProcessStartInfo(file, arguments) { RedirectStandardOutput = true, RedirectStandardError = true };
    using var process = Process.Start(start) ?? throw new InvalidOperationException($"{nameof(RunCapture)}: cannot start {file}");
    string error = process.StandardError.ReadToEndAsync().GetAwaiter().GetResult();
    string output = process.StandardOutput.ReadToEnd();
    process.WaitForExit();
    if (process.ExitCode != 0)
        throw new InvalidOperationException($"{file} failed with exit code {process.ExitCode}\n{error}");
    return output.Split('\n', StringSplitOptions.RemoveEmptyEntries);
}

static void RunChecked(string file, string[] arguments)
{
    var start = new ProcessStartInfo(file, arguments) { RedirectStandardError = true };
    using var process = Process.Start(start) ?? throw new InvalidOperationException($"{nameof(RunChecked)}: cannot start {file}");
    string error = process.StandardError.ReadToEnd();
    process.WaitForExit();
    if (process.ExitCode != 0)
        throw new InvalidOperationException($"{file} failed with exit code {process.ExitCode}\n{error}");
}

static int WriteDisc(string imagePath, string output)
{
    const string exeSha256 = "3b9906c23a578e24dd68bddbd6815ebcc9048232b830bf5b6788a89924d2efa6";
    const string dataBinSha256 = "66ab1f77b98e2c8c1b24cf8c983a0ce1480c4ae1a6a8468d3650d73b4ba99560";
    const string englishExeSha256 = "7f8ff1a2b8bad2f6a9e9734207d6df093be0e2c152e098339b7a33bdaaf27794";
    const string englishDataBinSha256 = "e6572b36ef079d22a135f425203e4f7fe95a01d433dbb43bd7501a946e828c69";
    const uint dataBinOffsets = 0x8009E940;    // u32 byte offsets of the DATA.BIN entries
    uint[] overlayIds = [4, 6, 7, 8, 5, 9, 10, 11];    // the u32 each overlay starts with

    using var disc = new Disc(imagePath);
    var manifest = new StringBuilder("file\tlba\tsize\tsha256\tsector\n");
    Directory.CreateDirectory(output);
    void Write(string name, ReadOnlySpan<byte> bytes)
    {
        File.WriteAllBytes(Path.Combine(output, name), bytes);
        string lba = disc.Files.TryGetValue(name, out var file) ? file.Lba.ToString() : "-";
        manifest.Append($"{name}\t{lba}\t{bytes.Length}\t{Convert.ToHexStringLower(SHA256.HashData(bytes))}\t2048\n");
    }

    byte[] config = disc.ReadFile("SYSTEM.CNF");
    Write("SYSTEM.CNF", config);
    string? boot = Encoding.ASCII.GetString(config).Split('\n').Select(l => l.Trim())
        .FirstOrDefault(l => l.StartsWith("BOOT"))?.Split('\\').Last().Split(';')[0];
    if (boot != "SLPS_031.70")
        throw new InvalidOperationException($"{nameof(WriteDisc)}: SYSTEM.CNF boots {boot}, not SLPS_031.70");
    byte[] exe = disc.ReadFile(boot);
    bool english = Convert.ToHexStringLower(SHA256.HashData(exe)) == englishExeSha256;
    Check(boot, exe, english ? englishExeSha256 : exeSha256);
    Write(boot, exe);
    var header = new ExeHeader(exe);
    Console.WriteLine($"{boot}: entry {header.Entry:x8} gp {header.Gp:x8} text {header.TextAddr:x8}+{header.TextSize:x}");

    byte[] dataBin = disc.ReadFile("DATA.BIN");
    Check("DATA.BIN", dataBin, english ? englishDataBinSha256 : dataBinSha256);
    Write("DATA.BIN", dataBin);
    // Movies interleave form 1 video and form 2 XA sectors: kept whole after the sync and header.
    foreach (var (name, file) in disc.Files.Where(f => f.Value.Form2))
    {
        byte[] sectors = disc.ReadModeTwoSectors(file.Lba, (file.Size + 2047) / 2048);
        File.WriteAllBytes(Path.Combine(output, name), sectors);
        manifest.Append($"{name}\t{file.Lba}\t{file.Size}\t{Convert.ToHexStringLower(SHA256.HashData(sectors))}\t{Disc.ModeTwoSectorSize}\n");
    }
    int table = header.GetFileOffset(dataBinOffsets);
    for (int i = 0; i < overlayIds.Length; ++i)
    {
        int start = BitConverter.ToInt32(exe, table + 4 * i);
        int end = BitConverter.ToInt32(exe, table + 4 * (i + 1));
        var overlay = dataBin.AsSpan(start, end - start);
        uint id = BitConverter.ToUInt32(overlay);
        if (id != overlayIds[i])
            throw new InvalidOperationException($"{nameof(WriteDisc)}: DATA.BIN entry {i} starts with id {id}");
        Write($"data{i:d4}.bin", overlay);
    }
    if (english)
    {
        int start = BitConverter.ToInt32(exe, table + 4 * 10), end = BitConverter.ToInt32(exe, table + 4 * 11);
        Write("enpatch.bin", DecryptEnglishPatch(dataBin.AsSpan(start, end - start)));
    }
    File.WriteAllText(Path.Combine(output, "manifest.tsv"), manifest.ToString());
    return 0;
}

// DATA.BIN entry 10 of the English disc is a pack (u32 count, count + 1 u32 offsets); fileProcessRleTimPack copies its
// last file to 801281B8 and runs it, and that code XORs the words from 0x70 on (their byte count at 0x68) with DEADBEEF.
static byte[] DecryptEnglishPatch(ReadOnlySpan<byte> pack)
{
    const uint key = 0xDEADBEEF;
    const int encryptedStart = 0x70, countOffset = 0x68;
    int count = BitConverter.ToInt32(pack);
    int start = BitConverter.ToInt32(pack[(4 * count)..]), end = BitConverter.ToInt32(pack[(4 * count + 4)..]);
    byte[] blob = pack[start..end].ToArray();
    int words = BitConverter.ToInt32(blob, countOffset) / 4;
    if (encryptedStart + 4 * words > blob.Length)
        throw new InvalidOperationException($"{nameof(DecryptEnglishPatch)}: {words} words past the {blob.Length} bytes");
    for (int i = 0; i < words; i++)
    {
        int at = encryptedStart + 4 * i;
        BitConverter.TryWriteBytes(blob.AsSpan(at), BitConverter.ToUInt32(blob, at) ^ key);
    }
    return blob;
}

static void Check(string name, byte[] bytes, string sha256)
{
    string actual = Convert.ToHexStringLower(SHA256.HashData(bytes));
    if (actual != sha256)
        throw new InvalidOperationException($"{nameof(Check)}: {name} sha256 {actual}, want {sha256} (retail SLPS-03170)");
}

/// The PS-X EXE header: entry, gp and the text segment the loader copies (file offset 0x800 on).
readonly struct ExeHeader
{
    const int headerSize = 0x800;
    public readonly uint Entry, Gp, TextAddr, TextSize;

    public ExeHeader(byte[] exe)
    {
        if (Encoding.ASCII.GetString(exe, 0, 8) != "PS-X EXE")
            throw new InvalidOperationException($"{nameof(ExeHeader)}: no PS-X EXE magic");
        Entry = BitConverter.ToUInt32(exe, 0x10);
        Gp = BitConverter.ToUInt32(exe, 0x14);
        TextAddr = BitConverter.ToUInt32(exe, 0x18);
        TextSize = BitConverter.ToUInt32(exe, 0x1C);
        if (headerSize + TextSize > exe.Length)
            throw new InvalidOperationException($"{nameof(ExeHeader)}: text size {TextSize:x} past the file end");
    }

    public int GetFileOffset(uint addr) => addr >= TextAddr && addr < TextAddr + TextSize
        ? (int)(headerSize + addr - TextAddr)
        : throw new InvalidOperationException($"{nameof(GetFileOffset)}: {addr:x8} outside the text segment");
}

/// ISO 9660 files of a disc image with 2048-byte sectors or raw 2352-byte mode 2 form 1 sectors.
sealed class Disc : IDisposable
{
    const int sectorSize = 2048;
    const int rawSectorSize = 2352;
    const int rawDataOffset = 24;    // sync 12, header 4, subheader 8
    const int volumeDescriptor = 16;
    readonly FileStream stream;
    readonly bool raw;

    public Disc(string path)
    {
        stream = File.OpenRead(path);
        raw = IsRawSync();
        byte[] descriptor = ReadSectors(volumeDescriptor, 1);
        if (descriptor[0] != 1 || Encoding.ASCII.GetString(descriptor, 1, 5) != "CD001")
            throw new InvalidOperationException($"{nameof(Disc)}: {path} has no ISO 9660 primary volume descriptor");
        int rootLba = BitConverter.ToInt32(descriptor, 156 + 2), rootSize = BitConverter.ToInt32(descriptor, 156 + 10);
        byte[] directory = ReadSectors(rootLba, (rootSize + sectorSize - 1) / sectorSize);
        for (int offset = 0; offset < directory.Length;)
        {
            int length = directory[offset];
            if (length == 0)
            {
                offset = (offset / sectorSize + 1) * sectorSize;    // records do not cross sectors
                continue;
            }
            int nameLength = directory[offset + 32];
            string name = Encoding.ASCII.GetString(directory, offset + 33, nameLength).Split(';')[0];
            // The XA system use field after the name: attribute bit 0x1000 (big endian) marks form 2 sectors.
            int xa = offset + 33 + nameLength + (nameLength % 2 == 0 ? 1 : 0);
            bool form2 = xa + 8 <= offset + length && directory[xa + 6] == 'X' && directory[xa + 7] == 'A' && (directory[xa + 4] & 0x10) != 0;
            if (nameLength > 1)
                Files[name] = (BitConverter.ToInt32(directory, offset + 2), BitConverter.ToInt32(directory, offset + 10), form2);
            offset += length;
        }
    }

    /// Files of the root directory by name without the ";1" version: first sector, size in bytes, form 2 sectors.
    public SortedDictionary<string, (int Lba, int Size, bool Form2)> Files { get; } = new(StringComparer.Ordinal);

    public void Dispose() => stream.Dispose();

    /// Reads a form 1 file of the root directory by name.
    public byte[] ReadFile(string name)
    {
        if (!Files.TryGetValue(name, out var file) || file.Form2)
            throw new InvalidOperationException($"{nameof(ReadFile)}: no form 1 file {name} in the root directory");
        return ReadSectors(file.Lba, (file.Size + sectorSize - 1) / sectorSize).AsSpan(0, file.Size).ToArray();
    }

    public const int ModeTwoSectorSize = 2336;

    /// Reads raw sectors without their sync and header: subheader, data and error codes, form 1 or 2.
    public byte[] ReadModeTwoSectors(int lba, int count)
    {
        if (!raw)
            throw new InvalidOperationException($"{nameof(ReadModeTwoSectors)}: the image has 2048-byte sectors, no form 2 data");
        byte[] data = new byte[count * ModeTwoSectorSize];
        for (int i = 0; i < count; ++i)
        {
            stream.Position = (long)(lba + i) * rawSectorSize + 16;
            stream.ReadExactly(data, i * ModeTwoSectorSize, ModeTwoSectorSize);
        }
        return data;
    }

    bool IsRawSync()
    {
        Span<byte> sync = stackalloc byte[12];
        stream.Position = 0;
        stream.ReadExactly(sync);
        return sync[0] == 0 && sync[1..11].IndexOfAnyExcept((byte)0xFF) < 0 && sync[11] == 0;
    }

    byte[] ReadSectors(int lba, int count)
    {
        byte[] data = new byte[count * sectorSize];
        for (int i = 0; i < count; ++i)
        {
            stream.Position = raw ? (long)(lba + i) * rawSectorSize + rawDataOffset : (long)(lba + i) * sectorSize;
            stream.ReadExactly(data, i * sectorSize, sectorSize);
        }
        return data;
    }
}
