// Packs the CI asset files into zstd-compressed tar archives and unpacks them. Needs the zstd CLI.
//
//     pack_assets pack MANIFEST WORKDIR DISCDIR OUTDIR
//         MANIFEST is tools/ci-assets.tsv: paths under DISCDIR start with disc/, all others are under WORKDIR.
//         Writes OUTDIR/{disc-jp,disc-en,export,test-data}.tar.zst, each with a .sha256 file.
//     pack_assets unpack ARCHIVEDIR DESTDIR
//         Checks the hashes and extracts to DESTDIR/disc/... and DESTDIR/data/...
#:property InvariantGlobalization=true
#:property Optimize=true

using System.Diagnostics;
using System.Formats.Tar;
using System.Security.Cryptography;

const long MaxArchiveBytes = 2_000_000_000;
string[] groups = ["disc-jp", "disc-en", "export", "test-data"];

if (args.Length == 5 && args[0] == "pack")
    return Pack(args[1], args[2], args[3], args[4]);
if (args.Length == 3 && args[0] == "unpack")
    return Unpack(args[1], args[2]);
Console.Error.WriteLine("usage: pack_assets pack MANIFEST WORKDIR DISCDIR OUTDIR | unpack ARCHIVEDIR DESTDIR");
return 2;

string GetGroup(string path) =>
    path.StartsWith("disc/") ? "disc-jp" :
    path.StartsWith("data/ps1en/") ? "disc-en" :
    path.StartsWith("data/port/export/") || path.StartsWith("data/catalog/") ? "export" : "test-data";

Process StartZstd(string arguments, bool redirectInput, bool redirectOutput)
{
    var start = new ProcessStartInfo("zstd", arguments) { RedirectStandardInput = redirectInput, RedirectStandardOutput = redirectOutput };
    return Process.Start(start) ?? throw new InvalidOperationException($"{nameof(StartZstd)}: cannot start zstd");
}

int Pack(string manifest, string workDir, string discDir, string outDir)
{
    var files = new Dictionary<string, List<string>>();
    foreach (var g in groups)
        files[g] = [];
    foreach (var line in File.ReadLines(manifest))
    {
        string path = line.Split('\t')[0];
        if (path.Length == 0 || path[0] == '#' || path == "path" || path.StartsWith("TOTAL"))
            continue;
        files[GetGroup(path)].Add(path);
    }
    Directory.CreateDirectory(outDir);
    foreach (var g in groups)
    {
        string archive = Path.Combine(outDir, g + ".tar.zst");
        var zstd = StartZstd($"-19 -T0 -q -f -o \"{archive}\"", true, false);
        using (var tar = new TarWriter(zstd.StandardInput.BaseStream, TarEntryFormat.Pax, true))
            foreach (var path in files[g])
            {
                string source = path.StartsWith("disc/") ? Path.Combine(discDir, path[5..]) : Path.Combine(workDir, path);
                tar.WriteEntry(source, path);
            }
        zstd.StandardInput.Close();
        zstd.WaitForExit();
        if (zstd.ExitCode != 0)
            throw new InvalidOperationException($"{nameof(Pack)}: zstd failed for {g}");
        long size = new FileInfo(archive).Length;
        if (size >= MaxArchiveBytes)
            throw new InvalidOperationException($"{nameof(Pack)}: {g} is {size} bytes, over the 2 GB limit");
        File.WriteAllText(archive + ".sha256", $"{HashFile(archive)}  {Path.GetFileName(archive)}\n");
        Console.WriteLine($"{g}: {files[g].Count} files, {size} bytes");
    }
    return 0;
}

int Unpack(string archiveDir, string destDir)
{
    string root = Path.GetFullPath(destDir) + Path.DirectorySeparatorChar;
    foreach (var g in groups)
    {
        string archive = Path.Combine(archiveDir, g + ".tar.zst");
        string expected = File.ReadAllText(archive + ".sha256").Split(' ')[0].Trim();
        if (HashFile(archive) != expected)
        {
            Console.Error.WriteLine($"{nameof(Unpack)}: sha256 mismatch for {archive}");
            return 1;
        }
        var zstd = StartZstd($"-d -c -q \"{archive}\"", false, true);
        using (var tar = new TarReader(zstd.StandardOutput.BaseStream, true))
            for (TarEntry? entry; (entry = tar.GetNextEntry()) != null;)
            {
                if (entry.EntryType is not (TarEntryType.RegularFile or TarEntryType.V7RegularFile))
                    continue;
                string path = Path.GetFullPath(Path.Combine(root, entry.Name));
                if (!path.StartsWith(root))
                    throw new InvalidOperationException($"{nameof(Unpack)}: path escapes destination: {entry.Name}");
                Directory.CreateDirectory(Path.GetDirectoryName(path)!);
                entry.ExtractToFile(path, true);
            }
        zstd.StandardOutput.BaseStream.CopyTo(Stream.Null);
        zstd.WaitForExit();
        if (zstd.ExitCode != 0)
            throw new InvalidOperationException($"{nameof(Unpack)}: zstd failed for {archive}");
        Console.WriteLine($"{g}: ok");
    }
    return 0;
}

static string HashFile(string path)
{
    using var stream = File.OpenRead(path);
    return Convert.ToHexStringLower(SHA256.HashData(stream));
}
