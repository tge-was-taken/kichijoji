// Compares the port's renderer with Redux's software GPU on a GPU dump.
//
//     gpudump compare REDUX PORT
//         Counts the differing 15-bit VRAM pixels of each vram-V.bin both folders hold (Redux's player through
//         tools/redux_gpudump.lua Play, kichijoji --play-dump --dump-frame) and prints a line per vsync, then a summary.
//         Column over_step counts the pixels where a channel differs by more than one 5-bit step. Redux blends
//         dithered semi-transparent primitives in 8 bits and dithers after; the PS1 and the port dither first and
//         blend in 5 bits. That moves a channel by at most one step, so over_step leaves that difference out.
//
//     gpudump bisect SMT1 REDUX DUMP OUT [MAX] [FIRST-LAST] [--over-step]
//         Finds the first GP0 command after which more than MAX (default 0) VRAM pixels differ (with --over-step,
//         pixels over one step, as compare's column): smt1 plays DUMP to
//         command N and cuts the dump there, Redux's player plays the cut, and a binary search narrows N (it assumes a
//         difference, once there, stays). With FIRST-LAST it searches from the end of vsync FIRST to the end of vsync
//         LAST, for a difference that goes away again. REDUX is the pcsx-redux executable; work files go to OUT. Prints
//         the command, its vsync, file word and words. The format has no guest pc, so none is printed.
using System.Buffers.Binary;
using System.Diagnostics;
using System.Text.RegularExpressions;

const int vramPixels = 1024 * 512;

bool overStep = args.Contains("--over-step");
args = args.Where(arg => arg != "--over-step").ToArray();
if (args.Length >= 3 && args[0] == "compare")
    return Compare(args[1], args[2]);
if (args.Length is >= 5 and <= 7 && args[0] == "bisect")
    return Bisect(args[1], args[2], Path.GetFullPath(args[3]), Path.GetFullPath(args[4]), args.Length >= 6 ? int.Parse(args[5]) : 0,
        args.Length == 7 ? args[6].Split('-').Select(int.Parse).ToArray() : null, overStep);
Console.Error.WriteLine("usage: gpudump compare REDUX PORT | gpudump bisect SMT1 REDUX DUMP OUT [MAX] [FIRST-LAST] [--over-step] (see tools/gpudump.cs)");
return 2;

static int Compare(string reduxDir, string portDir)
{
    var vsyncs = Directory.GetFiles(reduxDir, "vram-*.bin")
        .Select(path => Path.GetFileNameWithoutExtension(path)["vram-".Length..])
        .Where(name => int.TryParse(name, out _) && File.Exists(Path.Combine(portDir, $"vram-{name}.bin")))
        .Select(int.Parse).Order().ToList();
    int differing = 0, max = 0, differingOverStep = 0, maxOverStep = 0;
    long total = 0;
    Console.WriteLine("vsync\tpixels\tover_step");
    foreach (int vsync in vsyncs)
    {
        var (count, countOverStep) = CountDiff(Path.Combine(reduxDir, $"vram-{vsync}.bin"), Path.Combine(portDir, $"vram-{vsync}.bin"));
        Console.WriteLine($"{vsync}\t{count}\t{countOverStep}");
        differing += count > 0 ? 1 : 0;
        max = Math.Max(max, count);
        total += count;
        differingOverStep += countOverStep > 0 ? 1 : 0;
        maxOverStep = Math.Max(maxOverStep, countOverStep);
    }
    Console.WriteLine($"# {vsyncs.Count} vsyncs, {differing} differ, max {max} pixels, mean {(vsyncs.Count > 0 ? (double)total / vsyncs.Count : 0):F1}; " +
        $"over one step: {differingOverStep} differ, max {maxOverStep} pixels");
    return vsyncs.Count > 0 ? 0 : 1;
}

static int Bisect(string smt1, string redux, string dump, string outDir, int maxDiff, int[]? vsyncs, bool overStep)
{
    Directory.CreateDirectory(outDir);
    string lua = Path.Combine(AppContext.BaseDirectory, "..", "redux_gpudump.lua");
    string[] playArgs = vsyncs is null ? [$"--play-dump={dump}"] : [$"--play-dump={dump}", $"--dump-frame={vsyncs[0]},{vsyncs[1]}"];
    string played = Run(smt1, outDir, playArgs);
    var summary = Regex.Match(played, @"play: (\d+) vsyncs, (\d+) commands");
    if (!summary.Success)
        throw new InvalidOperationException($"{nameof(Bisect)}: smt1 did not play {dump}");
    long total = long.Parse(summary.Groups[2].Value), start = 0;
    if (vsyncs is not null)
    {
        var ends = Regex.Matches(played, @"play: vsync (\d+) ends after command (\d+)").ToDictionary(m => int.Parse(m.Groups[1].Value), m => long.Parse(m.Groups[2].Value));
        start = ends[vsyncs[0]];
        total = ends[vsyncs[1]];
        foreach (int vsync in vsyncs)
            File.Delete(Path.Combine(outDir, $"vram-{vsync}.bin"));
    }
    var cache = new Dictionary<long, (int Count, string Line)>();
    (int Count, string Line) Probe(long command)
    {
        if (cache.TryGetValue(command, out var known))
            return known;
        string cut = Path.Combine(outDir, "cut.gpd"), reduxDir = Path.Combine(outDir, "redux");
        string log = Run(smt1, outDir, $"--play-dump={dump}", $"--play-until={command}", $"--cut-dump={cut}");
        string line = log.Split('\n').FirstOrDefault(l => l.Contains("play: stopped"))?.Trim() ?? "";
        if (Directory.Exists(reduxDir))
            Directory.Delete(reduxDir, true);
        Directory.CreateDirectory(reduxDir);
        Run(redux, outDir, "-no-ui", "-testmode", "-dofile", lua, "-exec", $"Play('{cut}', '{reduxDir}', 0, 0)");
        string reference = Directory.GetFiles(reduxDir, "vram-*.bin").Single();
        string port = Path.Combine(outDir, $"vram-command-{command}.bin");
        var (count, countOverStep) = CountDiff(reference, port);
        var result = (overStep ? countOverStep : count, line);
        File.Delete(port);
        Console.WriteLine($"command {command}: {result.Item1} pixels differ{(overStep ? " by more than one step" : "")}");
        return cache[command] = result;
    }
    if (Probe(total).Count <= maxDiff)
    {
        Console.WriteLine($"no command past {maxDiff} differing pixels in commands {start + 1}-{total}");
        return 0;
    }
    if (start > 0 && Probe(start).Count > maxDiff)
    {
        Console.WriteLine($"command {start} already differs: pick an earlier FIRST");
        return 1;
    }
    long low = start + 1, high = total;
    while (low < high)
    {
        long middle = low + (high - low) / 2;
        if (Probe(middle).Count > maxDiff)
            high = middle;
        else
            low = middle + 1;
    }
    var first = Probe(low);
    int before = low > 1 ? Probe(low - 1).Count : 0;
    Console.WriteLine($"first command past {maxDiff} pixels: {low} of {total}, {before} -> {first.Count} pixels");
    Console.WriteLine(first.Line);
    return 0;
}

static string Run(string program, string dir, params string[] arguments)
{
    var info = new ProcessStartInfo(program) { WorkingDirectory = dir, RedirectStandardOutput = true, RedirectStandardError = true };
    foreach (string argument in arguments)
        info.ArgumentList.Add(argument);
    using var process = Process.Start(info) ?? throw new InvalidOperationException($"{nameof(Run)}: can't start {program}");
    var error = process.StandardError.ReadToEndAsync();
    string output = process.StandardOutput.ReadToEnd();
    process.WaitForExit();
    if (process.ExitCode != 0)
        throw new InvalidOperationException($"{nameof(Run)}: {program} exited {process.ExitCode}\n{error.Result}");
    return output + error.Result;
}

// Returns the pixels that differ and those where a channel differs by more than one 5-bit step.
static (int Count, int OverStep) CountDiff(string a, string b)
{
    var x = ReadVram(a);
    var y = ReadVram(b);
    int count = 0, overStep = 0;
    for (int i = 0; i < vramPixels; i++)
    {
        if (((x[i] ^ y[i]) & 0x7FFF) == 0)
            continue;
        count++;
        for (int shift = 0; shift < 15; shift += 5)
            if (Math.Abs(((x[i] >> shift) & 31) - ((y[i] >> shift) & 31)) > 1)
            {
                overStep++;
                break;
            }
    }
    return (count, overStep);
}

static ushort[] ReadVram(string path)
{
    var bytes = File.ReadAllBytes(path);
    if (bytes.Length < vramPixels * 2)
        throw new InvalidDataException($"{nameof(ReadVram)}: {path} is {bytes.Length} bytes, not {vramPixels * 2}");
    var pixels = new ushort[vramPixels];
    for (int i = 0; i < pixels.Length; i++)
        pixels[i] = BinaryPrimitives.ReadUInt16LittleEndian(bytes.AsSpan(i * 2));
    return pixels;
}
