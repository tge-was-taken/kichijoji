// Runs the PS1 driver (driver/) on Redux and the release port, and the sweeps built on it.
//
//     driver run SCRIPT OUTDIR [REDUX_ARG...]        one Redux boot of SCRIPT with OUTDIR as PCdrv root and working directory
//     driver scripts OUT_DIR SCRIPT...               one run per script into OUT_DIR/<script name>, two at a time
//     driver frame FRAME OUT                         Redux's VRAM after frame FRAME (vram-01.bin, png/tag-01.png)
//     driver phases OUT_DIR                          names each run of OUT_DIR and writes its per-tag function lists
//     driver template redux|port OUTDIR LANES TEMPLATE ID...   one boot per id in 1-12 lanes; @ID@ is the id with ':' as
//                                                    spaces, @1@ to @4@ its fields; completed runs are kept
//     driver ids KIND                                ids of a sweep kind
//     driver sweep KIND... [--both]                  every id of each kind on Redux (and the port) into runtime/sweeps/KIND
//     driver table RUNS_DIR OUT.tsv                  RUNS_DIR/<id>/result.txt to id, status, fields
//     driver compare REDUX.tsv PORT.tsv [IDS]        ids that run on both, fail on both, fail on one
//     driver soak OUTDIR LANES FRAMES SEED...        one port run of `soak SEED FRAMES` per seed (A-B for a range) in
//                                                    1-4 lanes into OUTDIR/<seed>, then `driver crashes OUTDIR`
//     driver crashes OUTDIR                          the crashes, aborts and bad reads of OUTDIR's runs grouped by
//                                                    cause and stack into OUTDIR/crashes.tsv
//
// Options, anywhere in the arguments: --work=DIR, --iso=FILE, --redux=EXE, --driver=ELF, --port=EXE, --assets=DIR, --lanes=N,
// --lanes-lock=DIR, --timeout-wall=SECONDS, --max-frames=N, --sweep-store=DIR (off disables), --run-args=TEXT, --port-args=TEXT,
// --states=DIR (soak: save states a seed may start from), --window=true (soak: a window, not headless; not frame exact).
using System.Collections.Concurrent;
using System.Diagnostics;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;

var (options, others) = SplitOptions(args, "work", "iso", "redux", "driver", "port", "assets", "lanes", "lanes-lock", "timeout-wall", "max-frames", "sweep-store", "run-args", "port-args", "states", "window");
var cfg = Config.Read(options);
try
{
    return others switch
    {
        ["run", var script, var outDir, .. var extra] => RunRedux(cfg, script, outDir, extra),
        ["scripts", var outDir, .. var scripts] when scripts.Length > 0 => RunScripts(cfg, outDir, scripts),
        ["frame", var frame, var outDir] => DumpFrame(cfg, int.Parse(frame), outDir),
        ["phases", var outDir] => WritePhases(cfg, outDir),
        ["template", var target, var outDir, var lanes, var template, .. var ids] when ids.Length > 0 =>
            RunTemplate(cfg, target, outDir, int.Parse(lanes), template, ids),
        ["ids", var kind] => WriteIds(cfg, kind),
        ["sweep", .. var rest] when rest.Length > 0 => RunSweeps(cfg, rest),
        ["table", var runs, var outPath] => WriteTable(runs, outPath),
        ["compare", var redux, var port] => WriteCompare(redux, port, null),
        ["compare", var redux, var port, var ids] => WriteCompare(redux, port, ids),
        ["soak", var outDir, var lanes, var frames, .. var seeds] when seeds.Length > 0 =>
            RunSoak(cfg, outDir, int.Parse(lanes), int.Parse(frames), seeds, options.GetValueOrDefault("states"),
                options.GetValueOrDefault("window") == "true"),
        ["crashes", var outDir] => WriteCrashes(outDir),
        _ => PrintUsage(),
    };
}
catch (Exception e) when (e is InvalidOperationException or IOException or FormatException)
{
    Console.Error.WriteLine(e.Message);
    return 1;
}

// Takes the --name=VALUE options out of the arguments; the other arguments are returned in order.
static (Dictionary<string, string>, string[]) SplitOptions(string[] args, params string[] names)
{
    var options = new Dictionary<string, string>();
    var rest = new List<string>();
    foreach (string a in args)
    {
        string? name = names.FirstOrDefault(n => a.StartsWith("--" + n + "=", StringComparison.Ordinal));
        if (name != null) options[name] = a[(name.Length + 3)..];
        else rest.Add(a);
    }
    return (options, rest.ToArray());
}

static int PrintUsage()
{
    Console.Error.WriteLine("usage: driver run|scripts|frame|phases|template|ids|sweep|table|compare|soak|crashes ... (see tools/driver.cs)");
    return 2;
}

static int RunRedux(Config cfg, string script, string outDir, string[] extra)
{
    string iso = cfg.Iso ?? Path.Combine(cfg.Work, "data", "ps1", "image", "smt1-jp.cue");
    string funcs = Path.Combine(cfg.Runtime, "smt1_funcs.txt");
    string driver = cfg.Driver ?? Path.Combine(cfg.ReduxDir, "build", $"driver_smt1.elf");
    outDir = Path.GetFullPath(outDir);
    Directory.CreateDirectory(outDir);
    File.Copy(script, Path.Combine(outDir, "script.txt"), true);
    foreach (var name in new[] { "result.txt", "counts.tsv", "tags.tsv", "indirect.tsv" })
        File.Delete(Path.Combine(outDir, name));
    foreach (var f in Directory.GetFiles(outDir, "state-*.sstate"))
        File.Delete(f);
    var a = new List<string>
    {
        "-no-ui", "-testmode", "-run", "-8mb", "-interpreter", "-fastboot",
        "-bios", Path.Combine(cfg.Assets, "bios", "SCPH1001.BIN"), "-iso", iso,
        "-memcard1", Path.Combine(outDir, "memcard1.mcd"), "-memcard2", Path.Combine(outDir, "memcard2.mcd"),
        "-pcdrv", "-pcdrvbase", outDir, "-driver", driver,
        "-trace-funcs", funcs, "-trace-dir", outDir,
    };
    a.AddRange(extra);
    string log = Path.Combine(outDir, "redux.log");
    int status = Exec(cfg.Redux, a, outDir, log, 0, new());
    File.AppendAllText(log, $"exit {status}\n");
    return status;
}

static int RunScripts(Config cfg, string outDir, string[] scripts)
{
    var extra = SplitArgs(cfg.RunArgs ?? "-trace-png-every 120 -trace-wall-seconds 1500");
    Directory.CreateDirectory(outDir);
    Parallel.ForEach(scripts, new ParallelOptions { MaxDegreeOfParallelism = 2 }, script =>
    {
        string dir = Path.Combine(outDir, Path.GetFileNameWithoutExtension(script));
        RunRedux(cfg, script, dir, extra);
        string last = File.ReadLines(Path.Combine(dir, "redux.log")).LastOrDefault() ?? "";
        Console.WriteLine($"{Path.GetFileName(dir)}: {last}");
    });
    return 0;
}

// Redux frame R is the port's frame R + 38 (docs/design.md).
static int DumpFrame(Config cfg, int frame, string outDir)
{
    Directory.CreateDirectory(outDir);
    string script = Path.Combine(outDir, "frame.txt");
    File.WriteAllText(script, $"pace on\nwait {frame - 1}\ntag frame{frame}\nwait 2\nexit\n");
    if (RunRedux(cfg, script, outDir, ["-trace-wall-seconds", "900"]) != 0)
        return 1;
    string tag = $"tag frame{frame} ok frame={frame} ";
    if (!File.ReadLines(Path.Combine(outDir, "result.txt")).Any(l => l.Contains(tag)))
    {
        Console.Error.WriteLine($"tag not at frame {frame}");
        return 1;
    }
    return 0;
}

static int WritePhases(Config cfg, string outDir)
{
    string input = cfg.IdaInput;
    string names = Path.Combine(cfg.Runtime, "smt1_names.tsv"), exe = Path.Combine(input, "SLPS_031.70"), ovl = Path.Combine(input, "ovl"), phaseOut = cfg.Runtime;
    foreach (var run in Directory.GetDirectories(outDir).Order())
    {
        string counts = Path.Combine(run, "counts.tsv"), named = Path.Combine(run, "named.tsv");
        if (!File.Exists(counts)) continue;
        string name = Path.GetFileName(run);
        Console.WriteLine($"{name}: {Capture(cfg.Ps1Trace, ["join", names, exe, ovl, counts, named]).Trim()}");
        foreach (var line in Capture(cfg.Ps1Trace, ["phases", named, Path.Combine(phaseOut, $"phase_{name}")]).Split('\n', StringSplitOptions.RemoveEmptyEntries))
            Console.WriteLine($"  {line}");
    }
    return 0;
}

static int RunTemplate(Config cfg, string target, string outDir, int lanes, string template, string[] ids)
{
    if (lanes is < 1 or > 12) throw new InvalidOperationException($"{nameof(RunTemplate)}: lanes must be 1-12");
    bool redux = target switch { "redux" => true, "port" => false, _ => throw new InvalidOperationException($"{nameof(RunTemplate)}: target {target} is not redux or port") };
    outDir = Path.GetFullPath(outDir);
    Directory.CreateDirectory(outDir);
    template = Path.GetFullPath(template);
    string buildDir = Path.Combine(redux ? cfg.ReduxDir : Path.Combine(cfg.DriverDir, "port"), "build");
    Directory.CreateDirectory(buildDir);
    string lockDir = cfg.LanesLock ?? Path.Combine(buildDir, "lanes.lock");
    try { Directory.CreateDirectory(lockDir + ".tmp"); Directory.Move(lockDir + ".tmp", lockDir); }
    catch (IOException) { Directory.Delete(lockDir + ".tmp"); throw new InvalidOperationException($"another batch holds {lockDir}"); }
    try
    {
        // The batch keeps its own copy of the binary, so a rebuild does not change it midway.
        string copy, elfHash = "";
        if (redux)
        {
            copy = Path.Combine(outDir, "driver_smt1.elf");
            File.Copy(cfg.Driver ?? Path.Combine(cfg.ReduxDir, "build", "driver_smt1.elf"), copy, true);
            elfHash = Convert.ToHexStringLower(SHA256.HashData(File.ReadAllBytes(copy)));
        }
        else
        {
            copy = Path.Combine(outDir, OperatingSystem.IsWindows() ? "kichijoji.exe" : "kichijoji");
            File.Copy(cfg.PortExe, copy, true);
            if (OperatingSystem.IsWindows())
                foreach (var dll in Directory.GetFiles(Path.GetDirectoryName(cfg.PortExe)!, "*.dll"))
                    File.Copy(dll, Path.Combine(outDir, Path.GetFileName(dll)), true);
        }
        var cfgRun = redux ? cfg with { Driver = copy } : cfg;
        var logLock = new object();
        var tasks = Enumerable.Range(0, lanes).Select(lane => Task.Run(() =>
        {
            for (int i = lane; i < ids.Length; i += lanes)
            {
                string ln = redux ? RunReduxId(cfgRun, outDir, template, ids[i], elfHash) : RunPortId(cfgRun, outDir, copy, template, ids[i]);
                lock (logLock) File.AppendAllText(Path.Combine(outDir, "lanes.log"), ln);
            }
        })).ToArray();
        Task.WaitAll(tasks);
    }
    finally { Directory.Delete(lockDir); }
    return WriteTable(outDir, outDir + ".tsv");
}

static string FillTemplate(string template, string id)
{
    var f = id.Split(':');
    string text = File.ReadAllText(template).Replace("@ID@", string.Join(' ', f));
    for (int k = 0; k < 4; k++)
        text = text.Replace($"@{k + 1}@", k < f.Length ? f[k] : "");
    return text;
}

static string RunReduxId(Config cfg, string outDir, string template, string id, string elfHash)
{
    string dir = Path.Combine(outDir, id), complete = Path.Combine(dir, "complete");
    if (File.Exists(complete)) return "";
    Directory.CreateDirectory(dir);
    string input = Path.Combine(dir, "input.txt");
    File.WriteAllText(input, FillTemplate(template, id));
    int wall = cfg.TimeoutWall ?? 120, frames = cfg.MaxFrames ?? 18000;
    string? store = cfg.SweepStore == "off" ? null : cfg.SweepStore;
    string key = "";
    if (store != null)
    {
        key = elfHash + "-" + Convert.ToHexStringLower(SHA256.HashData(Encoding.UTF8.GetBytes(File.ReadAllText(input) + $"{wall} {frames}\n")));
        string hit = Path.Combine(store, key);
        if (File.Exists(Path.Combine(hit, "complete")))
        {
            File.Copy(Path.Combine(hit, "result.txt"), Path.Combine(dir, "result.txt"), true);
            File.Copy(Path.Combine(hit, "complete"), complete, true);
            return $"{id}\t{File.ReadAllText(complete).Trim()}\n";
        }
    }
    int status = RunRedux(cfg, input, dir, ["-trace-wall-seconds", wall.ToString(), "-trace-max-frames", frames.ToString()]);
    string counts = Path.Combine(dir, "counts.tsv");
    if (File.Exists(counts))
    {
        string ovl = Path.Combine(cfg.IdaInput, "ovl");
        var r = Run(cfg.Ps1Trace, ["join", Path.Combine(cfg.Runtime, "smt1_names.tsv"), Path.Combine(cfg.IdaInput, "SLPS_031.70"), ovl, counts, Path.Combine(dir, "named.tsv")]);
        if (r.Status != 0) status = r.Status;
    }
    // Keep the result, traces and the tag PNGs; savestates and memory cards are 1-2 MB each.
    foreach (var f in Directory.GetFiles(dir, "state-*.sstate").Concat(Directory.GetFiles(dir, "memcard*.mcd")))
        File.Delete(f);
    File.WriteAllText(complete, status + "\n");
    if (store != null && File.Exists(Path.Combine(dir, "result.txt")))
    {
        string tmp = Path.Combine(store, key + ".tmp");
        Directory.CreateDirectory(tmp);
        File.Copy(Path.Combine(dir, "result.txt"), Path.Combine(tmp, "result.txt"), true);
        File.Copy(complete, Path.Combine(tmp, "complete"), true);
        string final = Path.Combine(store, key);
        if (Directory.Exists(final)) Directory.Delete(final, true);
        Directory.Move(tmp, final);
    }
    return $"{id}\t{status}\n";
}

static string RunPortId(Config cfg, string outDir, string exe, string template, string id)
{
    string dir = Path.Combine(outDir, id), complete = Path.Combine(dir, "complete");
    if (File.Exists(complete)) return "";
    if (Directory.Exists(dir)) Directory.Delete(dir, true);
    Directory.CreateDirectory(dir);
    string script = Path.Combine(dir, "script.txt");
    File.WriteAllText(script, FillTemplate(template, id));
    // The run's own card, which does not exist yet: the port creates it when the game first writes, as a new card.
    var a = new List<string> { "--headless", $"--script={script}", $"--card={Path.Combine(dir, "memory-card.mcd")}" };
    a.AddRange(SplitArgs(cfg.PortArgs ?? ""));
    int status = Exec(exe, a, dir, Path.Combine(dir, "kichijoji.log"), cfg.TimeoutWall ?? 180, new());
    File.WriteAllText(complete, status + "\n");
    return $"{id}\t{status}\n";
}

static List<string> GetSweepIds(Config cfg, string kind)
{
    return Capture(cfg.SweepTool, ["ids", kind, cfg.Catalog]).Split('\n', StringSplitOptions.RemoveEmptyEntries).Select(l => l.TrimEnd('\r')).ToList();
}

static int WriteIds(Config cfg, string kind)
{
    foreach (var id in GetSweepIds(cfg, kind)) Console.WriteLine(id);
    return 0;
}

static int RunSweeps(Config cfg, string[] argv)
{
    bool both = argv.Contains("--both");
    string runs = Path.Combine(cfg.Runtime, "sweeps");
    int lanes = cfg.Lanes ?? 12;
    foreach (var kind in argv.Where(a => a != "--both"))
    {
        var ids = GetSweepIds(cfg, kind).ToArray();
        string template = Path.Combine(cfg.DriverDir, "scripts", "sweeps", $"{kind}.txt");
        RunTemplate(cfg, "redux", Path.Combine(runs, kind), lanes, template, ids);
        if (!both) continue;
        Directory.CreateDirectory(Path.Combine(runs, "port"));
        RunTemplate(cfg, "port", Path.Combine(runs, "port", kind), lanes, template, ids);
        WriteCompare(Path.Combine(runs, kind + ".tsv"), Path.Combine(runs, "port", kind + ".tsv"), null);
    }
    return 0;
}

// The item line of a sweep run: its last result line that is not a start (or the start, for a crash).
static (string status, string fields) ReadResult(string resultPath)
{
    if (!File.Exists(resultPath)) return ("missing", "");
    string? start = null, last = null;
    bool done = false;
    foreach (var line in File.ReadLines(resultPath))
    {
        done |= line == "done";
        var f = line.Split(' ');
        if (f.Length < 3 || !char.IsDigit(f[0][0])) continue;
        int si = Array.FindIndex(f, x => x is "start" or "ok" or "early" or "stuck" or "missed");
        if (si < 0) continue;
        string kind = f[1];
        if (kind is "frames" or "press" or "tag" or "location" or "pace" or "movie" or "exit" or "wait" or "hold" or "answers") continue;
        if (f[si] == "start") start = line; else last = line;
    }
    // The process died when the script never reached its end.
    if (last != null && done)
    {
        var f = last.Split(' ');
        int si = Array.FindIndex(f, x => x is "ok" or "early" or "stuck" or "missed");
        return (f[si], string.Join(' ', f.Skip(si + 1)));
    }
    return start != null ? ("crash", "") : ("noitem", "");
}

static int WriteTable(string runs, string outPath)
{
    var rows = new List<string> { "id\tstatus\tfields" };
    var counts = new SortedDictionary<string, int>();
    foreach (var d in Directory.GetDirectories(runs).OrderBy(GetIdKey, StringComparer.Ordinal))
    {
        var (status, fields) = ReadResult(Path.Combine(d, "result.txt"));
        rows.Add($"{Path.GetFileName(d)}\t{status}\t{fields}");
        counts[status] = counts.GetValueOrDefault(status) + 1;
    }
    File.WriteAllLines(outPath, rows);
    Console.WriteLine(string.Join(' ', counts.Select(c => $"{c.Key} {c.Value}")) + $" ({rows.Count - 1} ids)");
    return 0;
}

static Dictionary<string, string> ReadStatuses(string path) =>
    File.ReadLines(path).Skip(1).Select(l => l.Split('\t')).Where(f => f.Length >= 2).ToDictionary(f => f[0], f => f[1]);

static int WriteCompare(string reduxPath, string portPath, string? idsPath)
{
    var redux = ReadStatuses(reduxPath);
    var port = ReadStatuses(portPath);
    var want = idsPath == null ? null : File.ReadLines(idsPath).ToHashSet();
    var kinds = new[] { "run_both", "fail_both", "port_only", "redux_only" };
    var lists = kinds.ToDictionary(k => k, _ => new List<string>());
    int same = 0;
    foreach (var id in redux.Keys.Where(id => port.ContainsKey(id) && (want == null || want.Contains(id))).OrderBy(GetIdKey, StringComparer.Ordinal))
    {
        bool reduxFail = redux[id] is not ("ok" or "early"), portFail = port[id] is not ("ok" or "early");
        lists[reduxFail && portFail ? "fail_both" : portFail ? "port_only" : reduxFail ? "redux_only" : "run_both"].Add(id);
        if (redux[id] == port[id]) same++;
    }
    Console.WriteLine($"run_both {lists["run_both"].Count} fail_both {lists["fail_both"].Count} port_only {lists["port_only"].Count} " +
        $"redux_only {lists["redux_only"].Count} (same status {same})");
    foreach (var k in kinds.Skip(1))
        if (lists[k].Count > 0) Console.WriteLine($"{k}: {string.Join(' ', lists[k])}");
    return 0;
}

static string GetIdKey(string path)
{
    var parts = Path.GetFileName(path).Split(':');
    return string.Concat(parts.Select(p => int.TryParse(p, out int v) ? v.ToString("D6") : p));
}

static string[] SplitArgs(string s) => s.Split(' ', StringSplitOptions.RemoveEmptyEntries);

static IEnumerable<long> ExpandSeeds(string[] seeds)
{
    foreach (var s in seeds)
    {
        int dash = s.IndexOf('-', 1);
        if (dash < 0) { yield return long.Parse(s); continue; }
        for (long v = long.Parse(s[..dash]), end = long.Parse(s[(dash + 1)..]); v <= end; v++) yield return v;
    }
}

static int RunSoak(Config cfg, string outDir, int lanes, int frames, string[] seedArgs, string? statesDir, bool window)
{
    if (lanes is < 1 or > 4) throw new InvalidOperationException($"{nameof(RunSoak)}: lanes must be 1-4");
    outDir = Path.GetFullPath(outDir);
    Directory.CreateDirectory(outDir);
    // The batch keeps its own copy of the binary, so a rebuild does not change it midway.
    string exe = Path.Combine(outDir, "kichijoji");
    if (!File.Exists(exe)) File.Copy(cfg.PortExe, exe);
    string[] states = statesDir != null ? Directory.GetFiles(statesDir, "*.state").Order(StringComparer.Ordinal).ToArray() : [];
    long[] seeds = ExpandSeeds(seedArgs).ToArray();
    int next = -1;
    var logLock = new object();
    var tasks = Enumerable.Range(0, lanes).Select(_ => Task.Run(() =>
    {
        for (int i; (i = Interlocked.Increment(ref next)) < seeds.Length;)
        {
            string ln = RunSoakSeed(cfg, outDir, exe, seeds[i], frames, states, window);
            lock (logLock) File.AppendAllText(Path.Combine(outDir, "lanes.log"), ln);
        }
    })).ToArray();
    Task.WaitAll(tasks);
    return WriteCrashes(outDir);
}

// One soak run; a seed whose index into the states (seed modulo states + 1) is a file starts from that save state.
static string RunSoakSeed(Config cfg, string outDir, string exe, long seed, int frames, string[] states, bool window)
{
    string dir = Path.Combine(outDir, seed.ToString()), complete = Path.Combine(dir, "complete");
    if (File.Exists(complete)) return "";
    if (Directory.Exists(dir)) Directory.Delete(dir, true);
    Directory.CreateDirectory(dir);
    long pick = states.Length > 0 ? seed % (states.Length + 1) : states.Length;
    string start = "";
    if (pick < states.Length)
    {
        File.Copy(states[pick], Path.Combine(dir, "savestate.state"));
        File.WriteAllText(Path.Combine(dir, "state.txt"), states[pick] + "\n");
        start = "title\nloadstate\nwait 60\n";
    }
    string script = Path.Combine(dir, "script.txt");
    File.WriteAllText(script, $"pace on\nmovie skip\nframes 300\n{start}soak {seed} {frames}\nexit\n");
    var a = new List<string> { $"--script={script}", $"--card={Path.Combine(dir, "memory-card.mcd")}", $"--log-dir={dir}",
        $"--settings={Path.Combine(dir, "settings.toml")}", "--play.save_states=true" };
    if (!window) a.Insert(0, "--headless");
    a.AddRange(SplitArgs(cfg.PortArgs ?? ""));
    int status = Exec(exe, a, dir, Path.Combine(dir, "output.log"), cfg.TimeoutWall ?? 3600, new());
    File.WriteAllText(complete, status + "\n");
    return $"{seed}\t{status}\n";
}

// The cause of a failed run: the crash report's cause and game stack, a sanitizer report, a bad read or the exit.
static string? GetCrashKey(string dir, int status)
{
    // output.log: the run's stdout and stderr (sanitizer reports); kichijoji.log: the port's own log.
    string[] lines = new[] { "output.log", "kichijoji.log" }.Select(f => Path.Combine(dir, f)).Where(File.Exists)
        .SelectMany(File.ReadAllLines).ToArray();
    static string Normalize(string s) => Regex.Replace(s, @"0x[0-9a-fA-F]{5,}", "0x?");
    string? report = Directory.GetFiles(dir, "crash-*.txt").FirstOrDefault();
    string? badRead = lines.Select(l => Regex.Match(l, @"a2cBadRead: read of \S+ at ([0-9A-F]{8})")).FirstOrDefault(m => m.Success)?.Groups[1].Value;
    int sanitizer = Array.FindIndex(lines, l => l.Contains("ERROR: AddressSanitizer") || l.Contains("runtime error:") ||
        l.Contains("ERROR: LeakSanitizer"));
    if (sanitizer >= 0)
    {
        string head = Regex.Replace(lines[sanitizer], @"^.*?(ERROR: |runtime error: )", "$1");
        head = Regex.Replace(head, @"(address|pc|bp|sp|thread) 0x[0-9a-f]+", "$1 ?");
        head = Regex.Replace(Regex.Replace(head, @"-?\d{3,}", "N"), @"0x[0-9a-f]+", "0x?");
        var frames = lines.Skip(sanitizer).Select(l => Regex.Match(l, @"^\s*#\d+ 0x[0-9a-f]+ in (\S+)")).Where(m => m.Success)
            .Select(m => m.Groups[1].Value).Where(f => !f.StartsWith("__") && !f.Contains("sanitizer") && !f.StartsWith("std::"))
            .Take(4);
        string where = Regex.Match(lines[sanitizer], @"\S+\.(c|cpp|h):\d+").Value;
        return $"{head} {where} @ {string.Join(" < ", frames)}".Trim();
    }
    // Without --log-dir the crash report is in kichijoji.log, after its "Crash report" line.
    int inLog = Array.FindIndex(lines, l => l.Trim() == "Crash report");
    if (report != null || inLog >= 0)
    {
        string[] r = report != null ? File.ReadAllLines(report) : lines[inLog..];
        string cause = r.Length > 1 ? Normalize(r[1].Trim()) : "?";
        cause = Regex.Replace(cause, @"at address \S+", "at address ?");
        string where = r.Length > 2 ? r[2].Trim() : "";
        return $"{cause} {where}";
    }
    if (badRead != null) return $"a2cBadRead at {badRead}";
    if (status == 0) return null;
    if (status == 137) return "wall timeout";
    string? error = lines.LastOrDefault(l => l.Contains(" error ") || l.Contains("fatal"));
    return $"exit {status}: {(error != null ? Normalize(Regex.Replace(error, @"^\s*[\d.]+ t\d+ ", "")) : "")}";
}

// The last driver frame of a run and the item lines before the end, for the replay notes.
static (int frame, string item) GetLastFrame(string dir)
{
    string result = Path.Combine(dir, "result.txt");
    if (!File.Exists(result)) return (-1, "");
    int frame = -1;
    string item = "";
    foreach (var line in File.ReadLines(result))
    {
        var m = Regex.Match(line, @" frame=(\d+)");
        if (m.Success) frame = int.Parse(m.Groups[1].Value);
        var f = line.Split(' ');
        if (f.Length > 2 && char.IsDigit(f[0][0]) && f[1] is not ("hold" or "wait" or "press" or "frames"))
            item = string.Join(' ', f.Skip(1).TakeWhile(x => !x.Contains('=')));
    }
    return (frame, item);
}

static int WriteCrashes(string outDir)
{
    var groups = new SortedDictionary<string, List<(string seed, int frame, string item)>>(StringComparer.Ordinal);
    int runs = 0;
    foreach (var d in Directory.GetDirectories(outDir))
    {
        string complete = Path.Combine(d, "complete");
        if (!File.Exists(complete)) continue;
        string seed = Path.GetFileName(d);
        runs++;
        string? key = GetCrashKey(d, int.Parse(File.ReadAllText(complete).Trim()));
        if (key == null) continue;
        var (frame, item) = GetLastFrame(d);
        if (!groups.TryGetValue(key, out var list)) groups[key] = list = [];
        list.Add((seed, frame, item));
    }
    var rows = new List<string> { "count\tcause\tseeds\tframe\tlast item" };
    foreach (var (key, list) in groups.OrderByDescending(g => g.Value.Count))
    {
        list.Sort((a, b) => a.frame.CompareTo(b.frame));
        rows.Add($"{list.Count}\t{key}\t{string.Join(',', list.Select(x => x.seed).Take(12))}\t{list[0].frame}\t{list[0].item}");
    }
    File.WriteAllLines(Path.Combine(outDir, "crashes.tsv"), rows);
    Console.WriteLine($"{runs} runs, {groups.Values.Sum(l => l.Count)} failed, {groups.Count} causes");
    foreach (var row in rows.Skip(1)) Console.WriteLine(row);
    return 0;
}

static ProcessStartInfo MakeStart(string exe, IEnumerable<string> argv, string? cwd)
{
    var psi = new ProcessStartInfo(exe) { UseShellExecute = false, RedirectStandardOutput = true, RedirectStandardError = true };
    foreach (var a in argv) psi.ArgumentList.Add(a);
    if (cwd != null) psi.WorkingDirectory = cwd;
    return psi;
}

// Runs exe with stdout and stderr appended to logPath; a positive timeoutSeconds kills the process tree when it passes.
static int Exec(string exe, IEnumerable<string> argv, string cwd, string logPath, int timeoutSeconds, Dictionary<string, string> env)
{
    using var log = new StreamWriter(logPath, false, new UTF8Encoding(false));
    var psi = MakeStart(exe, argv, cwd);
    foreach (var (k, v) in env) psi.Environment[k] = v;
    using var p = Process.Start(psi) ?? throw new InvalidOperationException($"{nameof(Exec)}: cannot start {exe}");
    void Write(object _, DataReceivedEventArgs e) { if (e.Data != null) lock (log) log.WriteLine(e.Data); }
    p.OutputDataReceived += Write;
    p.ErrorDataReceived += Write;
    p.BeginOutputReadLine();
    p.BeginErrorReadLine();
    if (timeoutSeconds > 0 && !p.WaitForExit(timeoutSeconds * 1000))
    {
        p.Kill(true);
        p.WaitForExit();
        return 137;
    }
    p.WaitForExit();
    return p.ExitCode;
}

static (int Status, string Output) Run(string exe, IEnumerable<string> argv)
{
    using var p = Process.Start(MakeStart(exe, argv, null)) ?? throw new InvalidOperationException($"{nameof(Run)}: cannot start {exe}");
    var err = p.StandardError.ReadToEndAsync();
    string output = p.StandardOutput.ReadToEnd();
    p.WaitForExit();
    return (p.ExitCode, output);
}

static string Capture(string exe, IEnumerable<string> argv)
{
    var (status, output) = Run(exe, argv);
    if (status != 0) throw new InvalidOperationException($"{Path.GetFileName(exe)} failed with exit {status}");
    return output;
}

record Config(string Work, string Runtime, string Catalog, string Assets, string IdaInput, string? Iso, string Redux,
    string? Driver, string PortExe, string? LanesLock, int? TimeoutWall, int? MaxFrames, int? Lanes, string SweepStore, string? RunArgs,
    string? PortArgs, string Root)
{
    public string DriverDir => Path.Combine(Root, "driver");
    public string ReduxDir => Path.Combine(DriverDir, "redux");
    public string SweepTool => Path.Combine(Root, "tools", "bin", "sweep" + Exe);
    public string Ps1Trace => Path.Combine(Path.GetDirectoryName(Root)!, "tools", "bin", "ps1trace" + Exe);
    static string Exe => OperatingSystem.IsWindows() ? ".exe" : "";

    public static Config Read(Dictionary<string, string> options)
    {
        string tools = AppContext.GetData("EntryPointFilePath") is string entry ? Path.GetDirectoryName(entry)! : Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, ".."));
        string root = Path.GetDirectoryName(tools)!;
        string? Get(string name) => options.GetValueOrDefault(name);
        int? GetInt(string name) => Get(name) is { } v ? int.Parse(v) : null;
        string home = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
        string work = Get("work") ?? Path.Combine(home, ".local", "state", "smt-decomp-work");
        string assets = Get("assets") ?? (OperatingSystem.IsWindows() ? @"D:\Projects\smt-decomp" : "/mnt/d/Projects/smt-decomp");
        string port = Get("port") ?? (OperatingSystem.IsWindows()
            ? Path.Combine(root, "build", "win64-release", "package", "kichijoji.exe")
            : Path.Combine(root, "build", "linux64-release", "kichijoji"));
        return new Config(work, Path.Combine(work, "data", "runtime"), Path.Combine(work, "data", "catalog"),
            assets, Path.Combine(assets, "ida", "ps1", "smt1", "input"), Get("iso"),
            Get("redux") ?? Path.Combine(home, "src", "pcsx-redux", "pcsx-redux" + Exe), Get("driver"), port, Get("lanes-lock"),
            GetInt("timeout-wall"), GetInt("max-frames"), GetInt("lanes"), Get("sweep-store") ?? Path.Combine(work, "sweep-store"),
            Get("run-args"), Get("port-args"), root);
    }
}
