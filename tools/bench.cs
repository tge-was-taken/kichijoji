// CPU and GPU cost of the port on the scenes of tools/bench/scenes.tsv (driver scripts).
//
//     bench headless [-n RUNS] [-w WARMUP] [-b BIN] [-d DISC] [-s INTERNAL_SCALE] [-o OUTDIR] [-p] [SCENE...]
//         Ms per frame without window, audio device or vsync wait: the game thread, the renderer on the offscreen GPU
//         and the silent audio mix, run flat out, from kichijoji's own log line. -p also records one `perf record -g` per
//         scene (Linux, OUTDIR/SCENE/SCENE.perf.data, top symbols in SCENE.top.txt). Needs a quiet machine.
//     bench windowed [-n RUNS] [-b BIN] [-d DISC] [-v on|off] [-s INTERNAL_SCALE] [-c on|off] [-u] [-t SECONDS] [-a ARG]... [-o OUTDIR] [SCENE...]
//         Window, audio device and the chosen vsync, measured from the script's "tag measure" for at most -t seconds
//         (default 15): CPU % of one core per thread (Linux, by thread name) and for the process, GPU 3D engine use
//         (typeperf on the Windows host: the kichijoji.exe process, or for a Linux build all processes less the idle
//         use before the runs), presents per second and present intervals p50/p99, game frames per second.
//         -c on uses the CRT screen filter. -u runs --uncapped: no V-Sync, no audio device, vblanks as fast as the
//         game waits. -a ARG passes ARG to kichijoji after the others (repeatable, e.g. -a --render.widescreen=16:9).
//         Rows go to OUTDIR/windowed.tsv.
//     bench table [-o OUTDIR]
//         OUTDIR/windowed.tsv as a Markdown table per configuration: median [min-max] of the runs. gpu ms is the GPU
//         3D engine time per present (gpu % of a second over presents per second).
//     bench wpr -d DIR -s SCRIPT -o TRACE.etl
//         Windows only, elevated: WPR trace (CPU and GPU profiles) of one run of DIR\kichijoji.exe; open the .etl in
//         Windows Performance Analyzer for per-thread CPU and D3D12 GPU time.
//
// BIN and DISC default to build/linux64-release/kichijoji and build/disc, on Windows to the win64-release package.
using System.Diagnostics;
using System.Globalization;
using System.Text;
using System.Text.RegularExpressions;

string tools = AppContext.GetData("EntryPointFilePath") is string entry ? Path.GetDirectoryName(entry)! : Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, ".."));
string root = Path.GetDirectoryName(tools)!;
try
{
    return args switch
    {
        ["headless", .. var rest] => RunHeadless(rest),
        ["windowed", .. var rest] => RunWindowed(rest),
        ["wpr", .. var rest] => RunWpr(rest),
        ["table", .. var rest] => RunTable(rest),
        _ => PrintUsage(),
    };
}
catch (Exception e) when (e is InvalidOperationException or IOException or FormatException or ArgumentException)
{
    Console.Error.WriteLine(e.Message);
    return 1;
}

static int PrintUsage()
{
    Console.Error.WriteLine("usage: bench headless|windowed|wpr [options] [SCENE...] (see tools/bench.cs)");
    return 2;
}

Options ParseOptions(string[] argv, string valueFlags, string boolFlags, out List<string> scenes)
{
    var o = new Options();
    bool win = OperatingSystem.IsWindows();
    string pkg = Path.Combine(root, "build", "win64-release", "package");
    o.Bin = win ? Path.Combine(pkg, "kichijoji.exe") : Path.Combine(root, "build", "linux64-release", "kichijoji");
    o.Disc = win ? Path.Combine(pkg, "data") : Path.Combine(root, "build", "disc");
    o.Out = Path.Combine(root, "build", "bench");
    scenes = [];
    for (int i = 0; i < argv.Length; i++)
    {
        string a = argv[i];
        if (a.Length == 2 && a[0] == '-' && valueFlags.Contains(a[1]))
        {
            if (++i >= argv.Length) throw new ArgumentException($"{a} needs a value");
            string v = argv[i];
            switch (a[1])
            {
                case 'n': o.Runs = int.Parse(v); break;
                case 'w': o.Warmup = int.Parse(v); break;
                case 'b': o.Bin = v; break;
                case 'd': o.Disc = v; break;
                case 's': o.Scale = int.Parse(v); break;
                case 'o': o.Out = v; break;
                case 't': o.Seconds = int.Parse(v); break;
                case 'c': o.Crt = v is "on" ? true : v is "off" ? false : throw new ArgumentException("-c is on or off"); break;
                case 'a': o.Args.Add(v); break;
                case 'v': o.Vsync = v is "on" ? "true" : v is "off" ? "false" : throw new ArgumentException("-v is on or off"); break;
            }
        }
        else if (a == "-p" && boolFlags.Contains('p'))
            o.Perf = true;
        else if (a == "-u" && boolFlags.Contains('u'))
            o.Uncapped = true;
        else if (a.StartsWith('-'))
            throw new ArgumentException($"unknown option {a}");
        else
            scenes.Add(a);
    }
    // Runs start in their own directories, so the paths must not be relative.
    o.Bin = Path.GetFullPath(o.Bin);
    o.Disc = Path.GetFullPath(o.Disc);
    o.Out = Path.GetFullPath(o.Out);
    return o;
}

Dictionary<string, string> ReadScenes()
{
    var map = new Dictionary<string, string>();
    foreach (var line in File.ReadLines(Path.Combine(tools, "bench", "scenes.tsv")))
    {
        if (line.StartsWith('#') || line.Length == 0) continue;
        var f = line.Split('\t');
        map[f[0]] = Path.Combine(root, "driver", "scripts", f[1]);
    }
    return map;
}

int RunHeadless(string[] argv)
{
    var o = ParseOptions(argv, "nwbdso", "p", out var scenes);
    if (!argv.Contains("-n")) o.Runs = 7;
    if (!argv.Contains("-w")) o.Warmup = 2;
    var map = ReadScenes();
    if (scenes.Count == 0) scenes = map.Keys.ToList();
    foreach (var scene in scenes)
    {
        string script = map.GetValueOrDefault(scene) ?? "";
        if (!File.Exists(script)) throw new InvalidOperationException($"{scene}: no script");
        string dir = Path.Combine(o.Out, scene);
        Directory.CreateDirectory(dir);
        var ms = new List<double>();
        string log = Path.Combine(dir, "run.log");
        for (int i = 1; i <= o.Runs + o.Warmup; i++)
        {
            Exec(o.Bin, ["--headless", $"--disc={o.Disc}", $"--script={script}", $"--render.internal_scale={o.Scale}"], dir, log);
            var m = Regex.Match(File.ReadAllText(log), @"headless: ([0-9.]+) ms per frame");
            if (!m.Success) throw new InvalidOperationException($"{scene}: no timing, see {log}");
            if (i > o.Warmup) ms.Add(double.Parse(m.Groups[1].Value, CultureInfo.InvariantCulture));
        }
        File.WriteAllLines(Path.Combine(dir, "ms.txt"), ms.Select(v => v.ToString(CultureInfo.InvariantCulture)));
        Console.WriteLine($"{scene,-10} scale={o.Scale} ms/frame  {FormatStats(ms)}");
        foreach (var l in File.ReadLines(log).Where(l => l.Contains("renderer: ")).Take(2))
            Console.WriteLine("    " + l[(l.IndexOf("renderer: ") + "renderer: ".Length)..]);
        if (o.Perf)
            RecordPerf(o, scene, script, dir);
    }
    return 0;
}

static void RecordPerf(Options o, string scene, string script, string dir)
{
    if (!OperatingSystem.IsLinux()) throw new InvalidOperationException("-p needs perf, which is Linux only");
    string data = Path.Combine(dir, scene + ".perf.data");
    Exec("perf", ["record", "-F", "999", "-g", "-o", data, o.Bin, "--headless", $"--disc={o.Disc}", $"--script={script}",
        $"--render.internal_scale={o.Scale}"], dir, Path.Combine(dir, "perf.log"));
    string report = Capture("perf", ["report", "-i", data, "--no-children", "--sort", "symbol", "--stdio"]);
    var top = report.Split('\n').Where(l => !l.StartsWith('#') && l.Trim().Length > 0 && l.Contains('%')).Take(25);
    string topPath = Path.Combine(dir, scene + ".top.txt");
    File.WriteAllLines(topPath, top);
    Console.WriteLine($"    top symbols: {topPath}");
}

int RunWindowed(string[] argv)
{
    var o = ParseOptions(argv, "nbdvsocta", "u", out var scenes);
    if (!argv.Contains("-n")) o.Runs = 5;
    var map = ReadScenes();
    if (scenes.Count == 0) scenes = map.Keys.ToList();
    Directory.CreateDirectory(o.Out);
    double idle = MeasureGpu(null, 5).DefaultIfEmpty(0).Average();
    Console.WriteLine(string.Create(CultureInfo.InvariantCulture, $"gpu idle {idle:F2} % (3D engine, all host processes)"));
    string table = Path.Combine(o.Out, "windowed.tsv");
    if (!File.Exists(table))
        File.WriteAllText(table, "scene\tscale\tcrt\tvsync\tuncapped\trun\tseconds\tcpu\tthreads\tgpu\tgpu_idle\tpresents_s\tp50_ms\tp99_ms\tframes_s\n");
    foreach (var scene in scenes)
    {
        string script = map.GetValueOrDefault(scene) ?? "";
        if (!File.Exists(script)) throw new InvalidOperationException($"{scene}: no script");
        string dir = Path.Combine(o.Out, $"{scene}-s{o.Scale}-crt{(o.Crt ? 1 : 0)}-v{o.Vsync}{(o.Uncapped ? "-u" : "")}");
        Directory.CreateDirectory(dir);
        List<double> cpu = [], gpu = [], pps = [], p50 = [], p99 = [], fps = [];
        var threads = new Dictionary<string, List<double>>();
        for (int i = 0; i < o.Runs; i++)
        {
            var r = MeasureRun(o, script, dir);
            cpu.Add(r.Cpu);
            if (r.Gpu is { } g) gpu.Add(OperatingSystem.IsWindows() ? g : Math.Max(0, g - idle));
            pps.Add(r.Presents); p50.Add(r.P50); p99.Add(r.P99); fps.Add(r.Frames);
            foreach (var (name, v) in r.Threads)
                (threads.TryGetValue(name, out var l) ? l : threads[name] = []).Add(v);
            File.AppendAllText(table, string.Create(CultureInfo.InvariantCulture,
                $"{scene}\t{o.Scale}\t{(o.Crt ? "on" : "off")}\t{o.Vsync}\t{o.Uncapped}\t{i}\t{r.Seconds:F2}\t{r.Cpu:F2}\t" +
                $"{string.Join(',', r.Threads.Select(t => $"{t.Key}={t.Value:F2}"))}\t{r.Gpu:F2}\t{idle:F2}\t{r.Presents:F1}\t{r.P50:F2}\t{r.P99:F2}\t{r.Frames:F1}\n"));
        }
        Console.WriteLine($"{scene,-8} scale={o.Scale} crt={(o.Crt ? "on" : "off")} vsync={o.Vsync}{(o.Uncapped ? " uncapped" : "")}");
        Console.WriteLine($"  cpu %       {FormatStats(cpu)}");
        foreach (var (name, v) in threads.OrderByDescending(t => t.Value.Average()).Where(t => t.Value.Average() >= 0.5))
            Console.WriteLine($"    {name,-16}{FormatStats(v)}");
        Console.WriteLine($"  gpu %       {FormatStats(gpu)}");
        Console.WriteLine($"  presents/s  {FormatStats(pps)}");
        Console.WriteLine($"  p50 ms      {FormatStats(p50)}");
        Console.WriteLine($"  p99 ms      {FormatStats(p99)}");
        Console.WriteLine($"  frames/s    {FormatStats(fps)}");
    }
    return 0;
}

// One windowed run: starts kichijoji, waits for the script's measure tag, measures until exit or o.Seconds.
Measurement MeasureRun(Options o, string script, string dir)
{
    string result = Path.Combine(dir, "result.txt"), frameLog = Path.Combine(dir, "frames.txt"), settings = Path.Combine(dir, "settings.toml");
    foreach (var f in new[] { result, frameLog, settings })
        File.Delete(f);
    var psi = new ProcessStartInfo(o.Bin) { WorkingDirectory = dir, UseShellExecute = false, RedirectStandardOutput = true, RedirectStandardError = true };
    foreach (var a in new[] { $"--disc={o.Disc}", $"--script={script}", $"--settings={settings}", $"--frame-log={frameLog}",
        $"--log-dir={dir}", $"--display.vsync={o.Vsync}", $"--render.internal_scale={o.Scale}",
        $"--display.screen_filter={(o.Crt ? "crt" : "nearest")}", "--display.screen_mode=windowed", "--display.scale=3" })
        psi.ArgumentList.Add(a);
    if (o.Uncapped) psi.ArgumentList.Add("--uncapped");
    foreach (var a in o.Args)
        psi.ArgumentList.Add(a);
    using var log = new StreamWriter(Path.Combine(dir, "run.log"), false, new UTF8Encoding(false));
    using var p = Process.Start(psi) ?? throw new InvalidOperationException($"{nameof(MeasureRun)}: cannot start {o.Bin}");
    void Write(object _, DataReceivedEventArgs e) { if (e.Data != null) lock (log) log.WriteLine(e.Data); }
    p.OutputDataReceived += Write;
    p.ErrorDataReceived += Write;
    p.BeginOutputReadLine();
    p.BeginErrorReadLine();
    while (!p.HasExited && !(File.Exists(result) && ReadShared(result).Contains(" tag measure ")))
        Thread.Sleep(20);
    if (p.HasExited) throw new InvalidOperationException($"{script}: ended before its measure tag, see {dir}");
    var start = Stopwatch.StartNew();
    double cpuStart = p.TotalProcessorTime.TotalSeconds;
    var threadsStart = ReadThreadTimes(p.Id);
    var threadsEnd = new Dictionary<int, (string Name, double Seconds)>(threadsStart);
    double cpuEnd = cpuStart, seconds = 0;
    var gpuTask = Task.Run(() => MeasureGpu(OperatingSystem.IsWindows() ? p.Id : null, o.Seconds));
    while (!p.WaitForExit(250))
    {
        try { cpuEnd = p.TotalProcessorTime.TotalSeconds; foreach (var (tid, t) in ReadThreadTimes(p.Id)) threadsEnd[tid] = t; seconds = start.Elapsed.TotalSeconds; }
        catch (InvalidOperationException) { }
        if (start.Elapsed.TotalSeconds >= o.Seconds) { p.Kill(); break; }
    }
    p.WaitForExit();
    var gpu = gpuTask.Result.Take(Math.Max(1, (int)seconds - 1)).ToList();
    var threads = new Dictionary<string, double>();
    foreach (var (tid, t) in threadsEnd)
    {
        double before = threadsStart.TryGetValue(tid, out var b) ? b.Seconds : 0;
        threads[t.Name] = threads.GetValueOrDefault(t.Name) + (t.Seconds - before) / seconds * 100;
    }
    // Present times after the tag's vblank, and the game frames from the tag to exit by the vblank counts in result.txt.
    var tag = Regex.Match(ReadShared(result), @" tag measure ok frame=(\d+) vsync=(\d+)");
    var exit = Regex.Match(ReadShared(result), @" exit ok frame=(\d+) vsync=(\d+)");
    uint tagVblank = uint.Parse(tag.Groups[2].Value);
    var presents = File.Exists(frameLog) ? ReadShared(frameLog).Split('\n').Where(l => l.Contains(' '))
        .Select(l => l.Split(' ')).Select(f => (Ns: long.Parse(f[0]), Vblank: uint.Parse(f[1]))).Where(f => f.Vblank >= tagVblank).ToList() : [];
    var gaps = presents.Zip(presents.Skip(1), (a, b) => (b.Ns - a.Ns) / 1e6).Order().ToList();
    double span = presents.Count > 1 ? (presents[^1].Ns - presents[0].Ns) / 1e9 : 0;
    double frames = 0;
    if (exit.Success && span > 0)
    {
        uint exitVblank = uint.Parse(exit.Groups[2].Value);
        var inside = presents.Where(f => f.Vblank <= exitVblank).ToList();
        if (inside.Count > 1)
            frames = (double.Parse(exit.Groups[1].Value) - double.Parse(tag.Groups[1].Value)) / ((inside[^1].Ns - inside[0].Ns) / 1e9);
    }
    return new Measurement(seconds, (cpuEnd - cpuStart) / seconds * 100, threads, gpu.Count > 0 ? gpu.Average() : null,
        span > 0 ? (presents.Count - 1) / span : 0, Percentile(gaps, 0.5), Percentile(gaps, 0.99), frames);
}

static double Percentile(List<double> sorted, double q) => sorted.Count == 0 ? 0 : sorted[Math.Min(sorted.Count - 1, (int)(q * sorted.Count))];

static string ReadShared(string path)
{
    using var f = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
    return new StreamReader(f).ReadToEnd();
}

// CPU seconds per thread id with the thread's name, from /proc (Linux); empty elsewhere.
static Dictionary<int, (string Name, double Seconds)> ReadThreadTimes(int pid)
{
    var times = new Dictionary<int, (string, double)>();
    if (OperatingSystem.IsWindows())
    {
        try
        {
            using var p = Process.GetProcessById(pid);
            foreach (ProcessThread t in p.Threads)
                times[t.Id] = (GetThreadName(t.Id), t.TotalProcessorTime.TotalSeconds);
        }
        catch (Exception e) when (e is InvalidOperationException or ArgumentException or System.ComponentModel.Win32Exception) { }
        return times;
    }
    if (!OperatingSystem.IsLinux()) return times;
    try
    {
        foreach (var task in Directory.GetDirectories($"/proc/{pid}/task"))
        {
            string stat;
            try { stat = File.ReadAllText(Path.Combine(task, "stat")); }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException) { continue; }
            int open = stat.IndexOf('('), close = stat.LastIndexOf(')');
            var f = stat[(close + 2)..].Split(' ');
            // utime and stime are fields 14 and 15 of stat, in clock ticks of 100 Hz.
            times[int.Parse(Path.GetFileName(task))] = (stat[(open + 1)..close], (double.Parse(f[11]) + double.Parse(f[12])) / 100);
        }
    }
    catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
    return times;
}

// The thread's description (SetThreadDescription), or "tid N" when it has none; Windows.
static string GetThreadName(int tid)
{
    nint handle = Native.OpenThread(0x0800, false, (uint)tid);  // THREAD_QUERY_LIMITED_INFORMATION
    if (handle == 0) return $"tid {tid}";
    try
    {
        if (Native.GetThreadDescription(handle, out nint text) < 0 || text == 0) return $"tid {tid}";
        string name = System.Runtime.InteropServices.Marshal.PtrToStringUni(text) ?? "";
        Native.LocalFree(text);
        return name.Length > 0 ? name : "unnamed";
    }
    finally { Native.CloseHandle(handle); }
}

// Samples per second of the GPU 3D engine use summed over the process pid, or over all processes when null.
static List<double> MeasureGpu(int? pid, int seconds)
{
    string exe = OperatingSystem.IsWindows() ? "typeperf" : "/mnt/c/Windows/System32/typeperf.exe";
    var samples = new List<double>();
    if (!OperatingSystem.IsWindows() && !File.Exists(exe)) return samples;
    string filter = pid is { } id ? $"pid_{id}_" : "";
    string text = Capture(exe, [@"\GPU Engine(*engtype_3D)\Utilization Percentage", "-si", "1", "-sc", (seconds + 1).ToString()]);
    string[]? header = null;
    foreach (var line in text.Split('\n'))
    {
        var f = line.Trim().Split("\",\"").Select(x => x.Trim('"')).ToArray();
        if (f.Length < 2) continue;
        if (f[0].StartsWith("(PDH")) { header = f; continue; }
        if (header == null || !DateTime.TryParse(f[0], CultureInfo.InvariantCulture, out _)) continue;
        double sum = 0;
        for (int i = 1; i < f.Length && i < header.Length; i++)
            // An instance that ended during the sampling reads -1.
            if (header[i].Contains(filter) && double.TryParse(f[i], CultureInfo.InvariantCulture, out var d) && d > 0) sum += d;
        samples.Add(sum);
    }
    return samples.Skip(1).ToList();
}

int RunTable(string[] argv)
{
    var o = ParseOptions(argv, "o", "", out _);
    var rows = File.ReadAllLines(Path.Combine(o.Out, "windowed.tsv")).Skip(1).Select(l => l.Split('\t')).ToList();
    string Cell(IEnumerable<double> values)
    {
        var v = values.Order().ToList();
        double med = v.Count % 2 == 1 ? v[v.Count / 2] : (v[v.Count / 2 - 1] + v[v.Count / 2]) / 2;
        return string.Create(CultureInfo.InvariantCulture, $"{med:F1} [{v[0]:F1}-{v[^1]:F1}]");
    }
    double Thread(string[] r, string name) =>
        r[8].Split(',').Select(t => t.Split('=')).Where(t => t[0] == name).Sum(t => double.Parse(t[1], CultureInfo.InvariantCulture));
    double Num(string[] r, int i) => double.TryParse(r[i], CultureInfo.InvariantCulture, out var d) ? d : 0;
    Console.WriteLine("| scene | scale | crt | vsync | uncapped | n | cpu % | main % | game % | vblank % | gpu % | gpu ms | presents/s | p50 ms | p99 ms | frames/s |");
    Console.WriteLine("|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|");
    foreach (var g in rows.GroupBy(r => string.Join('\t', r.Take(5))))
    {
        var k = g.Key.Split('\t');
        var r = g.ToList();
        Console.WriteLine($"| {string.Join(" | ", k)} | {r.Count} | {Cell(r.Select(x => Num(x, 7)))} | {Cell(r.Select(x => Thread(x, "kichijoji")))} | " +
            $"{Cell(r.Select(x => Thread(x, "game")))} | {Cell(r.Select(x => Thread(x, "vblank")))} | {Cell(r.Select(x => Num(x, 9)))} | " +
            $"{Cell(r.Select(x => Num(x, 11) > 0 ? Num(x, 9) * 10 / Num(x, 11) : 0))} | {Cell(r.Select(x => Num(x, 11)))} | " +
            $"{Cell(r.Select(x => Num(x, 12)))} | {Cell(r.Select(x => Num(x, 13)))} | {Cell(r.Select(x => Num(x, 14)))} |");
    }
    return 0;
}

int RunWpr(string[] argv)
{
    if (!OperatingSystem.IsWindows()) throw new InvalidOperationException("wpr is Windows only");
    string? dir = null, script = null, trace = null;
    for (int i = 0; i + 1 < argv.Length; i += 2)
        switch (argv[i])
        {
            case "-d": dir = argv[i + 1]; break;
            case "-s": script = argv[i + 1]; break;
            case "-o": trace = argv[i + 1]; break;
            default: throw new ArgumentException($"unknown option {argv[i]}");
        }
    if (dir == null || script == null || trace == null) return PrintUsage();
    var psi = new ProcessStartInfo("wpr", ["-start", "CPU", "-start", "GPU", "-filemode"]) { UseShellExecute = false };
    Process.Start(psi)!.WaitForExit();
    using (var p = Process.Start(new ProcessStartInfo(Path.Combine(dir, "kichijoji.exe"), [$"--disc={Path.Combine(dir, "data")}", $"--script={script}"])
        { WorkingDirectory = dir, UseShellExecute = false })!)
        p.WaitForExit();
    var stop = Process.Start(new ProcessStartInfo("wpr", ["-stop", trace]) { UseShellExecute = false })!;
    stop.WaitForExit();
    return stop.ExitCode;
}

static string FormatStats(List<double> v)
{
    if (v.Count == 0) return "no data";
    var s = v.Order().ToList();
    double mean = s.Average(), sd = Math.Sqrt(s.Sum(x => (x - mean) * (x - mean)) / s.Count);
    double med = s.Count % 2 == 1 ? s[s.Count / 2] : (s[s.Count / 2 - 1] + s[s.Count / 2]) / 2;
    return string.Create(CultureInfo.InvariantCulture, $"n={s.Count} min={s[0]:F3} median={med:F3} mean={mean:F3} max={s[^1]:F3} sd={sd:F3}");
}

static void Exec(string exe, string[] argv, string cwd, string logPath)
{
    var psi = new ProcessStartInfo(exe) { WorkingDirectory = cwd, UseShellExecute = false, RedirectStandardOutput = true, RedirectStandardError = true };
    foreach (var a in argv) psi.ArgumentList.Add(a);
    using var log = new StreamWriter(logPath, false, new UTF8Encoding(false));
    using var p = Process.Start(psi) ?? throw new InvalidOperationException($"{nameof(Exec)}: cannot start {exe}");
    void Write(object _, DataReceivedEventArgs e) { if (e.Data != null) lock (log) log.WriteLine(e.Data); }
    p.OutputDataReceived += Write;
    p.ErrorDataReceived += Write;
    p.BeginOutputReadLine();
    p.BeginErrorReadLine();
    p.WaitForExit();
}

static string Capture(string exe, string[] argv)
{
    var psi = new ProcessStartInfo(exe) { UseShellExecute = false, RedirectStandardOutput = true, RedirectStandardError = true };
    foreach (var a in argv) psi.ArgumentList.Add(a);
    using var p = Process.Start(psi) ?? throw new InvalidOperationException($"{nameof(Capture)}: cannot start {exe}");
    var err = p.StandardError.ReadToEndAsync();
    string output = p.StandardOutput.ReadToEnd();
    p.WaitForExit();
    return output;
}

class Options
{
    public int Runs = 5, Warmup = 2, Scale = 1, Seconds = 15;
    public string Bin = "", Disc = "", Out = "", Vsync = "true";
    public bool Perf, Uncapped, Crt;
    public List<string> Args = [];
}

record Measurement(double Seconds, double Cpu, Dictionary<string, double> Threads, double? Gpu, double Presents, double P50, double P99, double Frames);

static class Native
{
    [System.Runtime.InteropServices.DllImport("kernel32")] public static extern nint OpenThread(uint access, bool inherit, uint id);
    [System.Runtime.InteropServices.DllImport("kernel32")] public static extern int GetThreadDescription(nint thread, out nint text);
    [System.Runtime.InteropServices.DllImport("kernel32")] public static extern nint LocalFree(nint memory);
    [System.Runtime.InteropServices.DllImport("kernel32")] public static extern bool CloseHandle(nint handle);
}
