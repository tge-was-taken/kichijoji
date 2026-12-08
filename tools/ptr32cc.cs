// Compiler launcher for marked units: preprocess, mark with ptr32_mark, compile with the ptr32-lower pass.
//
//     ptr32cc [--pointer-results LIST]... TOOLS COMPILER ARGS...
//
// The marker refuses an indirect call returning a 32-bit pointer unless its function pointer type is in a
// LIST, and a conversion between pointers differing in a pointer's width below the top. The entries a unit
// used go to <object>.ptr32used.

using System.Diagnostics;
using System.Text.RegularExpressions;

var results = new List<string>();
int at = 0;
while (at + 1 < args.Length && args[at] == "--pointer-results")
{
    results.AddRange(["--results", args[at + 1]]);
    at += 2;
}
if (args.Length - at < 2)
{
    Console.Error.WriteLine("usage: ptr32cc [--pointer-results LIST]... TOOLS COMPILER ARGS...");
    return 2;
}
string tools = args[at], compiler = args[at + 1];
var compilerArgs = args[(at + 2)..];
string? output = null, source = null;
var rest = new List<string>();
var deps = new List<string>();
for (int i = 0; i < compilerArgs.Length; i++)
{
    string arg = compilerArgs[i];
    if (arg == "-o" && i + 1 < compilerArgs.Length)
        output = compilerArgs[++i];
    else if (arg == "-c" && i + 1 < compilerArgs.Length)
        source = compilerArgs[++i];
    else if (arg is "-MT" or "-MF" or "-MQ" && i + 1 < compilerArgs.Length)
        deps.AddRange([arg, compilerArgs[++i]]);
    else if (arg is "-MD" or "-MMD")
        deps.Add(arg);
    else
        rest.Add(arg);
}
if (output == null || source == null)
    return Run(compiler, compilerArgs);
if (!source.EndsWith(".c"))
{
    Console.Error.WriteLine($"ptr32cc: {source}: the marker reads C only");
    return 1;
}

// Named per process: two builds of one object at once would otherwise rewrite each other's text.
int pid = Environment.ProcessId;
string preprocessed = $"{output}.{pid}.i", marked = $"{output}.{pid}.m.i";
string target = rest.LastOrDefault(a => a.StartsWith("--target="))?["--target=".Length..] ?? "x86_64-linux-gnu";
// Compiling preprocessed text drops -I, which an inline asm .include still searches.
var asmIncludes = rest.Where(a => a.StartsWith("-I") && a.Length > 2).Select(a => "-Wa," + a);
string mark = Path.Combine(tools, "ptr32_mark"), pass = Path.Combine(tools, "ptr32-lower.so");
var steps = new List<(string File, List<string> Args)>
{
    (compiler, [.. rest, .. deps, "-E", source, "-o", preprocessed]),
    (mark, [preprocessed, marked, .. results, "--used", output + ".ptr32used", "--target", target]),
    (compiler, [.. rest, "-fms-extensions", "-Wno-incompatible-library-redeclaration", "-Wno-unused-command-line-argument",
        "-Wno-incompatible-function-pointer-types", "-fpass-plugin=" + pass, .. asmIncludes, "-c", marked, "-o", output]),
};
try
{
    foreach (var (file, stepArgs) in steps)
    {
        int code = Run(file, stepArgs);
        if (code != 0)
            return code;
        if (file == mark && HasMarkedSystemHeader(marked))
            return 1;
    }
}
finally
{
    File.Delete(preprocessed);
    File.Delete(marked);
}
int depfile = deps.IndexOf("-MF");
if (depfile < 0)
    return 0;
return AddToDepfile(deps[depfile + 1], [mark, pass, Environment.ProcessPath!, .. results.Where((_, i) => i % 2 == 1)]);

static int Run(string file, IEnumerable<string> arguments)
{
    using var process = Process.Start(new ProcessStartInfo(file, arguments));
    if (process == null)
    {
        Console.Error.WriteLine($"ptr32cc: cannot start {file}");
        return 1;
    }
    process.WaitForExit();
    return process.ExitCode;
}

// The marker leaves system headers alone; a marked line under /usr/ means a library header came in through -I.
static bool HasMarkedSystemHeader(string marked)
{
    var lineMarker = new Regex(@"^# \d+ ""([^""]*)""");
    string current = "";
    int number = 0;
    foreach (var line in File.ReadLines(marked))
    {
        number++;
        if (lineMarker.Match(line) is { Success: true } m)
            current = m.Groups[1].Value;
        else if (line.Contains("__ptr32") && current.StartsWith("/usr/"))
        {
            Console.Error.WriteLine($"ptr32cc: {marked}:{number}: marked a system header, {current}; include it with -isystem");
            return true;
        }
    }
    return false;
}

// The object depends on the launcher, the marker, the pass and the lists, so a change to one rebuilds it.
static int AddToDepfile(string depfile, IEnumerable<string> paths)
{
    if (!File.Exists(depfile))
    {
        Console.Error.WriteLine($"ptr32cc: the compiler wrote no depfile {depfile}");
        return 1;
    }
    string rule = File.ReadAllText(depfile).TrimEnd();
    File.WriteAllText(depfile, rule + string.Concat(paths.Select(p => " \\\n  " + p)) + "\n");
    return 0;
}
