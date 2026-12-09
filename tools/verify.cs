// Builds and tests the port presets, runs the Windows tests and checks the package. Runs on Linux and on Windows.
//
//     verify [--release] [--debug] [--tsan] [--replay] [--win] [--package] [--force-replay] [--force] [--jobs=N]
//            [--tsan=all] [--full] [--build-dir=DIR]
//         Builds and tests each step and prints one summary line per step as it ends; logs are build/verify-STEP.log.
//         With no step flags all run (on Windows: win and package). Builds run one at a time at -j 4; the tests of all
//         steps share N slots (default 4), longest first by the last run's times. A test step is skipped when its tests
//         and every file they name are unchanged since its last pass (build/verify-STEP.pass), the replay when nothing
//         it covers changed since the commit in build/replay-green; --force runs them all. The tsan step is
//         opt-in (use it for changes to threads): --tsan runs the threads subset (not the value sweep tests, GetValueSweepTests),
//         --tsan=all every test. --full is the release check: every step, tsan=all, --force. --build-dir puts the preset folders, logs and
//         records in DIR. The package goes to --package-dir (default smt1-port in the Windows profile); saves, logs
//         and settings there are kept.
//     verify windows-tests [DIR]      the win64-release tests, boot, crash, phase and window runs in DIR (a folder on the
//                                     Windows side, default --test-dir or smt1-port-test in the Windows profile)
//     verify profile                  the Windows profile folder and the package folder
//     verify package-check            the built package, the folder it is copied to and the files missing from it
//
// Options, anywhere in the arguments: --cmd=EXE (cmd.exe used to find the Windows profile on Linux), --package-dir=DIR,
// --test-dir=DIR, --phases=DIR, --gpu-dumps=DIR.
using System.ComponentModel;
using System.Diagnostics;
using System.Text;
using System.Text.RegularExpressions;

string tools = AppContext.GetData("EntryPointFilePath") is string entry ? Path.GetDirectoryName(entry)! : Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, ".."));
var (options, others) = SplitOptions(args, "cmd", "package-dir", "test-dir", "phases", "gpu-dumps");
var cfg = Config.Read(Path.GetDirectoryName(tools)!, options);
try
{
    return others switch
    {
        ["windows-tests"] => RunWindowsTests(cfg, Path.Combine(cfg.Root, "build", "win64-release"), null, Console.Out),
        ["windows-tests", var dir] => RunWindowsTests(cfg, Path.Combine(cfg.Root, "build", "win64-release"), dir, Console.Out),
        ["profile"] => PrintProfile(cfg),
        ["package-check"] => CheckPackage(cfg),
        ["-h" or "--help" or "help"] => PrintHelp(),
        _ => RunVerify(cfg, others),
    };
}
catch (Exception e) when (e is InvalidOperationException or IOException or FormatException or ArgumentException or Win32Exception or UnauthorizedAccessException)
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

static int PrintHelp()
{
    Console.WriteLine("""
        usage: verify [--release] [--debug] [--tsan] [--replay] [--win] [--package] [--force-replay] [--force] [--jobs=N]
                      [--tsan=all] [--full] [--build-dir=DIR]
               verify windows-tests [DIR]
               verify profile
               verify package-check
        (see tools/verify.cs)
        """);
    return 0;
}

static int PrintUsage()
{
    Console.Error.WriteLine("usage: verify [--release] [--debug] [--tsan] [--replay] [--win] [--package] [--force-replay] [--force] [--jobs=N] [--tsan=all] [--full] [--build-dir=DIR] | windows-tests [DIR] | profile | package-check");
    return 2;
}

// Paths whose change can alter a replay result.
const string ReplayPaths = @"^(tools/(asm2c|ptr32)|src/(replace\.tsv|redirect\.tsv|patch\.c|replay\.cpp|gte\.cpp|libc\.c|memory\.cpp|runtime\.cpp|functions\.cpp)|include/|cmake/|CMakeLists\.txt|tests/replay)|native|asm2c";

static string[] GetUnitTests() => ["config", "memory", "ptr32", "card", "cd", "pad", "vblank", "gte", "spu", "functions", "movie", "audio", "redraw", "renderer", "shaders", "setup"];
static string[] GetCrashKinds() => ["segv", "abort", "fpe", "trap", "terminate", "badread", "badwrite", "overrun", "reportfault", "nullread"];

static string GetExeName(string name) => OperatingSystem.IsWindows() ? name + ".exe" : name;

static string ToWindowsPath(string path)
{
    if (OperatingSystem.IsWindows()) return path;
    var r = RunProcess("wslpath", ["-w", path], null, null);
    if (r.Status != 0 || r.Output.Trim().Length == 0) throw new InvalidOperationException($"{nameof(ToWindowsPath)}: wslpath -w {path} failed");
    return r.Output.Trim();
}

static string ToHostPath(string path)
{
    if (OperatingSystem.IsWindows()) return path;
    var r = RunProcess("wslpath", [path], null, null);
    if (r.Status != 0 || r.Output.Trim().Length == 0) throw new InvalidOperationException($"{nameof(ToHostPath)}: wslpath {path} failed");
    return r.Output.Trim();
}

// The Windows user profile folder as a path of this system, or null when it cannot be found.
static string? GetWindowsProfile(Config cfg)
{
    if (OperatingSystem.IsWindows() && cfg.Cmd == null)
        return Environment.GetFolderPath(Environment.SpecialFolder.UserProfile) is { Length: > 0 } p ? p : null;
    try
    {
        var r = RunProcess(cfg.Cmd ?? "/mnt/c/Windows/System32/cmd.exe", ["/c", "echo %USERPROFILE%"], null, null);
        string? line = r.Output.Split('\n').Select(l => l.Trim('\r', ' ')).LastOrDefault(l => l.Length > 0);
        return r.Status == 0 && line != null ? ToHostPath(line) : null;
    }
    catch (Exception e) when (e is Win32Exception or InvalidOperationException)
    {
        return null;
    }
}

static string? GetPackageDir(Config cfg)
{
    if (cfg.PackageDir != null) return cfg.PackageDir;
    return GetWindowsProfile(cfg) is { } home ? Path.Combine(home, "smt1-port") : null;
}

static int PrintProfile(Config cfg)
{
    string? home = GetWindowsProfile(cfg);
    Console.WriteLine($"profile: {home ?? "not found"}");
    Console.WriteLine($"package: {GetPackageDir(cfg) ?? "not found (set SMT_PACKAGE_DIR)"}");
    return home == null && cfg.PackageDir == null ? 1 : 0;
}

static string GetBuiltPackage(string buildDir)
{
    string cache = Path.Combine(buildDir, "win64-release", "CMakeCache.txt");
    foreach (string line in File.ReadLines(cache))
        if (line.StartsWith("SMT_PACKAGE:PATH=", StringComparison.Ordinal)) return line["SMT_PACKAGE:PATH=".Length..];
    throw new InvalidOperationException($"{nameof(GetBuiltPackage)}: no SMT_PACKAGE in {cache}");
}

static string ResolveLinks(string path)
{
    string full = Path.GetFullPath(path);
    return new DirectoryInfo(full).ResolveLinkTarget(true)?.FullName ?? full;
}

static int CheckPackage(Config cfg)
{
    string built = GetBuiltPackage(Path.Combine(cfg.Root, "build"));
    string? target = GetPackageDir(cfg);
    Console.WriteLine($"built:  {built}");
    Console.WriteLine($"target: {target ?? "not found (set SMT_PACKAGE_DIR)"}");
    if (!Directory.Exists(built)) { Console.WriteLine("built package folder is missing"); return 1; }
    if (target == null) return 1;
    if (ResolveLinks(built) == ResolveLinks(target)) Console.WriteLine("same folder, nothing is copied");
    string[] missing = Directory.EnumerateFileSystemEntries(built, "*", SearchOption.AllDirectories)
        .Select(p => Path.GetRelativePath(built, p))
        .Where(r => !File.Exists(Path.Combine(target, r)) && !Directory.Exists(Path.Combine(target, r))).ToArray();
    Console.WriteLine($"missing from target: {missing.Length}");
    foreach (string m in missing.Take(10)) Console.WriteLine($"  {m}");
    return missing.Length == 0 ? 0 : 1;
}

// A run that passes its timeout ends with this status.
const int timedOutStatus = -1;

// Runs exe with stdout and stderr combined; a timeout ends the process by its PID and returns timedOutStatus.
static (int Status, string Output) RunProcess(string exe, IEnumerable<string> argv, string? cwd, TextWriter? log, TimeSpan? timeout = null)
{
    var psi = new ProcessStartInfo(exe) { RedirectStandardOutput = true, RedirectStandardError = true, RedirectStandardInput = true, UseShellExecute = false };
    foreach (string a in argv) psi.ArgumentList.Add(a);
    if (cwd != null) psi.WorkingDirectory = cwd;
    var output = new StringBuilder();
    var gate = new object();
    void AddLine(string? line)
    {
        if (line == null) return;
        lock (gate)
        {
            output.Append(line).Append('\n');
            log?.WriteLine(line);
        }
    }
    using var p = Process.Start(psi) ?? throw new InvalidOperationException($"{nameof(Process.Start)}: {exe} did not start");
    p.OutputDataReceived += (_, e) => AddLine(e.Data);
    p.ErrorDataReceived += (_, e) => AddLine(e.Data);
    p.StandardInput.Close();
    p.BeginOutputReadLine();
    p.BeginErrorReadLine();
    if (timeout is TimeSpan limit && !p.WaitForExit(limit))
    {
        KillProcess(p, exe);
        p.WaitForExit();
        AddLine($"{nameof(RunProcess)}: {Path.GetFileName(exe)} still ran after {limit.TotalSeconds} s, ended");
        return (timedOutStatus, output.ToString());
    }
    p.WaitForExit();
    return (p.ExitCode, output.ToString());
}

static string GetPowershellPath() =>
    OperatingSystem.IsWindows() ? "powershell.exe" : "/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe";

// Ends p by PID. Through WSL interop p is the Linux side, whose end leaves the Windows process running: that one is
// found by its exe path and ended with taskkill. A system exe (powershell) is shared with other processes: its PIDs are
// not looked up by path.
static void KillProcess(Process p, string exe)
{
    if (OperatingSystem.IsWindows() || !exe.EndsWith(".exe", StringComparison.OrdinalIgnoreCase) || exe.StartsWith("/mnt/c/Windows/"))
    {
        p.Kill(true);
        return;
    }
    string path = ToWindowsPath(exe).Replace("'", "''");
    var ids = RunProcess(GetPowershellPath(), ["-NoProfile", "-Command", $"(Get-Process | Where-Object Path -eq '{path}').Id"], null, null);
    foreach (string id in ids.Output.Split('\n', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries))
        RunProcess(OperatingSystem.IsWindows() ? "taskkill.exe" : "/mnt/c/Windows/System32/taskkill.exe", ["/PID", id, "/T", "/F"], null, null);
    p.Kill(true);
}

static string GetCmakePath(Config cfg) => Path.Combine(cfg.Root, "tools", "cmake", "bin", GetExeName("cmake"));
static string GetCtestPath(Config cfg) => Path.Combine(cfg.Root, "tools", "cmake", "bin", GetExeName("ctest"));

static int RunVerify(Config cfg, string[] argv)
{
    var opt = VerifyOptions.Parse(argv, cfg.Root);
    if (opt == null) return PrintUsage();
    var steps = opt.Steps.Count > 0 ? opt.Steps : OperatingSystem.IsWindows() ? ["win", "package"] : ["release", "debug", "replay", "win", "package"];
    Directory.CreateDirectory(opt.BuildDir);
    var times = TestTimes.Load(opt.BuildDir);
    var run = new Scheduler(opt.Jobs);
    var total = Stopwatch.StartNew();

    var states = new Dictionary<string, StepState>();
    foreach (string s in steps.Distinct())
    {
        string logRel = Path.GetRelativePath(cfg.Root, Path.Combine(opt.BuildDir, $"verify-{s}.log")).Replace('\\', '/');
        states[s] = new StepState(s, logRel, Path.Combine(cfg.Root, logRel));
    }
    // Builds run one at a time (each -j 4) on this thread; the tests of a built step run in the shared slots meanwhile.
    // The test steps build in order of their test time, so the longest tests start first.
    var builder = new Thread(() =>
    {
        foreach (string s in new[] { "tsan", "debug", "release", "replay", "win", "package" }.Where(states.ContainsKey))
        {
            var st = states[s];
            try { StartStep(cfg, opt, run, times, st); }
            // Any failure ends the step, not the run.
            catch (Exception e)
            {
                st.Log.WriteLine(e.Message);
                run.FinishStep(st, false, e.Message);
            }
        }
    });
    run.AddSteps(states.Count);
    builder.Start();
    run.Run(times);
    builder.Join();
    times.Save();
    Console.WriteLine($"{"total",-8}         {(int)total.Elapsed.TotalSeconds,4}s");
    return states.Values.Any(s => !s.Ok) ? 1 : 0;
}

static string GetPresetDir(VerifyOptions opt, string preset) => Path.Combine(opt.BuildDir, preset);

// Configures the preset's folder when it has no cache yet, then builds TARGET (default all) at -j 4.
static bool BuildPreset(Config cfg, VerifyOptions opt, string preset, string? target, TextWriter log)
{
    string dir = GetPresetDir(opt, preset);
    if (!File.Exists(Path.Combine(dir, "CMakeCache.txt")) &&
        RunProcess(GetCmakePath(cfg), ["--preset", preset, "-B", dir], cfg.Root, log).Status != 0) return false;
    string[] a = target == null ? ["--build", dir, "-j", "4"] : ["--build", dir, "-j", "4", "--target", target];
    return RunProcess(GetCmakePath(cfg), a, cfg.Root, log).Status == 0;
}

static void StartStep(Config cfg, VerifyOptions opt, Scheduler run, TestTimes times, StepState st)
{
    switch (st.Name)
    {
        case "release" or "debug" or "tsan":
        {
            string preset = "linux64-" + st.Name;
            if (!BuildPreset(cfg, opt, preset, null, st.Log)) { run.FinishStep(st, false, "build failed"); return; }
            var tests = ListTests(cfg, GetPresetDir(opt, preset)).Where(t => t.Name != "replay").ToList();
            if (st.Name == "tsan" && opt.TsanTests != TsanTests.All) tests.RemoveAll(t => GetValueSweepTests().Contains(t.Name));
            string print = GetTestsFingerprint(tests, GetPresetDir(opt, preset));
            string pass = Path.Combine(opt.BuildDir, $"verify-{st.Name}.pass");
            if (!opt.Force && File.Exists(pass) && File.ReadAllText(pass) == print)
            {
                run.SkipStep(st, $"{tests.Count} tests, nothing they run changed since the last pass");
                return;
            }
            st.PassFile = pass;
            st.Fingerprint = print;
            run.AddJobs(st, tests.Select(t => new Job(st, preset, t.Name, times.Get(preset, t.Name), 1, t.Locks.Select(l => preset + "/" + l).ToArray(),
                log => RunTest(cfg, GetPresetDir(opt, preset), t.Name, log))).ToList());
            break;
        }
        case "replay":
        {
            string green = Path.Combine(opt.BuildDir, "replay-green");
            string changed = GetReplayChanges(cfg, green);
            if (!opt.Force && !opt.ForceReplay && changed.Length == 0)
            {
                run.SkipStep(st, $"nothing it covers changed since {(File.ReadAllText(green).Trim() is { Length: > 7 } g ? g[..7] : "")}");
                return;
            }
            if (!BuildPreset(cfg, opt, "linux64-release", "replay", st.Log)) { run.FinishStep(st, false, "build failed"); return; }
            // The replay runs 8 processes, so it takes up to 8 slots.
            run.AddJobs(st, [new Job(st, "linux64-release", "replay", times.Get("linux64-release", "replay"), Math.Min(8, opt.Jobs), [],
                log => RunReplay(cfg, GetPresetDir(opt, "linux64-release"), green, log))]);
            break;
        }
        case "win":
            if (!BuildPreset(cfg, opt, "win64-release", null, st.Log)) { run.FinishStep(st, false, "build failed"); return; }
            run.AddJobs(st, [new Job(st, "win64-release", "windows-tests", times.Get("win64-release", "windows-tests"), 1, [],
                log => RunWindowsTests(cfg, GetPresetDir(opt, "win64-release"), null, log))]);
            break;
        case "package":
        {
            int status = RunPackage(cfg, opt, st.Log);
            run.FinishStep(st, status == 0, null);
            break;
        }
    }
}

// Tests that repeat one game run at each value of a setting. They run the same threads as the other game tests, so the
// tsan threads subset leaves them out.
static string[] GetValueSweepTests() => ["battle-speed", "difficulty", "text-speed", "retry-battle", "movement-speed", "rumble-boss",
    "rumble-critical", "rumble-demon-death"];

static List<TestInfo> ListTests(Config cfg, string dir)
{
    var r = RunProcess(GetCtestPath(cfg), ["--test-dir", dir, "--show-only=json-v1"], cfg.Root, null);
    if (r.Status != 0) throw new InvalidOperationException($"{nameof(ListTests)}: ctest --show-only failed in {dir}");
    using var doc = System.Text.Json.JsonDocument.Parse(r.Output[r.Output.IndexOf('{')..]);
    var list = new List<TestInfo>();
    foreach (var t in doc.RootElement.GetProperty("tests").EnumerateArray())
    {
        string[] command = t.TryGetProperty("command", out var c) ? c.EnumerateArray().Select(e => e.GetString() ?? "").ToArray() : [];
        var locks = new List<string>();
        if (t.TryGetProperty("properties", out var props))
            foreach (var p in props.EnumerateArray())
                if (p.GetProperty("name").GetString() == "RESOURCE_LOCK")
                    locks.AddRange(p.GetProperty("value").EnumerateArray().Select(e => e.GetString() ?? ""));
        list.Add(new TestInfo(t.GetProperty("name").GetString() ?? "", command, locks.ToArray(), t.GetRawText()));
    }
    return list;
}

// A hash of the test definitions and of every file a test command names (size and time): equal hashes mean the tests
// would run the same binaries, scripts and references again. In the build folder only executables count; the other
// files there are test output.
static string GetTestsFingerprint(List<TestInfo> tests, string dir)
{
    string prefix = Path.GetFullPath(dir) + Path.DirectorySeparatorChar;
    var sb = new StringBuilder();
    foreach (var t in tests)
    {
        sb.Append(t.Json).Append('\n');
        foreach (string arg in t.Command)
        {
            string value = arg.StartsWith('-') && arg.IndexOf('=') is var eq and > 0 ? arg[(eq + 1)..] : arg;
            foreach (string path in value.Split([',', ';']))
            {
                if (path.Length == 0 || !Path.IsPathRooted(path) || !File.Exists(path)) continue;
                var fi = new FileInfo(path);
                if (path.StartsWith(prefix, StringComparison.Ordinal) && !OperatingSystem.IsWindows() &&
                    (fi.UnixFileMode & UnixFileMode.UserExecute) == 0) continue;
                sb.Append(path).Append(' ').Append(fi.Length).Append(' ').Append(fi.LastWriteTimeUtc.Ticks).Append('\n');
            }
        }
    }
    return Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(Encoding.UTF8.GetBytes(sb.ToString())));
}

static int RunTest(Config cfg, string dir, string name, TextWriter log)
{
    var r = RunProcess(GetCtestPath(cfg), ["--test-dir", dir, "-R", $"^{Regex.Escape(name)}$", "--output-on-failure", "--no-tests=error"], cfg.Root, null);
    lock (log) log.Write(r.Output);
    return r.Status;
}

// Changed paths the replay covers since the green commit, or a note when none is recorded.
static string GetReplayChanges(Config cfg, string green)
{
    string last = File.Exists(green) ? File.ReadAllText(green).Trim() : "";
    if (last.Length == 0 || RunProcess("git", ["cat-file", "-e", last + "^{commit}"], cfg.Root, null).Status != 0)
        return "no green replay recorded";
    var diff = RunProcess("git", ["diff", "--name-only", last], cfg.Root, null);
    return string.Concat(diff.Output.Split('\n').Where(l => Regex.IsMatch(l, ReplayPaths)).Take(3).Select(l => l + " "));
}

static int RunReplay(Config cfg, string dir, string green, TextWriter log)
{
    if (RunTest(cfg, dir, "replay", log) != 0) return 1;
    // Record the commit only when the tree matches it in the covered paths.
    var st = RunProcess("git", ["status", "--porcelain"], cfg.Root, null);
    bool dirty = st.Output.Split('\n').Any(l => l.Length > 3 && Regex.IsMatch(l[3..], ReplayPaths));
    if (!dirty) File.WriteAllText(green, RunProcess("git", ["rev-parse", "HEAD"], cfg.Root, null).Output);
    return 0;
}

static int RunPackage(Config cfg, VerifyOptions opt, TextWriter log)
{
    if (!BuildPreset(cfg, opt, "win64-release", "package", log)) return 1;
    // The target writes to the cache's SMT_PACKAGE; copy only when that is another folder (a stale copy overwrites).
    string built = GetBuiltPackage(opt.BuildDir);
    string target = GetPackageDir(cfg) ?? throw new InvalidOperationException($"{nameof(GetPackageDir)}: set SMT_PACKAGE_DIR (Windows profile not found)");
    Directory.CreateDirectory(target);
    if (ResolveLinks(built) != ResolveLinks(target)) CopyTree(built, target);
    // Every setting with its default; the settings file has no platform differences, so the Linux build writes it.
    string exe = OperatingSystem.IsWindows() ? Path.Combine(GetPresetDir(opt, "win64-release"), "kichijoji.exe") : Path.Combine(GetPresetDir(opt, "linux64-release"), "kichijoji");
    if (RunProcess(exe, [$"--write-settings={Path.Combine(target, "settings.example.toml")}"], cfg.Root, log).Status != 0) return 1;
    log.WriteLine($"package copied to {target}");
    return 0;
}

static void CopyTree(string from, string to)
{
    Directory.CreateDirectory(to);
    foreach (string d in Directory.EnumerateDirectories(from, "*", SearchOption.AllDirectories))
        Directory.CreateDirectory(Path.Combine(to, Path.GetRelativePath(from, d)));
    foreach (string f in Directory.EnumerateFiles(from, "*", SearchOption.AllDirectories))
        File.Copy(f, Path.Combine(to, Path.GetRelativePath(from, f)), true);
}

static void DeleteTree(string path)
{
    if (Directory.Exists(path)) Directory.Delete(path, true);
}

static bool AnyFileMatches(string dir, string pattern, string regex)
{
    if (!Directory.Exists(dir)) return false;
    return Directory.GetFiles(dir, pattern).Any(f => Regex.IsMatch(File.ReadAllText(f), regex, RegexOptions.Multiline));
}

static int RunWindowsTests(Config cfg, string build, string? dirArg, TextWriter o)
{
    string dir = dirArg ?? cfg.TestDir ?? "";
    if (dirArg == null && cfg.TestDir == null)
    {
        string home = GetWindowsProfile(cfg) ?? throw new InvalidOperationException($"{nameof(GetWindowsProfile)}: Windows profile not found, give DIR");
        dir = Path.Combine(home, "smt1-port-test");
    }
    dir = Path.GetFullPath(dir);
    string root = cfg.Root;
    Directory.CreateDirectory(dir);
    foreach (string exe in Directory.GetFiles(build, "*.exe")) File.Copy(exe, Path.Combine(dir, Path.GetFileName(exe)), true);
    File.Copy(Path.Combine(build, "kichijoji.pdb"), Path.Combine(dir, "kichijoji.pdb"), true);
    DeleteTree(Path.Combine(dir, "data"));
    CopyTree(Path.Combine(root, "build", "disc"), Path.Combine(dir, "data"));

    string smt1 = Path.Combine(dir, "kichijoji.exe");
    string data = Path.Combine(dir, "data");
    int status = 0;
    string GetPath(string name) => Path.Combine(dir, name);
    void RecordResult(string name, bool ok)
    {
        o.WriteLine($"{name}: {(ok ? "ok" : "FAILED")}");
        if (!ok) status = 1;
    }
    // Runs smt1 in DIR with output to LOG (relative to DIR); returns the exit code and the output.
    (int Status, string Output) Smt1(string log, params string[] a) => Smt1For(null, log, a);
    (int Status, string Output) Smt1For(TimeSpan? timeout, string log, params string[] a)
    {
        var r = RunProcess(smt1, a, dir, null, timeout);
        File.WriteAllText(GetPath(log), r.Output);
        return r;
    }
    // A crash run must exit by itself after its report: nothing may keep the process alive.
    TimeSpan crashExitTime = TimeSpan.FromSeconds(30);

    foreach (string t in GetUnitTests())
    {
        var r = RunProcess(Path.Combine(dir, t + "-test.exe"), [], dir, null);
        File.WriteAllText(GetPath(t + ".log"), r.Output);
        RecordResult(t, r.Status == 0);
    }
    RecordResult("boot", Regex.IsMatch(Smt1("boot.log", "--headless", "--frames=600").Output, "frames 600"));
    foreach (string kind in GetCrashKinds())
    {
        DeleteTree(GetPath("crash-" + kind));
        var r = Smt1For(crashExitTime, $"crash-{kind}.log", "--headless", "--frames=20", $"--crash={kind}", $"--log-dir=crash-{kind}");
        // A fault inside the handler leaves a short report with the first fault's cause and a note.
        string report = kind == "reportfault" ? "A second fault stopped the crash handler" : @"GameLoop at .*patch\.c:[0-9]* \[game";
        RecordResult($"crash-{kind}", r.Status == 3 && AnyFileMatches(GetPath("crash-" + kind), "crash-*.txt", report));
    }

    // The phase tests of CMakeLists.txt on the Windows exe: script, result, port frames, Redux frames, skip rectangles.
    string phases = cfg.Phases ?? Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), ".local", "state", "smt-decomp-work", "data", "port", "phases", "redux");
    string framediff = Path.Combine(root, "tools", "bin", GetExeName("framediff"));
    // As CMakeLists.txt: the title menu's added letters are skipped in every phase.
    const string titleLetters = "576,30,15,10";
    const string titleVersionRows = "0,226,320,14/0,466,320,14";
    void RunPhase(string name, string script, string result, string port, string redux, string skip)
    {
        skip = skip.Length == 0 ? titleLetters : $"{titleLetters}/{skip}";
        string refs = string.Join(",", redux.Split(';').Select(r => Path.Combine(phases, script, $"vram-site-{r}.bin")));
        var r = RunProcess(GetCmakePath(cfg), [$"-DSMT1={smt1}", $"-DFRAMEDIFF={framediff}", $"-DSCRIPT={ToWindowsPath(Path.Combine(phases, script, "script.txt"))}",
            $"-DRESULT={result}", $"-DFRAMES={port.Replace(';', ',')}", $"-DREFERENCES={refs}", "-DRECT=0,0,320,240", "-DMAX=0", $"-DSKIP={skip}",
            $"-DDISC={ToWindowsPath(data)}", $"-DOUT={GetPath("phase-" + name)}", "-P", Path.Combine(root, "tests", "phase.cmake")], dir, null);
        File.WriteAllText(GetPath($"phase-{name}.log"), r.Output);
        RecordResult($"phase-{name}", r.Status == 0);
    }
    RunPhase("title", "title", "title ok frames=335 entered=35 ", "122;230;312", "220;320;410", titleVersionRows);
    RunPhase("dungeon", "field_dungeon", "field 1 8 61 5 0 ok frames=957 entered=57 ", "68;368;868", "210;510;1010", "");
    RunPhase("event", "event", "event 0 0 ok frames=962 entered=61 ", "249;469;869", "400;620;1020", "");
    RunPhase("battle", "battle", "battle 0 1 2 ok frames=743 entered=145 .*bstate=16 bresult=1 ", "153;433", "320;600", "136,16,48,112/136,256,48,112/24,136,184,16/24,376,184,16/896,16,48,80/0,482,16,1");
    RunPhase("fieldmap", "field_map", "field 0 0 22 83 0 ok frames=956 entered=56 ", "235;375;775;935", "370;510;910;1070", "177,199,123,2/177,439,123,2");
    RunPhase("newgame", "newgame", "newgame 2 ok frames=1270 entered=53 ", "54;114;264;864", "170;230;380;980", "128,32,64,80/128,272,64,80");

    // The battle GPU dump read back from 4x equals Redux's VRAM, as ctest gpudump-battle-4x.
    string dumps = cfg.GpuDumps ?? Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), ".local", "state", "smt-decomp-work", "data", "port", "gpudump");
    var gd = RunProcess(GetCmakePath(cfg), [$"-DSMT1={smt1}", $"-DFRAMEDIFF={framediff}", $"-DDUMP={ToWindowsPath(Path.Combine(dumps, "battle.gpd"))}", "-DFRAMES=200,400,600",
        $"-DREFERENCES={Path.Combine(dumps, "vram-200.bin")},{Path.Combine(dumps, "vram-400.bin")},{Path.Combine(dumps, "vram-600.bin")}", "-DMAX=0",
        "-DARGS=--render.internal_scale=4", $"-DOUT={GetPath("gpudump-battle-4x")}", "-P", Path.Combine(root, "tests", "gpudump.cmake")], dir, null);
    File.WriteAllText(GetPath("gpudump-battle-4x.log"), gd.Output);
    RecordResult("gpudump-battle-4x", gd.Status == 0);

    string dungeonScript = ToWindowsPath(Path.Combine(phases, "field_dungeon", "script.txt"));
    RecordResult("subpixel-dungeon", Regex.IsMatch(Smt1("subpixel-dungeon.log", "--headless", $"--script={dungeonScript}", "--frames=120", "--render.internal_scale=4",
        "--render.geometry_precision=subpixel").Output, "polygon vertices, [1-9][0-9]* from the GTE"));
    RecordResult("filter-dungeon", Regex.IsMatch(Smt1("filter-dungeon.log", "--headless", $"--script={dungeonScript}", "--frames=120", "--render.internal_scale=4",
        "--render.texture_filtering=bilinear").Output, "[1-9][0-9]* polygons filtered"));

    DeleteTree(GetPath("save-load"));
    var sl = RunProcess(GetCmakePath(cfg), [$"-DSMT1={smt1}", $"-DDISC={ToWindowsPath(data)}", $"-DOUT={GetPath("save-load")}", $"-DEXE_OUT={ToWindowsPath(GetPath("save-load"))}",
        "-P", Path.Combine(root, "tests", "save_load.cmake")], dir, null);
    File.WriteAllText(GetPath("save-load.log"), sl.Output);
    RecordResult("save-load", sl.Status == 0);

    DeleteTree(GetPath("crash-hang"));
    var hang = Smt1For(crashExitTime, "crash-hang.log", "--headless", "--frames=20", "--crash=hang", "--hang-seconds=3", "--log-dir=crash-hang");
    RecordResult("crash-hang", hang.Status == 3 && AnyFileMatches(GetPath("crash-hang"), "crash-*.txt", "hang: no vblank for 3 s") && AnyFileMatches(GetPath("crash-hang"), "crash-*.txt", "Other threads"));

    // A crash in a window shows its message box above all windows and exits once the box closes.
    DeleteTree(GetPath("crash-box"));
    var box = RunProcess(GetPowershellPath(), ["-NoProfile", "-ExecutionPolicy", "Bypass", "-File", ToWindowsPath(Path.Combine(root, "tests", "crash_box.ps1")),
        "-Exe", ToWindowsPath(smt1), "-LogDir", "crash-box"], dir, null, TimeSpan.FromSeconds(120));
    File.WriteAllText(GetPath("crash-box.log"), box.Output);
    RecordResult("crash-box", box.Status == 0);

    // A crash in a window under the driver shows no message box and exits after the report.
    DeleteTree(GetPath("crash-driver"));
    Directory.CreateDirectory(GetPath("crash-driver"));
    File.WriteAllText(GetPath(Path.Combine("crash-driver", "script.txt")), "pace on\nmovie skip\nwait 600\nexit\n");
    var started = DateTime.Now;
    var driver = Smt1For(crashExitTime, "crash-driver.log", $"--script={Path.Combine("crash-driver", "script.txt")}", "--hidden-windows", "--crash=abort", "--log-dir=crash-driver");
    RecordResult("crash-driver", driver.Status == 3 && DateTime.Now - started < TimeSpan.FromSeconds(10)
        && AnyFileMatches(GetPath("crash-driver"), "crash-*.txt", "making fault abort"));

    // A null page access in a player run reads 0, goes on and is logged once per code site.
    DeleteTree(GetPath("null-access"));
    var nullRun = Smt1For(crashExitTime, "null-access.log", "--hidden-windows", "--frames=30", "--crash=nullread", "--log-dir=null-access");
    RecordResult("null-access", nullRun.Status == 0 && Regex.Matches(nullRun.Output, "null read gave 0").Count == 3
        && Regex.Matches(nullRun.Output, "null pointer (read|write) at 00000010").Count == 2);

    // Window runs write logs/kichijoji.log, which must be non-empty and hold the frame count.
    bool RunWindow(string logName, string gpuText, params string[] a)
    {
        DeleteTree(GetPath("logs"));
        Smt1(logName, a.Prepend("--hidden-windows").ToArray());
        string game = GetPath(Path.Combine("logs", "kichijoji.log"));
        if (!File.Exists(game) || new FileInfo(game).Length == 0) return false;
        string text = File.ReadAllText(game);
        // A pipeline or device error recovered from by making the device again still fails the run.
        return text.Contains("frames 30") && (gpuText.Length == 0 || text.Contains(gpuText)) && !text.Contains("gpu: SDL_")
            && !text.Contains("gpu: device lost");
    }
    RecordResult("window log", RunWindow("window.log", "", "--frames=30"));
    RecordResult("window 4x", RunWindow("window-4x.log", "gpu: direct3d12", "--frames=30", "--render.internal_scale=4"));
    RecordResult("window crt", RunWindow("window-crt.log", "gpu: direct3d12", "--frames=30", "--render.internal_scale=4", "--display.screen_filter=crt", "--display.crt_mask=slot"));
    return status;
}

record Config(string Root, string? Cmd, string? PackageDir, string? TestDir, string? Phases, string? GpuDumps)
{
    public static Config Read(string root, Dictionary<string, string> options)
    {
        string? Get(string name) => options.GetValueOrDefault(name);
        return new Config(root, Get("cmd"), Get("package-dir"), Get("test-dir"), Get("phases"), Get("gpu-dumps"));
    }
}

enum TsanTests { Threads, All }

record VerifyOptions(List<string> Steps, bool ForceReplay, bool Force, int Jobs, TsanTests TsanTests, string BuildDir)
{
    // Null on a bad argument.
    public static VerifyOptions? Parse(string[] argv, string root)
    {
        var o = new VerifyOptions([], false, false, 4, TsanTests.Threads, Path.Combine(root, "build"));
        foreach (string a in argv)
        {
            switch (a)
            {
                case "--tsan": o.Steps.Add("tsan"); break;
                case "--tsan=all": o = o with { TsanTests = TsanTests.All }; o.Steps.Add("tsan"); break;
                case "--full":
                    o = o with { Force = true, TsanTests = TsanTests.All };
                    o.Steps.AddRange(["release", "debug", "tsan", "replay", "win", "package"]);
                    break;
                case "--release" or "--debug" or "--replay" or "--win" or "--package": o.Steps.Add(a[2..]); break;
                case "--force-replay": o = o with { ForceReplay = true }; o.Steps.Add("replay"); break;
                case "--force": o = o with { Force = true }; break;
                case var j when j.StartsWith("--jobs=", StringComparison.Ordinal) && int.TryParse(j["--jobs=".Length..], out int n) && n > 0:
                    o = o with { Jobs = n };
                    break;
                case var d when d.StartsWith("--build-dir=", StringComparison.Ordinal) && d.Length > "--build-dir=".Length:
                    o = o with { BuildDir = Path.GetFullPath(d["--build-dir=".Length..], root) };
                    break;
                default: return null;
            }
        }
        return o;
    }
}

record TestInfo(string Name, string[] Command, string[] Locks, string Json);

record Job(StepState Step, string Preset, string Name, double Seconds, int Weight, string[] Locks, Func<TextWriter, int> Run);

sealed class StepState(string name, string logRel, string logPath)
{
    public string Name { get; } = name;
    public string LogRel { get; } = logRel;
    public string LogPath { get; } = logPath;
    public TextWriter Log { get; } = TextWriter.Synchronized(new StreamWriter(logPath) { AutoFlush = true });
    public Stopwatch Clock { get; } = Stopwatch.StartNew();
    public bool Ok { get; set; } = true;
    public int Remaining { get; set; }
    public int Total { get; set; }
    public List<string> Failed { get; } = [];
    public string? PassFile { get; set; }
    public string? Fingerprint { get; set; }
}

// Runs jobs in a fixed number of slots, longest first; a job holds its weight in slots and its locks while it runs.
sealed class Scheduler(int slotCount)
{
    readonly int slots = slotCount;
    readonly object m = new();
    readonly List<Job> pending = [];
    readonly HashSet<string> held = [];
    int free = slotCount;
    int running;
    int stepsLeft;

    public void AddSteps(int n)
    {
        lock (m) stepsLeft += n;
    }

    public void AddJobs(StepState st, List<Job> jobs)
    {
        lock (m)
        {
            st.Total = st.Remaining = jobs.Count;
            if (jobs.Count == 0) { Finish(st, "no tests"); return; }
            pending.AddRange(jobs);
            pending.Sort((a, b) => b.Seconds.CompareTo(a.Seconds));
            Monitor.PulseAll(m);
        }
    }

    public void SkipStep(StepState st, string detail)
    {
        lock (m)
        {
            Console.WriteLine($"{st.Name,-8} skipped         {detail}");
            st.Log.Dispose();
            stepsLeft--;
            Monitor.PulseAll(m);
        }
    }

    public void FinishStep(StepState st, bool ok, string? detail)
    {
        lock (m)
        {
            st.Ok = ok;
            Finish(st, detail);
        }
    }

    // Prints the summary line; DETAIL null takes the log's last line.
    void Finish(StepState st, string? detail)
    {
        st.Log.Flush();
        st.Log.Dispose();
        if (detail == null)
        {
            detail = File.ReadLines(st.LogPath).LastOrDefault() ?? "";
        }
        if (detail.Length > 100) detail = detail[..100];
        int secs = (int)st.Clock.Elapsed.TotalSeconds;
        if (st.Ok)
        {
            Console.WriteLine($"{st.Name,-8} ok      {secs,4}s  {detail}");
            if (st.PassFile != null && st.Fingerprint != null) File.WriteAllText(st.PassFile, st.Fingerprint);
        }
        else Console.WriteLine($"{st.Name,-8} FAILED  {secs,4}s  {detail} (log {st.LogRel})");
        stepsLeft--;
        Monitor.PulseAll(m);
    }

    // Runs until every step has finished; the jobs run on their own threads.
    public void Run(TestTimes times)
    {
        lock (m)
        {
            while (stepsLeft > 0 || running > 0)
            {
                // A job heavier than every slot runs alone.
                var job = pending.FirstOrDefault(j => Math.Min(j.Weight, slots) <= free && !j.Locks.Any(held.Contains));
                if (job == null) { Monitor.Wait(m); continue; }
                pending.Remove(job);
                int weight = Math.Min(job.Weight, slots);
                free -= weight;
                held.UnionWith(job.Locks);
                running++;
                new Thread(() =>
                {
                    var clock = Stopwatch.StartNew();
                    int status;
                    try { status = job.Run(job.Step.Log); }
                    catch (Exception e)
                    {
                        job.Step.Log.WriteLine(e.Message);
                        status = 1;
                    }
                    lock (m)
                    {
                        times.Set(job.Preset, job.Name, clock.Elapsed.TotalSeconds);
                        free += weight;
                        held.ExceptWith(job.Locks);
                        running--;
                        var st = job.Step;
                        if (status != 0) { st.Ok = false; st.Failed.Add(job.Name); }
                        if (--st.Remaining == 0)
                            Finish(st, st.Total == 1 ? null : st.Ok ? $"{st.Total} tests passed" : $"{st.Failed.Count} of {st.Total} tests failed: {string.Join(' ', st.Failed)}");
                        Monitor.PulseAll(m);
                    }
                }).Start();
            }
        }
    }
}

// Seconds each test took in the last run, by build folder, for the longest first order. Tests without a time take the
// build folder's ctest cost data.
sealed class TestTimes(string file, Dictionary<string, double> times, Func<string, string, double> fallback)
{
    public static TestTimes Load(string buildDir)
    {
        string file = Path.Combine(buildDir, "verify-times.tsv");
        var times = new Dictionary<string, double>();
        if (File.Exists(file))
            foreach (string line in File.ReadLines(file))
                if (line.Split('\t') is [var key, var test, var s] && double.TryParse(s, System.Globalization.CultureInfo.InvariantCulture, out double v))
                    times[key + "\t" + test] = v;
        var cost = new Dictionary<string, Dictionary<string, double>>();
        double Fallback(string preset, string test)
        {
            if (!cost.TryGetValue(preset, out var d))
            {
                d = [];
                string path = Path.Combine(buildDir, preset, "Testing", "Temporary", "CTestCostData.txt");
                if (File.Exists(path))
                    foreach (string line in File.ReadLines(path))
                        if (line.Split(' ') is [var n, _, var c] && double.TryParse(c, System.Globalization.CultureInfo.InvariantCulture, out double v)) d[n] = v;
                cost[preset] = d;
            }
            // Unknown tests go early: a new test may be long.
            return d.TryGetValue(test, out double t) ? t : 60;
        }
        return new TestTimes(file, times, Fallback);
    }

    public double Get(string preset, string test) => times.TryGetValue(preset + "\t" + test, out double v) ? v : fallback(preset, test);

    public void Set(string preset, string test, double seconds) => times[preset + "\t" + test] = seconds;

    public void Save() => File.WriteAllLines(file, times.OrderBy(p => p.Key).Select(p =>
        p.Key + "\t" + p.Value.ToString("F1", System.Globalization.CultureInfo.InvariantCulture)));
}
