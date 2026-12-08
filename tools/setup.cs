#!/usr/bin/env dotnet
// Fetches the pinned CMake, toolchains and AppImage runtime, builds SDL3, sentry-native, FreeType, RmlUi and
// shadercross, and publishes the C# tools native to tools/bin.
//
//     dotnet tools/setup.cs
#:property InvariantGlobalization=true
#:property Optimize=true

using System.Diagnostics;
using System.Formats.Tar;
using System.IO.Compression;
using System.Security.Cryptography;

const string CMakeVersion = "4.5.1";
const string ShadercrossCommit = "1ff05bec573988a98ef9e0260b4da44f512b8367";
const string ShadercrossUrl = "https://github.com/libsdl-org/SDL_shadercross";
// GCC 14.1/14.2 at -O2 miscompile DXC's SetUAVSRV: Texture2D<float4> gets a u32 component type and DXIL with a sample
// fails validation (DirectXShaderCompiler issue 9014). Ubuntu 24.04's GCC 13 builds a DXC that crashes on crt_beam, so
// the compiler is pinned to GCC 14 with this flag.
const string ShadercrossCompiler = "14";
const string ShadercrossCxxFlags = "-fno-if-conversion";
const string MingwVersion = "20261117";
const string MingwSha256 = "e7a15a49a2ea95e9f3d8a9d0cfabe5052a4b10fb4777cc54de5a8c27b64bb701";
const string Sdl3Version = "3.4.16";
const string Sdl3Sha256 = "7322236cd12090c3eb40b9728be4d49c76f66ad17d04369584d4ecad5cf77c68";
const string SentryVersion = "0.17.7";
const string SentrySha256 = "abd241373670bcdc35d8ecf8e557dd1555eb38e1e65e3925fdbe36265b9438bf";
const string FreetypeVersion = "2.15.0";
const string FreetypeSha256 = "93cd47eb719c325107f2d3cf087d06299e944c3b48a40b55537302304dea1dd5";
const string RmlUiVersion = "6.3";
const string RmlUiSha256 = "d977298bb6147610e5984d5db85ddf284020d655a8713913f6982074f1dbdede";
const string AppImageRuntimeVersion = "20251108";
const string AppImageRuntimeSha256 = "2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d";
const string CMakeSha256 = "83b71181fb62b4fe8f26067a9321448572e7a43bd04ff6c7f54a24c33698f16d";

string tools = Path.GetDirectoryName((string)AppContext.GetData("EntryPointFilePath")!)!;
string root = Path.GetDirectoryName(tools)!;
string bin = Path.Combine(tools, "bin");
Directory.CreateDirectory(bin);
try
{
    FetchCMake();
    FetchLlvmMingw();
    FetchAppImageRuntime();
    BuildSdl3();
    BuildSentry();
    BuildFreetype();
    BuildRmlUi();
    BuildShadercross();
    foreach (var source in new[] { "build.cs", "ptr32cc.cs", "data.cs", "framediff.cs", "pngcount.cs", "gpudump.cs", "audiodiff.cs", "asm2c.cs", "sweep.cs", "driver.cs", "bench.cs", "primitive_match.cs", "pack_assets.cs", "verify.cs" })
        Publish(Path.Combine(tools, source));
    return 0;
}
catch (Exception e) when (e is IOException or InvalidOperationException or HttpRequestException)
{
    Console.Error.WriteLine(e.Message);
    return 1;
}

void FetchCMake()
{
    string dir = Path.Combine(tools, "cmake");
    string stamp = Path.Combine(dir, "version");
    if (File.Exists(stamp) && File.ReadAllText(stamp).Trim() == CMakeVersion)
        return;
    string url = $"https://github.com/Kitware/CMake/releases/download/v{CMakeVersion}/cmake-{CMakeVersion}-linux-x86_64.tar.gz";
    Console.WriteLine($"fetch {url}");
    byte[] data;
    using (var http = new HttpClient())
        data = http.GetByteArrayAsync(url).GetAwaiter().GetResult();
    if (Convert.ToHexStringLower(SHA256.HashData(data)) != CMakeSha256)
        throw new InvalidOperationException($"{nameof(FetchCMake)}: sha256 mismatch for {url}");
    if (Directory.Exists(dir))
        Directory.Delete(dir, true);
    string prefix = $"cmake-{CMakeVersion}-linux-x86_64/";
    using (var tar = new TarReader(new GZipStream(new MemoryStream(data), CompressionMode.Decompress)))
        for (TarEntry? entry; (entry = tar.GetNextEntry()) != null;)
        {
            if (!entry.Name.StartsWith(prefix) || entry.Name.Length == prefix.Length)
                continue;
            string path = Path.Combine(dir, entry.Name[prefix.Length..]);
            if (entry.EntryType is TarEntryType.Directory)
                Directory.CreateDirectory(path);
            else if (entry.EntryType is TarEntryType.SymbolicLink)
            {
                Directory.CreateDirectory(Path.GetDirectoryName(path)!);
                File.CreateSymbolicLink(path, entry.LinkName);
            }
            else if (entry.EntryType is TarEntryType.RegularFile or TarEntryType.V7RegularFile)
            {
                Directory.CreateDirectory(Path.GetDirectoryName(path)!);
                entry.ExtractToFile(path, true);
            }
        }
    foreach (var name in new[] { "cmake", "ctest" })
    {
        string link = Path.Combine(bin, name);
        File.Delete(link);
        File.CreateSymbolicLink(link, Path.Combine("..", "cmake", "bin", name));
    }
    File.WriteAllText(stamp, CMakeVersion + "\n");
}

// llvm-mingw cross-compiles the Windows x86-64 build (preset win64-release).
// The AppImage type 2 runtime, which the dist target puts in front of the squashfs image.
void FetchAppImageRuntime()
{
    string dir = Path.Combine(tools, "appimage-runtime");
    Directory.CreateDirectory(dir);
    Download($"https://github.com/AppImage/type2-runtime/releases/download/{AppImageRuntimeVersion}/runtime-x86_64",
        Path.Combine(dir, "runtime-x86_64"), AppImageRuntimeSha256);
}

void FetchLlvmMingw()
{
    string dir = Path.Combine(tools, "llvm-mingw");
    string stamp = Path.Combine(dir, "version");
    if (File.Exists(stamp) && File.ReadAllText(stamp).Trim() == MingwVersion)
        return;
    string name = $"llvm-mingw-{MingwVersion}-ucrt-ubuntu-22.04-x86_64";
    string archive = Path.Combine(root, "build", "deps", name + ".tar.xz");
    Directory.CreateDirectory(Path.GetDirectoryName(archive)!);
    Download($"https://github.com/mstorsjo/llvm-mingw/releases/download/{MingwVersion}/{name}.tar.xz", archive, MingwSha256);
    if (Directory.Exists(dir))
        Directory.Delete(dir, true);
    Directory.CreateDirectory(dir);
    Run("tar", ["-xJf", archive, "--strip-components=1", "-C", dir], root);
    File.WriteAllText(stamp, MingwVersion + "\n");
}

// SDL3 from its source release, static for the port: tools/sdl3 (Linux, also shared for shadercross) and
// tools/sdl3-mingw (Windows). SDL's dynamic API still lets a player load another SDL3 with SDL3_DYNAMIC_API.
void BuildSdl3()
{
    string archive = Path.Combine(root, "build", "deps", $"SDL3-{Sdl3Version}.tar.gz");
    string source = Path.Combine(root, "build", "deps", $"SDL3-{Sdl3Version}");
    string[] options = ["-G", "Ninja", "-S", source, "-DCMAKE_BUILD_TYPE=Release", "-DSDL_STATIC=ON", "-DSDL_TESTS=OFF",
        "-DSDL_TEST_LIBRARY=OFF", "-DSDL_EXAMPLES=OFF"];
    (string Dir, string[] Options)[] builds =
    [
        (Path.Combine(tools, "sdl3"), ["-DCMAKE_C_COMPILER=clang-23", "-DCMAKE_CXX_COMPILER=clang++-23", "-DSDL_SHARED=ON",
            "-DCMAKE_POSITION_INDEPENDENT_CODE=ON"]),
        (Path.Combine(tools, "sdl3-mingw"), [$"-DCMAKE_TOOLCHAIN_FILE={Path.Combine(root, "cmake", "mingw.cmake")}",
            "-DSDL_SHARED=OFF"]),
    ];
    foreach (var (dir, extra) in builds)
    {
        string stamp = Path.Combine(dir, "version");
        string version = $"{Sdl3Version} static";
        if (File.Exists(stamp) && File.ReadAllText(stamp).Trim() == version)
            continue;
        Directory.CreateDirectory(Path.GetDirectoryName(archive)!);
        Download($"https://github.com/libsdl-org/SDL/releases/download/release-{Sdl3Version}/SDL3-{Sdl3Version}.tar.gz",
            archive, Sdl3Sha256);
        if (!Directory.Exists(source))
            Run("tar", ["-xzf", archive, "-C", Path.GetDirectoryName(source)!], root);
        // SDL's configure fails when the build path starts with the source path, so no "SDL3-3.4.16-build".
        string build = Path.Combine(root, "build", "deps", Path.GetFileName(dir) + "-build");
        string cmake = Path.Combine(bin, "cmake");
        Run(cmake, [.. options, "-B", build, $"-DCMAKE_INSTALL_PREFIX={dir}", .. extra], root);
        Run(cmake, ["--build", build, "-j", "4"], root);
        if (Directory.Exists(dir))
            Directory.Delete(dir, true);
        Run(cmake, ["--install", build], root);
        File.WriteAllText(stamp, version + "\n");
    }
}

// sentry-native with the crashpad backend, static, for public release builds: tools/sentry (Linux, no transport; the
// game posts envelopes itself) and tools/sentry-mingw (WinHTTP, static runtime). crashpad_handler goes beside the game.
void BuildSentry()
{
    string deps = Path.Combine(root, "build", "deps");
    string archive = Path.Combine(deps, $"sentry-native-{SentryVersion}.zip");
    string source = Path.Combine(deps, $"sentry-native-{SentryVersion}");
    string mingw = Path.Combine(tools, "llvm-mingw");
    // crashpad includes <Windows.h> and <NTSecAPI.h>; mingw headers are lower case and Linux paths are case sensitive.
    string caseDir = Path.Combine(deps, "mingw-case");
    string[] options = ["-G", "Ninja", "-S", source, "-DCMAKE_BUILD_TYPE=RelWithDebInfo", "-DSENTRY_BACKEND=crashpad",
        "-DSENTRY_BUILD_SHARED_LIBS=OFF", "-DSENTRY_BUILD_TESTS=OFF", "-DSENTRY_BUILD_EXAMPLES=OFF",
        "-DCRASHPAD_ZLIB_SYSTEM=OFF"];
    (string Dir, string[] Options)[] builds =
    [
        (Path.Combine(tools, "sentry"), ["-DCMAKE_C_COMPILER=clang-23", "-DCMAKE_CXX_COMPILER=clang++-23",
            "-DSENTRY_TRANSPORT=none"]),
        (Path.Combine(tools, "sentry-mingw"), [$"-DCMAKE_TOOLCHAIN_FILE={Path.Combine(root, "cmake", "mingw.cmake")}",
            "-DSENTRY_TRANSPORT=winhttp", "-DSENTRY_BUILD_RUNTIMESTATIC=ON", $"-DCMAKE_C_FLAGS=-I{caseDir}",
            $"-DCMAKE_CXX_FLAGS=-I{caseDir}", $"-DCMAKE_ASM_MASM_COMPILER={Path.Combine(mingw, "bin", "llvm-ml")}",
            "-DCMAKE_ASM_MASM_FLAGS=-m64", "-DCMAKE_EXE_LINKER_FLAGS=-static"]),
    ];
    foreach (var (dir, extra) in builds)
    {
        string stamp = Path.Combine(dir, "version");
        string version = $"{SentryVersion} static";
        if (File.Exists(stamp) && File.ReadAllText(stamp).Trim() == version)
            continue;
        Directory.CreateDirectory(deps);
        Download($"https://github.com/getsentry/sentry-native/releases/download/{SentryVersion}/sentry-native.zip",
            archive, SentrySha256);
        if (!Directory.Exists(source))
            ZipFile.ExtractToDirectory(archive, source);
        Directory.CreateDirectory(caseDir);
        foreach (var name in new[] { "Windows.h", "NTSecAPI.h" })
        {
            string link = Path.Combine(caseDir, name);
            File.Delete(link);
            File.CreateSymbolicLink(link, Path.Combine(mingw, "x86_64-w64-mingw32", "include", name.ToLowerInvariant()));
        }
        string build = Path.Combine(deps, Path.GetFileName(dir) + "-build");
        string cmake = Path.Combine(bin, "cmake");
        Run(cmake, [.. options, "-B", build, $"-DCMAKE_INSTALL_PREFIX={dir}", .. extra], root);
        Run(cmake, ["--build", build, "-j", "4"], root);
        if (Directory.Exists(dir))
            Directory.Delete(dir, true);
        Run(cmake, ["--install", build, "--strip"], root);    // crashpad_handler without debug info
        File.WriteAllText(stamp, version + "\n");
    }
}

// Builds a static library with CMake for Linux (tools/NAME) and Windows (tools/NAME-mingw) from `source`, unless the
// install's version stamp says it is current.
void BuildStatic(string name, string source, string version, Func<string, string[]> getOptions)
{
    (string Dir, string[] Options)[] builds =
    [
        (Path.Combine(tools, name), ["-DCMAKE_C_COMPILER=clang-23", "-DCMAKE_CXX_COMPILER=clang++-23"]),
        (Path.Combine(tools, name + "-mingw"), [$"-DCMAKE_TOOLCHAIN_FILE={Path.Combine(root, "cmake", "mingw.cmake")}"]),
    ];
    foreach (var (dir, extra) in builds)
    {
        string stamp = Path.Combine(dir, "version");
        if (File.Exists(stamp) && File.ReadAllText(stamp).Trim() == version)
            continue;
        string build = Path.Combine(root, "build", "deps", Path.GetFileName(dir) + "-build");
        string cmake = Path.Combine(bin, "cmake");
        Run(cmake, ["-G", "Ninja", "-S", source, "-B", build, "-DCMAKE_BUILD_TYPE=Release", "-DBUILD_SHARED_LIBS=OFF",
            $"-DCMAKE_INSTALL_PREFIX={dir}", .. extra, .. getOptions(dir)], root);
        Run(cmake, ["--build", build, "-j", "4"], root);
        if (Directory.Exists(dir))
            Directory.Delete(dir, true);
        Run(cmake, ["--install", build, "--strip"], root);
        File.WriteAllText(stamp, version + "\n");
    }
}

// FreeType for RmlUi's font engine: TrueType only, no compressed or colour fonts.
void BuildFreetype()
{
    string deps = Path.Combine(root, "build", "deps");
    string archive = Path.Combine(deps, $"freetype-{FreetypeVersion}.tar.xz");
    string source = Path.Combine(deps, $"freetype-{FreetypeVersion}");
    Directory.CreateDirectory(deps);
    Download($"https://download.savannah.gnu.org/releases/freetype/freetype-{FreetypeVersion}.tar.xz", archive,
        FreetypeSha256);
    if (!Directory.Exists(source))
        Run("tar", ["-xJf", archive, "-C", deps], root);
    BuildStatic("freetype", source, $"{FreetypeVersion} static", _ => ["-DFT_DISABLE_ZLIB=ON", "-DFT_DISABLE_BZIP2=ON",
        "-DFT_DISABLE_PNG=ON", "-DFT_DISABLE_HARFBUZZ=ON", "-DFT_DISABLE_BROTLI=ON"]);
}

// RmlUi core with the FreeType font engine, for the port's own screens.
void BuildRmlUi()
{
    string deps = Path.Combine(root, "build", "deps");
    string archive = Path.Combine(deps, $"RmlUi-{RmlUiVersion}.tar.gz");
    string source = Path.Combine(deps, $"RmlUi-{RmlUiVersion}");
    Directory.CreateDirectory(deps);
    Download($"https://github.com/mikke89/RmlUi/archive/refs/tags/{RmlUiVersion}.tar.gz", archive, RmlUiSha256);
    if (!Directory.Exists(source))
        Run("tar", ["-xzf", archive, "-C", deps], root);
    BuildStatic("rmlui", source, $"{RmlUiVersion} static {FreetypeVersion}", dir =>
    {
        string freetype = Path.Combine(tools, Path.GetFileName(dir).Replace("rmlui", "freetype"));
        string include = Path.Combine(freetype, "include", "freetype2");
        return ["-DRMLUI_FONT_ENGINE=freetype", "-DRMLUI_SAMPLES=OFF", "-DRMLUI_PRECOMPILED_HEADERS=OFF",
            $"-DFREETYPE_LIBRARY={Path.Combine(freetype, "lib", "libfreetype.a")}",
            $"-DFREETYPE_INCLUDE_DIR_ft2build={include}", $"-DFREETYPE_INCLUDE_DIR_freetype2={include}",
            "-DCMAKE_DISABLE_FIND_PACKAGE_freetype=ON"];
    });
}

void Download(string url, string path, string sha256)
{
    if (!File.Exists(path) || Convert.ToHexStringLower(SHA256.HashData(File.ReadAllBytes(path))) != sha256)
    {
        Console.WriteLine($"fetch {url}");
        using var http = new HttpClient();
        File.WriteAllBytes(path, http.GetByteArrayAsync(url).GetAwaiter().GetResult());
    }
    if (Convert.ToHexStringLower(SHA256.HashData(File.ReadAllBytes(path))) != sha256)
        throw new InvalidOperationException($"{nameof(Download)}: sha256 mismatch for {url}");
}

// SDL_shadercross has no releases: build the pinned commit with its vendored DXC and SPIRV-Cross. The DXC fork is
// old LLVM code, so it builds with the system compiler, not clang-23.
void BuildShadercross()
{
    string dir = Path.Combine(tools, "shadercross");
    string stamp = Path.Combine(dir, "version");
    string version = $"{ShadercrossCommit} gcc-{ShadercrossCompiler} {ShadercrossCxxFlags} rpath-sdl3";
    if (File.Exists(stamp) && File.ReadAllText(stamp).Trim() == version)
        return;
    string deps = Path.Combine(root, "build", "deps");
    string source = Path.Combine(deps, "SDL_shadercross");
    string build = Path.Combine(deps, "SDL_shadercross-build");
    // A build of another version or compiler (a restored CI cache) would keep its CMake cache.
    if (Directory.Exists(build))
        Directory.Delete(build, true);
    Directory.CreateDirectory(deps);
    if (!Directory.Exists(Path.Combine(source, ".git")))
        Run("git", ["clone", "--filter=blob:none", "--no-checkout", ShadercrossUrl, source], deps);
    Run("git", ["checkout", "-q", ShadercrossCommit], source);
    Run("git", ["submodule", "update", "--init", "--recursive", "--filter=blob:none"], source);
    string sdl3 = Path.Combine(tools, "sdl3");
    string cmake = Path.Combine(bin, "cmake");
    Run(cmake, ["-G", "Ninja", "-S", source, "-B", build, "-DCMAKE_BUILD_TYPE=Release", $"-DCMAKE_C_COMPILER=gcc-{ShadercrossCompiler}",
        $"-DCMAKE_CXX_COMPILER=g++-{ShadercrossCompiler}", $"-DCMAKE_CXX_FLAGS={ShadercrossCxxFlags}", $"-DCMAKE_INSTALL_PREFIX={dir}",
        "-DCMAKE_INSTALL_RPATH=$ORIGIN/../lib;$ORIGIN/../../sdl3/lib", "-DCMAKE_INSTALL_RPATH_USE_LINK_PATH=ON",
        $"-DSDL3_DIR={Path.Combine(sdl3, "lib", "cmake", "SDL3")}",
        "-DSDLSHADERCROSS_VENDORED=ON", "-DSDLSHADERCROSS_DXC=ON", "-DSDLSHADERCROSS_CLI=ON",
        "-DSDLSHADERCROSS_SHARED=OFF", "-DSDLSHADERCROSS_STATIC=ON", "-DSDLSHADERCROSS_SPIRVCROSS_SHARED=OFF",
        "-DSDLSHADERCROSS_INSTALL=ON"], root);
    Run(cmake, ["--build", build, "-j", "4"], root);    // DXC is LLVM: keep the jobs at the port's limit
    if (Directory.Exists(dir))
        Directory.Delete(dir, true);
    Run(cmake, ["--install", build], root);
    string link = Path.Combine(bin, "shadercross");
    File.Delete(link);
    File.CreateSymbolicLink(link, Path.Combine("..", "shadercross", "bin", "shadercross"));
    File.WriteAllText(stamp, version + "\n");
}

void Run(string file, string[] args, string directory)
{
    Console.WriteLine($"{Path.GetFileName(file)} {string.Join(' ', args)}");
    var start = new ProcessStartInfo(file, args) { WorkingDirectory = directory };
    using var process = Process.Start(start) ?? throw new InvalidOperationException($"{nameof(Run)}: cannot start {file}");
    process.WaitForExit();
    if (process.ExitCode != 0)
        throw new InvalidOperationException($"{file} exited with {process.ExitCode}");
}

void Publish(string source)
{
    string binary = Path.Combine(bin, Path.GetFileNameWithoutExtension(source));
    // A hash, not mtimes: a checkout gives every source a new mtime, which would republish the cached tools.
    string stamp = binary + ".source";
    string hash = Convert.ToHexStringLower(SHA256.HashData(
        File.ReadAllBytes(source).Concat(File.ReadAllBytes(Path.Combine(tools, "Directory.Build.props"))).ToArray()));
    if (File.Exists(binary) && File.Exists(stamp) && File.ReadAllText(stamp).Trim() == hash)
        return;
    Console.WriteLine($"publish {Path.GetRelativePath(root, source)}");
    var start = new ProcessStartInfo("dotnet", ["publish", source, "-o", bin, "-v", "q"])
    {
        WorkingDirectory = root,
        RedirectStandardOutput = true,
    };
    start.Environment["DOTNET_CLI_TELEMETRY_OPTOUT"] = "1";
    start.Environment["DOTNET_NOLOGO"] = "1";
    using var process = Process.Start(start) ?? throw new InvalidOperationException($"{nameof(Publish)}: cannot start dotnet");
    string output = process.StandardOutput.ReadToEnd();
    process.WaitForExit();
    if (process.ExitCode != 0)
        throw new InvalidOperationException($"{nameof(Publish)}: dotnet publish {source} failed\n{output}");
    File.SetLastWriteTimeUtc(binary, DateTime.UtcNow);    // publish copies a cached build with its old mtime
    File.WriteAllText(stamp, hash + "\n");
}
