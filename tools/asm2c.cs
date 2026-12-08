// asm2c for SMT1: R3000 functions from the disc files and the IDB export as marked C, and the Redux vectors packed
// for the replay. Adapted from p2-decomp's tools/asm2c/asm2c.cs.
//
//     asm2c translate EXPORT DISC REPLACE REDIRECT LEFTOVERS FUNCTIONS OUT [check] [--english=DISC,PATCH] [--threading=FILE]
//         EXPORT holds the IDB export (tools/ida/export.py), DISC the EXE and data000N.bin (`build disc`), REPLACE the
//         native function list (src/replace.tsv), REDIRECT the call sites that call another function (src/redirect.tsv), LEFTOVERS the explained suspects (src/leftovers.tsv), FUNCTIONS the functions data words name (`data write`). Writes
//         OUT/c/<segment>_<n>.c (marked C, one function each under its IDB name and prototype, every IDB function but
//         the BIOS ROM's), OUT/c/replay_*.c (translations of replaced functions, for the replay), OUT/table.c
//         (function and block tables, marked), OUT/missing.c (an aborting body per function that is neither
//         translated nor replaced), OUT/native_stubs.c (weak aborting bodies of replaced functions, linked outside
//         game.o), OUT/a2c_prototypes.h, OUT/native_cpp.h, OUT/exports.txt (replaced symbols), OUT/sources.cmake,
//         OUT/report.tsv (per function: ok or the reason, notes), OUT/proto_suspects.tsv and OUT/overlay_returns.tsv.
//         --english=DISC,PATCH: DISC the English patch disc (`build disc`, with enpatch.bin), PATCH src/enpatch.tsv. Each
//         function whose English code differs is also translated as <name>_en into OUT/c/english_<n>.c, and its
//         Japanese body calls that one while smtEnglishText is set; the patch's own functions go to OUT/c/enpatch_<n>.c.
//         --threading=FILE: src/threading.tsv. The functions of its rows whose fix starts with "interrupt mask" run
//         holding the interrupt mask: each becomes a wrapper that takes it around a static body.
//     asm2c pack EXPORT DISC OUT RUN...
//         Reads RUN/vectors.jsonl.gz of each Redux run, writes OUT/vectors.bin (format in src/replay.cpp).
using System.Buffers.Binary;
using System.IO.Compression;
using System.Text;
using System.Text.Json;

try
{
    return args switch
    {
        ["translate", var export, var disc, var replace, var redirect, var leftovers, var functions, var output, .. var options]
            when options.All(o => o == "check" || o.StartsWith("--english=") || o.StartsWith("--threading=")) =>
            Commands.Translate(new Game(export, disc), GetEnglish(export, options), replace, redirect, leftovers, functions, output,
                checkAccess: options.Contains("check"),
                threadingPath: options.FirstOrDefault(o => o.StartsWith("--threading="))?["--threading=".Length..]),
        ["pack", var export, var disc, var output, .. var runs] when runs.Length > 0 => Commands.Pack(new Game(export, disc), output, runs),
        _ => PrintUsage(),
    };
}
catch (Exception e) when (e is InvalidOperationException or IOException)
{
    Console.Error.WriteLine(e.Message);
    return 1;
}

static int PrintUsage()
{
    Console.Error.WriteLine("usage: asm2c translate EXPORT DISC REPLACE REDIRECT LEFTOVERS FUNCTIONS OUT [check] [--english=DISC,PATCH] [--threading=FILE] | asm2c pack EXPORT DISC OUT RUN... (see tools/asm2c.cs)");
    return 2;
}

static Game? GetEnglish(string export, string[] options) =>
    options.FirstOrDefault(o => o.StartsWith("--english="))?["--english=".Length..].Split(',') is [var disc, var patch]
        ? new Game(export, disc, patch) : null;

/// A run of game memory the data writer defines (tools/data.cs): its IDB range and host symbol.
sealed record Block(string Name, uint Start, uint Size, int Overlay)
{
    public string Symbol => $"smtData_{Name}";
}

sealed record Label(string Name, uint Address, uint Size, Block Block);

/// An IDB function: IDB range, segment, the overlay index (-1 for the EXE) and the delta from its game address.
sealed class Function(string name, uint start, uint end, string segment, int overlay, uint delta)
{
    public string Name { get; } = name;
    public uint Start { get; } = start;
    public uint End { get; } = end;
    public string Segment { get; } = segment;
    public int Overlay { get; } = overlay;
    public uint Delta { get; } = delta;
    public uint GameStart => Start - Delta;
    public uint[] Words { get; set; } = [];
    /// The IDB prototype; null when the IDB gives none.
    public Proto? Proto { get; set; }
    /// The overlay whose window items the code reaches: its own, or for English patch code the one its callers run in.
    public int View { get; set; } = overlay;
    /// An English patch function whose body is hand-written (src/patch.c), not translated.
    public bool Written { get; init; }
    /// Caller-saved registers (bit n: GPR n, 32 hi, 33 lo) a call may change. The English patch keeps values in the
    /// ones a callee leaves alone (its code is built with GCC's -fipa-ra), so for the English disc these are measured.
    public ulong Clobbers { get; set; } = Translator.CallerSaved;
}

/// A C type as the export describes it: class (v void, i integer, p pointer, l 64-bit, s struct, f float, x other),
/// size in bytes, signedness and the C spelling.
sealed record CType(char Class, int Size, bool Signed, string Spelling)
{
    public static CType Parse(string text)
    {
        int semi = text.IndexOf(';');
        string head = text[..semi];
        bool signed = head.EndsWith('s');
        int size = int.Parse(head[1..].TrimEnd('s'));
        return new CType(head[0], size, signed, Fix(text[(semi + 1)..]));
    }

    // IDA's keywords and builtin names in C.
    static readonly (string Pattern, string To)[] Keywords = [(@"\b(__fastcall|__cdecl|__stdcall) ?", ""),
        (@"\bunsigned __int8\b", "u8"), (@"\bunsigned __int16\b", "u16"), (@"\bunsigned __int32\b", "u32"),
        (@"\b(signed )?__int8\b", "s8"), (@"\b__int16\b", "s16"), (@"\b__int32\b", "s32"), (@"\b__int64\b", "s64"),
        (@"\b_BYTE\b", "u8"), (@"\b_WORD\b", "u16"), (@"\b_DWORD\b", "u32"), (@"\b_BOOL4\b", "s32"), (@"\b_BOOL2\b", "s16"), (@"\b_BOOL1\b", "s8")];

    static string Fix(string spelling)
    {
        foreach (var (pattern, to) in Keywords)
            spelling = System.Text.RegularExpressions.Regex.Replace(spelling, pattern, to);
        return spelling.Trim();
    }

    /// The type as a declaration specifier: a spelling with a declarator part ((*)(), [n]) goes through __typeof__.
    public string Specifier => Spelling.Contains('(') || Spelling.Contains('[') ? $"__typeof__({Spelling})" : Spelling;
    /// The integer type native C++ uses for it (pointers are GameAddr, a u32).
    public string NativeType => Class switch
    {
        'v' => "void",
        'p' => "u32",
        'i' => (Size, Signed) switch { (1, true) => "s8", (1, false) => "u8", (2, true) => "s16", (2, false) => "u16", (_, true) => "s32", _ => "u32" },
        _ => throw new InvalidOperationException($"{nameof(NativeType)}: {Spelling} has no native form"),
    };
    /// Argument words it takes (o32: one per 4 bytes, a struct by value in consecutive words).
    public int Words => Class == 's' ? (Size + 3) / 4 : Class == 'l' ? 2 : 1;
}

/// A function prototype from the export: return type, parameter types, variadic.
sealed record Proto(CType Return, List<CType> Params, bool Variadic)
{
    public static Proto? Parse(string[] row, int first)
    {
        if (row[first] == "-")
            return null;
        return new Proto(CType.Parse(row[first + 1]), [.. row.Skip(first + 2).Select(CType.Parse)], row[first] == "1");
    }

    /// The first argument word of each parameter: words 0-3 are a0-a3, word k > 3 is at the entry sp + 4k.
    public List<int> GetFirstWords()
    {
        var first = new List<int>();
        int word = 0;
        foreach (var p in Params)
        {
            first.Add(word);
            word += p.Words;
        }
        return first;
    }

    public int ArgumentWords => Params.Sum(p => p.Words);
    public bool ReturnsValue => Return.Class != 'v';

    /// The declaration of a function of this type named `name` with parameters p0, p1, ...; a name the host also
    /// defines gets its own linker symbol (compiler.h SMT_GAME_SYMBOL).
    public string Declare(string name, bool symbol = true)
    {
        var ps = Params.Select((p, k) => $"{p.Specifier} p{k}").ToList();
        if (Variadic)
            ps.Add("...");
        return $"{Return.Specifier} {name}({(ps.Count == 0 ? "void" : string.Join(", ", ps))}){(symbol ? Game.GetSymbol(name) : "")}";
    }

    /// The pointer type to a function of this type.
    public string PointerType
    {
        get
        {
            var ps = Params.Select(p => p.Spelling).ToList();
            if (Variadic)
                ps.Add("...");
            return $"{Return.Specifier} (*)({(ps.Count == 0 ? "void" : string.Join(", ", ps))})";
        }
    }

    /// The declaration native code uses: integers only (pointers are u32 words); prefix qualifies the type names.
    public string DeclareNative(string name, string prefix = "", bool symbol = true)
    {
        var ps = Params.Select((p, k) => $"{prefix}{p.NativeType} p{k}").ToList();
        if (Variadic)
            ps.Add("...");
        string ret = Return.Class == 'v' ? "void" : prefix + Return.NativeType;
        return $"{ret} {name}({(ps.Count == 0 ? "void" : string.Join(", ", ps))}){(symbol ? Game.GetSymbol(name) : "")}";
    }
}

/// A scalar a member access reaches: its path below the struct (`a.b[2]`), the leaf's C spelling, whether it is a
/// pointer, and the struct its pointer points to (null when none or not a struct).
sealed record Field(string Path, string Spelling, bool Pointer, string? Pointee);

/// The IDB's struct and union layouts (types.tsv), to name the field an access reaches.
sealed class Layouts
{
    sealed record Member(string Name, uint Offset, uint Size, bool Pointer, string Type);

    readonly Dictionary<string, (uint Size, List<Member> Members)> types = new(StringComparer.Ordinal);
    readonly Dictionary<(string, uint, uint), Field?> found = [];

    // Integer spellings and the load or store type of the same size and signedness.
    static readonly Dictionary<string, string> Integers = new(StringComparer.Ordinal)
    {
        ["u8"] = "u8", ["unsigned char"] = "u8", ["PACKET"] = "u8", ["s8"] = "s8", ["char"] = "s8",
        ["signed char"] = "s8", ["u16"] = "u16", ["unsigned short"] = "u16", ["s16"] = "s16", ["short"] = "s16",
        ["u32"] = "u32", ["unsigned int"] = "u32", ["s32"] = "s32", ["int"] = "s32", ["BOOL"] = "s32",
    };
    static readonly System.Text.RegularExpressions.Regex ArrayType = new(@"^([^\[\]()]*?)\[(\d+)\]((?:\[\d+\])*)$");
    static readonly System.Text.RegularExpressions.Regex Identifier = new(@"^[A-Za-z_]\w*$");

    public Layouts(string export)
    {
        foreach (var r in Game.ReadTsv(Path.Combine(export, "types.tsv")))
        {
            if (!types.TryGetValue(r[0], out var t))
                types[r[0]] = t = (Game.Hex(r[1]), []);
            if (Identifier.IsMatch(r[2]))
                t.Members.Add(new Member(r[2], Game.Hex(r[3]), Game.Hex(r[4]), r[5] == "1", r[6]));
        }
    }

    /// The load or store type of an integer spelling, or null.
    public static string? GetIntegerType(string spelling) => Integers.GetValueOrDefault(spelling);

    /// The struct a pointer spelling (`struct X *`, `X *`) points to, when the layouts have it.
    public string? GetPointee(string spelling)
    {
        if (!spelling.EndsWith('*') || spelling.Contains('(') || spelling.Contains('['))
            return null;
        string name = StripTag(spelling[..^1].Trim());
        return types.ContainsKey(name) && Identifier.IsMatch(name) ? name : null;
    }

    static string StripTag(string spelling)
    {
        foreach (var tag in new[] { "const ", "struct ", "union " })
            if (spelling.StartsWith(tag))
                spelling = spelling[tag.Length..];
        return spelling.Trim();
    }

    /// The scalar field of `size` bytes at `offset` in struct `type`, or null when none matches exactly.
    public Field? FindField(string type, uint offset, uint size)
    {
        if (!found.TryGetValue((type, offset, size), out var f))
            found[(type, offset, size)] = f = types.TryGetValue(type, out var t) ? FindIn(t.Members, offset, size, "") : null;
        return f;
    }

    /// The scalar field of `size` bytes at `offset` in an object of IDB type `spelling` and `total` bytes.
    public Field? FindInObject(string spelling, uint total, uint offset, uint size) =>
        Find(spelling, total, false, offset, size, "");

    Field? FindIn(List<Member> members, uint offset, uint size, string prefix)
    {
        foreach (var m in members)
            if (offset - m.Offset < m.Size
                && Find(m.Type, m.Size, m.Pointer, offset - m.Offset, size, prefix + m.Name) is { } f)
                return f;
        return null;
    }

    /// The field at `offset` in an object of C type `spelling` and `total` bytes, the object named by `path`.
    Field? Find(string spelling, uint total, bool pointer, uint offset, uint size, string path)
    {
        if (ArrayType.Match(spelling) is { Success: true } array)
        {
            uint count = uint.Parse(array.Groups[2].Value);
            if (count == 0 || total % count != 0)
                return null;
            uint element = total / count;
            return Find(array.Groups[1].Value.Trim() + array.Groups[3].Value, element, false, offset % element, size,
                $"{path}[{offset / element}]");
        }
        if (pointer || spelling.EndsWith('*') && !spelling.Contains('('))
            return offset == 0 && size == 4 && total == 4 ? new Field(path, spelling, true, GetPointee(spelling)) : null;
        if (GetIntegerType(spelling) != null)
            return offset == 0 && size == total ? new Field(path, spelling, false, null) : null;
        return types.TryGetValue(StripTag(spelling), out var t) ? FindIn(t.Members, offset, size, path + ".") : null;
    }
}

/// The IDB export and the disc files: functions with their code words, blocks, labels, jump tables.
sealed class Game
{
    public const uint ExeStart = 0x80010000;
    public const uint WindowStart = 0x80117790;
    public const uint WindowEnd = 0x80125360;
    const uint ExeHeader = 0x800;
    const uint HeapStart = 0x80125800;
    const uint StackStart = 0x801F8000;
    const uint RamEnd = 0x80200000;
    /// crt0 `start` sets gp to this value before main; no game function changes it.
    public const uint Gp = 0x800B6C5C;
    public const uint PsyqStart = 0x8006DEAC;
    public const uint PsyqEnd = 0x8009E6C8;

    public List<Function> Functions { get; } = [];
    public Dictionary<uint, Function> ByStart { get; } = [];
    public Dictionary<string, Function> ByName { get; } = [];
    public List<Block> Blocks { get; } = [];
    public List<Label> Labels { get; } = [];
    /// Per jump instruction (IDB address): the table's words (game addresses).
    public Dictionary<uint, uint[]> JumpTables { get; } = [];
    /// Per indirect call (IDB address of the jalr or jr): where Hex-Rays' type of the called pointer comes from
    /// (typed, cast: the pointer is untyped, none) and that type.
    public Dictionary<uint, (string Source, Proto? Proto)> IndirectCalls { get; } = [];
    /// Jump tables as game ranges: start, size in bytes, overlay index (-1: the EXE).
    public List<(uint Start, uint Size, int Overlay)> TableRanges { get; } = [];
    /// Overlay index to the u32 id its file starts with, and the overlay segment ranges.
    public uint[] OverlayIds { get; } = new uint[8];
    public (uint Start, uint End, uint Delta)[] Overlays { get; } = new (uint, uint, uint)[8];
    public byte[] Exe { get; }
    public byte[][] OverlayFiles { get; } = new byte[8][];
    readonly Dictionary<string, (uint Address, uint Size, string Kind, string Segment)> names = [];
    /// The IDB type of each named item that has one.
    readonly Dictionary<string, string> nameTypes = [];
    public Layouts Layouts { get; }
    readonly List<Label> labelsByAddress;

    /// The English patch's code and data (enpatch.bin of the English disc) at PatchStart; null for the retail disc.
    public byte[]? Patch { get; }
    public const uint PatchStart = 0x801281B8;
    /// The rows of src/enpatch.tsv: kind, then the kind's columns.
    public List<string[]> PatchRows { get; } = [];

    /// `patchTable` (src/enpatch.tsv) reads the English disc: the patch's functions, prototypes and jump tables are
    /// added, and the stores its install functions make into EXE function bodies are applied to the EXE image.
    public Game(string export, string disc, string? patchTable = null)
    {
        Exe = File.ReadAllBytes(Path.Combine(disc, "SLPS_031.70"));
        PatchRows = patchTable == null ? [] : ReadTsv(patchTable);
        var patchRows = PatchRows;
        if (patchTable != null)
            Patch = File.ReadAllBytes(Path.Combine(disc, "enpatch.bin"));
        uint exeSize = BinaryPrimitives.ReadUInt32LittleEndian(Exe.AsSpan(0x1C));
        foreach (var r in ReadTsv(Path.Combine(export, "names.tsv")))
        {
            names[r[1]] = (Hex(r[0]), Hex(r[2]), r[3], r[4]);
            if (r.Length > 5 && r[5].Length > 0)
                nameTypes[r[1]] = CType.Parse("x0;" + r[5]).Spelling;
        }
        Layouts = new Layouts(export);
        var deltas = new Dictionary<string, uint>();
        foreach (var r in ReadTsv(Path.Combine(export, "segments.tsv")))
        {
            string name = r[0];
            uint start = Hex(r[1]), end = Hex(r[2]), delta = Hex(r[3]);
            deltas[name] = delta;
            switch (name)
            {
                case "TEXT":
                    Blocks.Add(new Block(name, start, end - start, -1));
                    break;
                case "scratchpad":
                    Blocks.Add(new Block(name, start, end - start, -1));
                    break;
                case "ovl_window":
                    Blocks.Add(new Block("window", start, end - start, -1));
                    break;
                case "RAM" when start == 0x80000000:
                    break;
                case "RAM" when start == ExeStart + exeSize:
                    Blocks.Add(new Block("bss", start, end - start, -1));
                    break;
                case "RAM" when start == WindowEnd && end == RamEnd:
                    Blocks.Add(new Block("vars", start, HeapStart - start, -1));
                    // The patch lies in the heap's range on the PS1: its block comes first, so its addresses resolve to it.
                    if (Patch != null)
                        Blocks.Add(new Block("enpatch", PatchStart, (uint)Patch.Length, -1));
                    Blocks.Add(new Block("heap", HeapStart, StackStart - HeapStart, -1));
                    Blocks.Add(new Block("stack", StackStart, end - StackStart, -1));
                    break;
                case var _ when name.StartsWith("data000"):
                    int n = name[^1] - '0';
                    OverlayFiles[n] = File.ReadAllBytes(Path.Combine(disc, name + ".bin"));
                    OverlayIds[n] = BinaryPrimitives.ReadUInt32LittleEndian(OverlayFiles[n]);
                    Overlays[n] = (start, end, delta);
                    Blocks.Add(new Block(name, start, WindowEnd - WindowStart, n));
                    break;
                default:
                    throw new InvalidOperationException($"{nameof(Game)}: segment {name} {start:x8} has no block");
            }
        }
        foreach (var (name, (address, size, kind, _)) in names.OrderBy(n => n.Value.Address))
            if (kind == "D" && GetBlock(address) is { } block && ResolveWindowName(name, address) == null)
                Labels.Add(new Label(name, address, size, block));
        labelsByAddress = [.. Labels.OrderBy(l => l.Address)];

        var exportFunctions = ReadTsv(Path.Combine(export, "functions.tsv"));
        foreach (var r in patchRows.Where(r => r[0] == "install"))
            ApplyInstall(Hex(r[1]), r.Length > 2 && r[2] != "" ? Hex(r[2]) : uint.MaxValue,
                exportFunctions.Where(f => f[3] == "TEXT").Select(f => (Hex(f[0]), Hex(f[1]))).ToList());
        foreach (var r in exportFunctions)
        {
            if (r[3] == "bios")
                continue;
            int overlay = r[3].StartsWith("data000") ? r[3][^1] - '0' : -1;
            var f = new Function(r[2], Hex(r[0]), Hex(r[1]), r[3], overlay, overlay < 0 ? 0 : deltas[r[3]]);
            f.Words = ReadWords(f.Start, (f.End - f.Start) / 4, overlay);
            Functions.Add(f);
            ByStart[f.Start] = f;
            ByName[f.Name] = f;
        }
        foreach (var r in ReadTsv(Path.Combine(export, "prototypes.tsv")))
            if (ByStart.TryGetValue(Hex(r[0]), out var f))
                f.Proto = Proto.Parse(r, 2);
        // enpatch.tsv function rows: start, end, name, the overlay its window calls reach (-1: none), then the
        // prototype as prototypes.tsv gives it (variadic, return, parameters). A patch row is the same with a
        // hand-written body.
        foreach (var r in patchRows.Where(r => r[0] is "function" or "patch"))
        {
            var f = new Function(r[3], Hex(r[1]), Hex(r[2]), "enpatch", -1, 0) { View = int.Parse(r[4]), Written = r[0] == "patch" };
            f.Words = ReadWords(f.Start, (f.End - f.Start) / 4, -1);
            f.Proto = Proto.Parse(r, 5);
            Functions.Add(f);
            ByStart[f.Start] = f;
            ByName[f.Name] = f;
        }
        foreach (var r in ReadTsv(Path.Combine(export, "calls.tsv")))
            IndirectCalls[Hex(r[0])] = (r[2], Proto.Parse(r, 3));
        // enpatch.tsv call rows: an indirect call site in the English code, then its prototype.
        foreach (var r in patchRows.Where(r => r[0] == "call"))
            IndirectCalls[Hex(r[1])] = ("typed", Proto.Parse(r, 2));
        foreach (var r in ReadTsv(Path.Combine(export, "jumptables.tsv")))
        {
            uint table = Hex(r[0]), count = uint.Parse(r[1]), jump = Hex(r[4]);
            if (!ByName.ContainsKey(r[3]))
                continue;    // BIOS ROM
            int overlay = GetBlock(table)?.Overlay ?? -1;
            JumpTables[jump] = ReadWords(table, count, overlay);
            TableRanges.Add((overlay < 0 ? table : table - Overlays[overlay].Delta, count * 4, overlay));
        }
        if (Patch != null)
            SetClobbers();
        // enpatch.tsv table rows: table address, the jr that uses it, word count.
        foreach (var r in patchRows.Where(r => r[0] == "table"))
        {
            uint table = Hex(r[1]), count = uint.Parse(r[3]);
            JumpTables[Hex(r[2])] = ReadWords(table, count, -1);
            TableRanges.Add((table, count * 4, -1));
        }
    }

    /// Runs a straight-line install function of the patch (constants into registers, stores) from start to its
    /// return or to end, and writes each store that lands in an EXE function body into the EXE image, as the PS1 has
    /// it once the function ran. Calls are skipped; stores elsewhere are data the translated function writes at run
    /// time. Branches on constants are taken as the PS1 takes them.
    void ApplyInstall(uint start, uint end, List<(uint Start, uint End)> textFunctions)
    {
        var regs = new uint[32];
        for (uint pc = start; pc < end; pc += 4)
        {
            uint w = ReadPatchWord(pc), op = w >> 26;
            switch (op)
            {
                case 4 or 5:    // beq, bne: the delay slot, then the target or the next word
                {
                    bool equal = regs[w >> 21 & 31] == regs[w >> 16 & 31];
                    Step(pc + 4);
                    pc = equal == (op == 4) ? pc + 4 + ((uint)(short)w << 2) - 4 : pc + 4;
                    continue;
                }
                case 0 when (w & 63) == 8:    // jr ra: the delay slot, then done
                    if ((w >> 21 & 31) != 31)
                        throw new InvalidOperationException($"{nameof(ApplyInstall)}: jr at {pc:X8}");
                    Step(pc + 4);
                    return;
                case 2:    // j: a tail call after the delay slot
                    Step(pc + 4);
                    return;
                case 3:    // jal: the delay slot runs, the call is skipped
                    Step(pc + 4);
                    pc += 4;
                    continue;
            }
            Step(pc);
        }

        void Step(uint pc)
        {
            uint w = ReadPatchWord(pc), op = w >> 26, rs = w >> 21 & 31, rt = w >> 16 & 31, rd = w >> 11 & 31;
            uint imm = (uint)(short)w;
            switch (op)
            {
                case 0:
                    regs[rd] = (w & 63) switch
                    {
                        0 => regs[rt] << (int)(w >> 6 & 31),
                        2 => regs[rt] >> (int)(w >> 6 & 31),
                        0x21 => regs[rs] + regs[rt],
                        0x24 => regs[rs] & regs[rt],
                        0x25 => regs[rs] | regs[rt],
                        _ => throw new InvalidOperationException($"{nameof(ApplyInstall)}: {w:X8} at {pc:X8}"),
                    };
                    break;
                case 9: regs[rt] = regs[rs] + imm; break;
                case 12: regs[rt] = regs[rs] & (w & 0xFFFF); break;
                case 13: regs[rt] = regs[rs] | (w & 0xFFFF); break;
                case 15: regs[rt] = w << 16; break;
                case 40 or 41 or 43:
                {
                    uint address = regs[rs] + imm;
                    int size = op == 40 ? 1 : op == 41 ? 2 : 4;
                    if (!textFunctions.Any(f => address >= f.Start && address < f.End))
                        break;
                    var at = Exe.AsSpan((int)(address - ExeStart + ExeHeader), size);
                    for (int k = 0; k < size; k++)
                        at[k] = (byte)(regs[rt] >> (8 * k));
                    break;
                }
                case 35:    // lw: the ra restore
                    break;
                default:
                    throw new InvalidOperationException($"{nameof(ApplyInstall)}: {w:X8} at {pc:X8}");
            }
            regs[0] = 0;
        }
    }

    /// Clobbers of every function: the registers its instructions write, with those of its callees, to a fixed
    /// point. A call or jump to no known function start, or through a register, may change every caller-saved one.
    void SetClobbers()
    {
        var own = new Dictionary<Function, (ulong Writes, List<Function> Callees)>();
        foreach (var f in Functions)
        {
            ulong writes = 0;
            var callees = new List<Function>();
            for (uint k = 0; k < f.Words.Length; k++)
            {
                uint pc = f.GameStart + 4 * k, w = f.Words[k], op = w >> 26, rs = w >> 21 & 31, rt = w >> 16 & 31, rd = w >> 11 & 31, fn = w & 63;
                writes |= op switch
                {
                    0 when fn is >= 0x18 and <= 0x1B or 0x11 or 0x13 => 3UL << 32,
                    0 when fn is 8 or 12 or 13 => 0,
                    0 when fn == 9 => Translator.CallerSaved,
                    0 => 1UL << (int)rd,
                    1 when rt is 0x10 or 0x11 => 1UL << 31,
                    >= 8 and <= 15 or >= 32 and <= 38 => 1UL << (int)rt,
                    18 when rs is 0 or 2 => 1UL << (int)rt,
                    _ => 0,
                };
                if (op is 2 or 3)
                {
                    uint target = ToIdb((pc + 4 & 0xF0000000) | (w & 0x3FFFFFF) << 2, f.View);
                    if (target >= f.Start && target < f.End)
                        continue;
                    if (ByStart.TryGetValue(target, out var c))
                        callees.Add(c);
                    else
                        writes |= Translator.CallerSaved;
                    if (op == 3)
                        writes |= 1UL << 31;
                }
            }
            own[f] = (writes & Translator.CallerSaved, callees);
            f.Clobbers = own[f].Writes;
        }
        for (bool changed = true; changed;)
        {
            changed = false;
            foreach (var f in Functions)
            {
                ulong c = own[f].Callees.Aggregate(f.Clobbers, (m, g) => m | g.Clobbers);
                changed |= c != f.Clobbers;
                f.Clobbers = c;
            }
        }
    }

    uint ReadPatchWord(uint address) => BinaryPrimitives.ReadUInt32LittleEndian(Patch!.AsSpan((int)(address - PatchStart)));

    // IDB names C gives a meaning of its own.
    /// Game function names the host also defines (libc, libm, libstdc++, libgcc, SDL3 exports, measured with nm -D;
    /// main): their linker symbol is `game.<name>`, so neither side calls the other's.
    public static readonly HashSet<string> HostNames = ["EnterCriticalSection", "bzero", "close", "longjmp", "lseek", "main", "memchr", "memcmp", "memcpy",
        "memmove", "memset", "open", "printf", "putchar", "puts", "rand", "read", "setjmp", "sprintf", "srand", "strcat",
        "strcmp", "strcpy", "strlen", "strncat", "strncmp", "strncpy", "write"];

    /// C identifiers of IDB names C itself reserves; the linker symbol stays `game.<name>`.
    static readonly Dictionary<string, string> CNames = new(StringComparer.Ordinal) { ["main"] = "game_main" };

    public static string GetCName(string name) => CNames.GetValueOrDefault(name, name);

    /// The asm label of the C identifier `cname`, empty unless its IDB name is one the host also defines.
    public static string GetSymbol(string cname)
    {
        string name = CNames.FirstOrDefault(kv => kv.Value == cname).Key ?? cname;
        return HostNames.Contains(name) ? $" SMT_GAME_SYMBOL({name})" : "";
    }

    uint[] ReadWords(uint start, uint count, int overlay)
    {
        var words = new uint[count];
        for (uint i = 0; i < count; i++)
        {
            uint a = start + 4 * i;
            words[i] = overlay < 0 && Patch != null && a - PatchStart < Patch.Length ? ReadPatchWord(a)
                : overlay < 0
                ? BinaryPrimitives.ReadUInt32LittleEndian(Exe.AsSpan((int)(a - ExeStart + ExeHeader)))
                : BinaryPrimitives.ReadUInt32LittleEndian(OverlayFiles[overlay].AsSpan((int)(a - Overlays[overlay].Start)));
        }
        return words;
    }

    public Block? GetBlock(uint idb) => Blocks.FirstOrDefault(b => idb - b.Start < b.Size);

    /// The IDB address of a game address seen from code of the given overlay (-1: the EXE). Overlay code reaches its
    /// own items in the window; the window past its segment stays the window block.
    public uint ToIdb(uint address, int overlay)
    {
        if (overlay >= 0 && address >= WindowStart && address < WindowEnd)
        {
            var (start, end, delta) = Overlays[overlay];
            if (address + delta < end)
                return address + delta;
        }
        return address;
    }

    /// A window name ovlX stands for the overlay item X: X or x in an overlay segment.
    public (string Name, bool IsFunction)? ResolveWindowName(string name, uint address)
    {
        if (address < WindowStart || address >= WindowEnd || !name.StartsWith("ovl") || name.Length < 4)
            return null;
        string item = name[3..];
        foreach (var candidate in new[] { item, char.ToLowerInvariant(item[0]) + item[1..] })
            if (names.TryGetValue(candidate, out var n) && n.Segment.StartsWith("data000"))
                return (candidate, n.Kind == "F");
        return null;
    }

    /// EXE code's reference into the window: the ovlX name holding it, bound to X, plus the offset. An address past
    /// X's end is not X (bound, a data address became a host code address).
    (string Name, bool IsFunction, uint Offset)? BindWindow(uint address)
    {
        var holder = names.Where(n => n.Value.Address <= address && n.Value.Segment == "ovl_window")
            .OrderByDescending(n => n.Value.Address).FirstOrDefault();
        if (holder.Key == null || ResolveWindowName(holder.Key, holder.Value.Address) is not { } bound)
            return null;
        uint offset = address - holder.Value.Address;
        if (offset >= Math.Max(names[bound.Name].Size, 1))
            return null;
        return (bound.Name, bound.IsFunction, offset);
    }

    /// The host symbol and offset of game data at a game address, seen from code of the overlay; null outside the
    /// blocks (kernel area, io, BIOS). Unnamed: no IDB name covers the address, so the block symbol is used.
    public (string Symbol, uint Offset, bool Function, bool Unnamed, Block? Block)? ResolveData(uint address, int overlay)
    {
        if (overlay < 0 && address >= WindowStart && address < WindowEnd && BindWindow(address) is { } bound)
            return (bound.Name, bound.Offset, bound.IsFunction, false, bound.IsFunction ? null
                : GetBlock(names[bound.Name].Address));
        uint idb = ToIdb(address, overlay);
        if (GetBlock(idb) is not { } block)
            return null;
        var label = FindLabel(idb, block);
        if (label != null)
            return (label.Name, idb - label.Address, false, false, block);
        // The English patch has no labels: its block symbol names its data.
        return (block.Symbol, idb - block.Start, false, block.Name != "enpatch", block);
    }

    /// The scalar field of `size` bytes at a game address inside a named, typed item.
    public Field? GetGlobalField(uint address, int overlay, uint size)
    {
        if (ResolveData(address, overlay) is not { Function: false, Unnamed: false } d
            || !nameTypes.TryGetValue(d.Symbol, out var type) || !names.TryGetValue(d.Symbol, out var item))
            return null;
        return Layouts.FindInObject(type, item.Size, d.Offset, size);
    }

    /// As ResolveData, but a function start gives the function (a code pointer).
    public (string Symbol, uint Offset, bool Function, bool Unnamed, Block? Block)? ResolveValue(uint address, int overlay)
    {
        if (overlay < 0 && address >= WindowStart && address < WindowEnd && BindWindow(address) is { } bound && bound.IsFunction)
            return (bound.Name, bound.Offset, true, false, null);
        if (ByStart.TryGetValue(ToIdb(address, overlay), out var f))
            return (f.Name, 0, true, false, null);
        return ResolveData(address, overlay);
    }

    Label? FindLabel(uint idb, Block block)
    {
        int low = 0, high = labelsByAddress.Count - 1, found = -1;
        while (low <= high)
        {
            int mid = (low + high) / 2;
            if (labelsByAddress[mid].Address <= idb)
                (found, low) = (mid, mid + 1);
            else
                high = mid - 1;
        }
        if (found < 0)
            return null;
        var l = labelsByAddress[found];
        return l.Block == block && idb - l.Address < Math.Max(l.Size, 1) ? l : null;
    }

    public static uint Hex(string text) => Convert.ToUInt32(text, 16);

    public static List<string[]> ReadTsv(string path) =>
        File.ReadLines(path).Skip(1).Select(l => l.TrimEnd('\r')).Where(l => l.Length > 0).Select(l => l.Split('\t')).ToList();
}

class AsmError(uint pc, string message) : Exception($"{pc:X8}: {message}");

/// Constant tracking for address operands: a register holds a known constant, or a known constant plus an unknown
/// part (an index added to a `lui` base), or nothing known.
enum ValKind : byte { Unknown, Const, Plus }

/// Ptr: the struct an unknown value points to, from the IDB types (prototypes, globals, fields).
readonly record struct Val(ValKind Kind, uint Value, int Offset, bool Exact, string? Ptr = null)
{
    public static readonly Val Unknown = new(ValKind.Unknown, 0, 0, false);
    public static Val Const(uint v) => new(ValKind.Const, v, 0, true);
    public static Val Merge(Val a, Val b)
    {
        if (a == b)
            return a;
        if (a.Kind == ValKind.Plus && b.Kind == ValKind.Plus && a.Value == b.Value)
            return new Val(ValKind.Plus, a.Value, 0, false);
        return Unknown;
    }
}

/// Register state at an instruction: registers set on every path (Def) and on some path (May), bits 0-31, hi, lo,
/// and the constants.
sealed class State
{
    public ulong Def, May;
    public Val[] Vals = new Val[32];
    /// sp's constant offset from its value at entry, when every path here gives the same one.
    public int? SpOff;
    /// SpOff before a scratchpad stack switch, while the switch lasts.
    public int? SwitchSp;

    public State Clone() => new() { Def = Def, May = May, Vals = (Val[])Vals.Clone(), SpOff = SpOff, SwitchSp = SwitchSp };

    public bool MergeFrom(State o)
    {
        bool changed = false;
        ulong d = Def & o.Def, may = May | o.May;
        if (d != Def || may != May)
            (Def, May, changed) = (d, may, true);
        for (int r = 0; r < 32; r++)
        {
            var m = Val.Merge(Vals[r], o.Vals[r]);
            if (m != Vals[r])
                (Vals[r], changed) = (m, true);
        }
        if (SpOff != o.SpOff && SpOff != null)
            (SpOff, changed) = (null, true);
        if (SwitchSp != o.SwitchSp && SwitchSp != null)
            (SwitchSp, changed) = (null, true);
        return changed;
    }
}

enum Kind { Cond, CondTail, Goto, Call, TailCall, Return, Switch, IndirectCall, IndirectTail }

sealed class Ctl
{
    public Kind Kind;
    public string Cond = "";
    public ulong Use;
    public int Target = -1;
    public Function? Callee;
    /// The prototype a call goes through: the callee's, or for an indirect call the called pointer's type.
    public Proto? Proto;
    public uint Reg;
    public List<(uint Value, int Index)> Cases = [];
}

/// How a translation links: the symbol a direct call goes to, whether that symbol takes the caller's sp, and whether
/// an indirect call through a pointer type passes sp. The sp answers are null while they are being found.
/// Redirects: per call site (caller, IDB address of the call), the function called there instead of the callee, under
/// the callee's prototype. EnglishRedirects (src/enpatch.tsv) take the place of a Redirects row in ENGLISH's translations.
sealed record Linkage(Func<Function, string> CallName, IReadOnlyDictionary<(string Caller, uint Pc), string> Redirects,
    IReadOnlyDictionary<(string Caller, uint Pc), string> EnglishRedirects, Game? English);

/// What one translation gives: the C body, the symbols it references, and facts for the report and tables.
sealed class Translation
{
    public string Code = "";
    public SortedSet<string> Callees = new(StringComparer.Ordinal);
    public SortedSet<string> FuncRefs = new(StringComparer.Ordinal);
    public SortedSet<string> DataRefs = new(StringComparer.Ordinal);
    /// Fields reached by member access: struct, path, offset, size.
    public HashSet<(string Type, string Path, uint Offset, uint Size)> Members = [];
    public int MemberAccesses;
    /// Redirected call sites: the function called, the callee whose prototype it has, the call's IDB address.
    public List<(string Target, Function Callee, uint Pc)> Redirects = [];
    public List<string> Notes = [];
    public bool UsesGte;
    /// A frame address escapes, so the frame is one addressable array (on a stack below 4 GiB); why, for the report.
    public bool FrameArray;
    public string Escape = "";
    /// The body uses its frame at all.
    public bool HasFrame;
    /// Prototype evidence: argument registers read that the prototype does not pass, a declared result some return
    /// leaves unset (the address of the first such return), the parameter registers read before being set.
    public ulong ExtraArgs;
    public uint? UnsetReturn;
    public ulong ReadsParams;
    /// Per call: the callee, the call's address and the argument registers it passes unset.
    public List<(Function Callee, uint Pc, ulong Unset)> UnsetArgs = [];
    /// Per call of a void callee whose result the caller reads: the callee and the address of the read.
    public List<(Function Callee, uint Pc)> VoidResultReads = [];
    /// Registers read where no path or only some paths set them (read as 0 here): the register and the first read.
    public List<(string Reg, uint Pc)> UnsetReads = [];
}

/// One C function per IDB function with its IDB prototype: parameters, stack ones included, and the result as C
/// values. Registers are u32 locals, memory is game memory in smt_data through 32-bit host addresses, the guest stack
/// included; a body that needs the guest sp takes it as a trailing parameter.
sealed class Translator
{
    static readonly string[] Gpr =
    [
        "zero", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7",
        "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra",
    ];
    const ulong Hi = 1UL << 32, Lo = 1UL << 33;
    const int V0 = 2, V1 = 3, A0 = 4, Gp = 28, Sp = 29, Ra = 31;
    // Registers a call may change (o32): at, v0-v1, a0-a3, t0-t9, hi, lo.
    public const ulong CallerSaved = 0x0300FFFEUL | Hi | Lo;
    // Registers that hold a value at entry besides the parameters: zero, s0-s7, gp, sp, fp, ra (callee-saved ones are
    // saved, never input).
    const ulong EntryDef = 1UL | 0x00FF0000UL | (1UL << Gp) | (1UL << Sp) | (1UL << 30) | (1UL << Ra);
    const ulong ArgRegs = 0xF0UL;

    readonly Game game;
    readonly Function fn;
    readonly Proto proto;
    readonly Func<Function, string> callName;
    readonly Linkage link;
    /// The frame (own slots below the entry sp, argument words above it) is one array `frame`, because some frame
    /// address escapes; otherwise each frame word is a u32 local.
    bool frameArray;
    /// Every memory access outside the own frame goes through the runtime's access check (SMT_CHECK_ACCESS builds).
    public static bool CheckAccess;
    string escape = "";
    /// sp's offset from entry at the instruction emitted.
    int? curSpOff;
    readonly SortedSet<int> slotWords = [];
    int frameLow, frameHigh;
    readonly Translation result = new();
    readonly HashSet<string> names = [];
    readonly HashSet<uint> usedLabels = [];
    Ctl?[] ctls = [];
    State?[] states = [];
    int rebases, unnamed;
    ulong multiplyRegs;
    string cname = "";
    /// The English patch's variant of this function, which runs instead while the text language is English.
    string? english;
    /// Runs holding the interrupt mask: the body is a static function that a wrapper calls between mask and unmask.
    bool masked;

    Translator(Game game, Function fn, Linkage link)
    {
        this.game = game;
        this.fn = fn;
        this.link = link;
        callName = link.CallName;
        proto = fn.Proto ?? throw new AsmError(fn.GameStart, "no IDB prototype");
        CheckPassable(proto, fn.GameStart);
        multiplyRegs = GetMultiplyRegs();
    }

    /// The integer entry of a function with a body, for native code and the replay: its prototype applied to argument
    /// words (a0-a3, then the stack words), returning v0. static: only the table names it.
    public static string EmitCallEntry(Function fn, string target, int index)
    {
        var p = fn.Proto ?? throw new InvalidOperationException($"{nameof(EmitCallEntry)}: {fn.Name} has no prototype");
        var first = p.GetFirstWords();
        var args = new List<string>();
        for (int k = 0; k < p.Params.Count; k++)
            args.Add(GetArgument(p.Params[k], first[k], k => $"w[{k}]"));
        if (p.Variadic)
            for (int k = p.ArgumentWords; k < VariadicWords; k++)
                args.Add($"w[{k}]");
        string call = $"{target}({string.Join(", ", args)})";
        string body = p.Return.Class switch
        {
            'v' => $"{call};\n    return 0;",
            'p' => $"return A2C_ADDR({call});",
            _ => $"return (u32){call};",
        };
        return $"static u32 entry{index}(const u32 *w)\n{{\n    {body}\n}}\n";
    }

    /// Argument words a variadic call passes: the PS1 callee reads its varargs from up to this many words.
    public const int VariadicWords = 16;

    /// cname is the body's C symbol; english names the variant the body calls instead while the text is English. The
    /// frame is u32 locals; when a frame address escapes, one addressable array.
    public static Translation Translate(Game game, Function fn, Linkage link, string cname, string? english = null,
        bool masked = false)
    {
        var t = new Translator(game, fn, link) { cname = cname, english = english, masked = masked };
        t.result.Code = t.Emit();
        if (t.escape == "")
            return t.result;
        var u = new Translator(game, fn, link) { cname = cname, english = english, masked = masked, frameArray = true };
        u.result.Code = u.Emit();
        u.result.FrameArray = true;
        u.result.Escape = t.escape;
        return u.result;
    }

    /// Some instruction besides the restore from the frame writes ra (the English patch uses it as a temporary), so
    /// ra is a local like the other registers, 0 at entry as a saved return address reads.
    bool IsRaValue => raValue ??= fn.Words.Any(w => DefReg(w) == Ra && !(w >> 26 == 35 && (w >> 21 & 31) == Sp));
    bool? raValue;

    int N => fn.Words.Length;
    uint IdbPc(int i) => fn.Start + (uint)i * 4;
    uint GamePc(int i) => fn.GameStart + (uint)i * 4;

    // ---------------------------------------------------------------- operands

    string R(uint r)
    {
        if (r == 0)
            return "0";
        if (r == Ra && !IsRaValue)
            return "0u";    // no return address: a saved ra is a 0 word
        names.Add(Gpr[r]);
        return Gpr[r];
    }

    string S(uint r) => r == 0 ? "0" : $"(s32){R(r)}";
    static string Hex(uint v) => v < 10 ? v.ToString() : $"0x{v:X}u";
    static ulong G(uint r) => r == 0 ? 0 : 1UL << (int)r;

    /// Registers the function multiplies or divides by: an unnamed address constant in one is a magic number.
    ulong GetMultiplyRegs()
    {
        ulong regs = 0;
        foreach (uint w in fn.Words)
            if (w >> 26 == 0 && (w & 63) is >= 24 and <= 27)
                regs |= G(w >> 21 & 31) | G(w >> 16 & 31);
        return regs;
    }

    /// The C expression of a constant: a host address when it names game data or a function, else the number.
    string Constant(uint v, bool data = false, bool multiplier = false)
    {
        var r = data ? game.ResolveData(v, fn.View) : game.ResolveValue(v, fn.View);
        if (r is not { } s || (multiplier && s.Unnamed))
            return Hex(v);
        if (s.Unnamed)
            unnamed++;
        string symbol = s.Symbol;
        if (s.Function)
            result.FuncRefs.Add(symbol);    // the IDB name is the symbol of the function's address (Commands.Translate)
        else
            result.DataRefs.Add(s.Symbol);
        string a = $"A2C_ADDR({symbol})";
        return s.Offset == 0 ? a : $"({a} + 0x{s.Offset:X}u)";
    }

    bool IsAddress(uint v) => game.ResolveValue(v, fn.View) != null || (v >= 0x80000000 && v < 0x80200000);

    // ---------------------------------------------------------------- decode

    static bool IsControl(uint w)
    {
        uint op = w >> 26;
        return op switch
        {
            0 => (w & 63) is 8 or 9,
            1 => true,
            2 or 3 or 4 or 5 or 6 or 7 => true,
            _ => false,
        };
    }

    static bool IsLoad(uint w) => (w >> 26) is >= 32 and <= 38 || (w >> 26 == 18 && (w >> 21 & 31) is 0 or 2);

    /// Registers an instruction that is no jump or branch reads and writes; throws for what is not translated.
    static (ulong Use, ulong Def) GetUseDef(uint w, uint pc)
    {
        uint op = w >> 26, rs = w >> 21 & 31, rt = w >> 16 & 31, rd = w >> 11 & 31;
        switch (op)
        {
            case 0:
                switch (w & 63)
                {
                    case 0 or 2 or 3: return (G(rt), G(rd));
                    case 4 or 6 or 7: return (G(rs) | G(rt), G(rd));
                    case 12: throw new AsmError(pc, "syscall");
                    case 13: return (0, 0);
                    case 16: return (Hi, G(rd));
                    case 17: return (G(rs), Hi);
                    case 18: return (Lo, G(rd));
                    case 19: return (G(rs), Lo);
                    case >= 24 and <= 27: return (G(rs) | G(rt), Hi | Lo);
                    case >= 32 and <= 39 or 42 or 43: return (G(rs) | G(rt), G(rd));
                }
                break;
            case >= 8 and <= 14: return (G(rs), G(rt));
            case 15: return (0, G(rt));
            case 16: throw new AsmError(pc, $"cop0 instruction {w:X8}");
            case 18:
                if ((rs & 0x10) != 0) return (0, 0);
                switch (rs)
                {
                    case 0 or 2: return (0, G(rt));
                    case 4 or 6: return (G(rt), 0);
                }
                break;
            case 34 or 38: return (G(rs) | G(rt), G(rt));
            case >= 32 and <= 37: return (G(rs), G(rt));
            case 40 or 41 or 42 or 43 or 46: return (G(rs) | G(rt), 0);
            case 50 or 58: return (G(rs), 0);
        }
        throw new AsmError(pc, $"unsupported instruction {w:X8}");
    }

    readonly HashSet<int> pairedLoads = [];

    (ulong Use, ulong Def) UseDef(int i)
    {
        var (use, def) = GetUseDef(fn.Words[i], GamePc(i));
        return pairedLoads.Contains(i) ? (use & ~def, def) : (use, def);
    }

    // lwl and lwr of the same word into one register: together they set all of it. The pair may be interleaved with
    // other instructions of the same block that leave the register and the base alone.
    void PairLoads()
    {
        for (int i = 0; i < N; i++)
        {
            uint a = fn.Words[i], opa = a >> 26;
            if (opa is not (34 or 38) || (i > 0 && ctls[i - 1] != null))
                continue;
            uint rt = a >> 16 & 31, rs = a >> 21 & 31;
            if (rt == rs)
                continue;
            for (int k = i + 1; k < N; k++)
            {
                if (ctls[k] != null || usedLabels.Contains(IdbPc(k)))
                    break;
                uint b = fn.Words[k];
                if (b >> 26 == 34 + 38 - opa && (b >> 16 & 31) == rt && (b >> 21 & 31) == rs &&
                    (opa == 34 ? (short)a - (short)b : (short)b - (short)a) == 3)
                {
                    pairedLoads.Add(i);
                    pairedLoads.Add(k);
                    break;
                }
                var (use, def) = GetUseDef(b, GamePc(k));
                if (((use | def) & G(rt)) != 0 || (def & G(rs)) != 0)
                    break;
            }
        }
    }

    int Internal(uint pc, uint idbTarget)
    {
        if (idbTarget < fn.Start || idbTarget >= fn.End || (idbTarget & 3) != 0)
            throw new AsmError(pc, $"branch target {idbTarget:X8} outside the function");
        usedLabels.Add(idbTarget);
        return (int)((idbTarget - fn.Start) / 4);
    }

    // A branch to the start of another IDB function (GsTMDfastG4L to GsTMDfastG4L_ret) leaves this one: a tail call.
    bool IsOtherFunction(uint idbTarget) => (idbTarget < fn.Start || idbTarget >= fn.End) && game.ByStart.ContainsKey(idbTarget);

    Function GetCallee(uint pc, uint gameTarget)
    {
        if (fn.View < 0 && gameTarget >= Game.WindowStart && gameTarget < Game.WindowEnd)
        {
            if (game.ResolveValue(gameTarget, -1) is { Function: true, Offset: 0 } bound && game.ByName.TryGetValue(bound.Symbol, out var b))
            {
                result.Callees.Add(b.Name);
                return b;
            }
            throw new AsmError(pc, $"call into the window at {gameTarget:X8} that no ovlX name binds");
        }
        uint idb = game.ToIdb(gameTarget, fn.View);
        if (!game.ByStart.TryGetValue(idb, out var f))
        {
            // A target past only nops of a function (sndEnd into SsSepPlay+8) runs the same code as its start.
            f = game.Functions.FirstOrDefault(g => idb > g.Start && idb < g.End);
            if (f == null || f.Words.Take((int)(idb - f.Start) / 4).Any(x => x != 0))
                throw new AsmError(pc, $"call target {gameTarget:X8} is no function start");
            result.Notes.Add($"calls {f.Name}+0x{idb - f.Start:X} past its nops at {pc:X8}");
        }
        result.Callees.Add(f.Name);
        return f;
    }

    /// The type of the pointer an indirect call goes through, from the IDB; an untyped pointer is rejected.
    Proto GetSiteProto(int i)
    {
        if (!game.IndirectCalls.TryGetValue(IdbPc(i), out var site) || site.Proto == null)
            throw new AsmError(GamePc(i), "indirect call the IDB gives no type");
        if (site.Source != "typed")
            throw new AsmError(GamePc(i), $"indirect call through an untyped pointer (Hex-Rays casts it to {site.Proto.PointerType})");
        CheckPassable(site.Proto, GamePc(i));
        return site.Proto;
    }

    static void CheckPassable(Proto p, uint pc)
    {
        if (p.Params.Any(t => t.Class is not ('i' or 'p' or 's')) || p.Return.Class is not ('v' or 'i' or 'p'))
            throw new AsmError(pc, $"prototype {p.Declare("f")} has a type asm2c does not pass");
    }

    Ctl DecodeControl(int i)
    {
        var c = DecodeTransfer(i);
        if (c.Callee != null)
        {
            c.Proto = c.Callee.Proto ?? throw new AsmError(GamePc(i), $"callee {c.Callee.Name} has no IDB prototype");
            CheckPassable(c.Proto, GamePc(i));
        }
        return c;
    }

    Ctl DecodeTransfer(int i)
    {
        uint w = fn.Words[i], pc = GamePc(i), op = w >> 26, rs = w >> 21 & 31, rt = w >> 16 & 31;
        uint idbTarget = (uint)(IdbPc(i) + 4 + ((short)w << 2));
        if (op == 0)
        {
            if ((w & 63) == 9)
            {
                if ((w >> 11 & 31) != Ra)
                    throw new AsmError(pc, $"jalr with link register ${Gpr[w >> 11 & 31]}");
                return new Ctl { Kind = Kind.IndirectCall, Use = G(rs), Reg = rs, Proto = GetSiteProto(i) };
            }
            if (rs == Ra)
                return new Ctl { Kind = Kind.Return, Use = G(Ra) };
            if (game.JumpTables.TryGetValue(IdbPc(i), out var table))
            {
                var c = new Ctl { Kind = Kind.Switch, Use = G(rs), Reg = rs };
                foreach (uint v in table.Distinct())
                    c.Cases.Add((v, Internal(pc, game.ToIdb(v, fn.View))));
                return c;
            }
            return new Ctl { Kind = Kind.IndirectTail, Use = G(rs), Reg = rs, Proto = GetSiteProto(i) };
        }
        if (op is 2 or 3)
        {
            uint target = (pc + 4 & 0xF0000000) | (w & 0x3FFFFFF) << 2;
            uint idb = game.ToIdb(target, fn.View);
            if (op == 3)
                return new Ctl { Kind = Kind.Call, Callee = GetCallee(pc, target) };
            if (idb >= fn.Start && idb < fn.End)
                return new Ctl { Kind = Kind.Goto, Target = Internal(pc, idb) };
            return new Ctl { Kind = Kind.TailCall, Callee = GetCallee(pc, target) };
        }
        string cond;
        ulong use;
        switch (op)
        {
            case 1:
                if (rt is not (0 or 1))
                    throw new AsmError(pc, $"branch and link {w:X8}");
                cond = rt == 0 ? $"{S(rs)} < 0" : $"{S(rs)} >= 0";
                use = G(rs);
                break;
            case 4:
                if (rs == rt && IsOtherFunction(idbTarget))
                    return new Ctl { Kind = Kind.TailCall, Callee = GetCallee(pc, idbTarget + fn.GameStart - fn.Start) };
                if (rs == rt)
                    return new Ctl { Kind = Kind.Goto, Target = Internal(pc, idbTarget) };
                cond = $"{R(rs)} == {R(rt)}";
                use = G(rs) | G(rt);
                break;
            case 5:
                cond = $"{R(rs)} != {R(rt)}";
                use = G(rs) | G(rt);
                break;
            default:
                if (rt != 0)
                    throw new AsmError(pc, $"blez/bgtz with rt != 0 ({w:X8})");
                cond = op == 6 ? $"{S(rs)} <= 0" : $"{S(rs)} > 0";
                use = G(rs);
                break;
        }
        if (IsOtherFunction(idbTarget))
            return new Ctl { Kind = Kind.CondTail, Cond = cond, Use = use, Callee = GetCallee(pc, idbTarget + fn.GameStart - fn.Start) };
        return new Ctl { Kind = Kind.Cond, Cond = cond, Use = use, Target = Internal(pc, idbTarget) };
    }

    // ---------------------------------------------------------------- dataflow

    /// The constant an instruction leaves in its destination, from the constants before it.
    void Transfer(uint w, Val[] v)
    {
        uint op = w >> 26, rs = w >> 21 & 31, rt = w >> 16 & 31, rd = w >> 11 & 31;
        uint imm = w & 0xFFFF;
        Val a = rs == 0 ? Val.Const(0) : v[rs], b = rt == 0 ? Val.Const(0) : v[rt];
        Val result = Val.Unknown;
        uint dest;
        switch (op)
        {
            case 15:
                dest = rt;
                result = Val.Const(imm << 16);
                break;
            case 9:
                dest = rt;
                if (a.Kind == ValKind.Const)
                    result = Val.Const(a.Value + (uint)(short)imm);
                else if (a.Kind == ValKind.Plus)
                    result = a with { Offset = a.Offset + (short)imm };
                else if (imm == 0)
                    result = a;
                break;
            case 13:
                dest = rt;
                if (a.Kind == ValKind.Const)
                    result = Val.Const(a.Value | imm);
                break;
            case 0 when (w & 63) is 33 or 37 or 35:
                dest = rd;
                uint f = w & 63;
                if (a.Kind == ValKind.Const && b.Kind == ValKind.Const)
                    result = Val.Const(f == 33 ? a.Value + b.Value : f == 37 ? a.Value | b.Value : a.Value - b.Value);
                else if (f == 35)
                    result = b.Kind == ValKind.Const && b.Value == 0 ? a : Val.Unknown;
                else if (b.Kind == ValKind.Const && b.Value == 0)
                    result = a;
                else if (a.Kind == ValKind.Const && a.Value == 0)
                    result = b;
                else if (f == 33)
                {
                    // An index added to a base address: the base is kept to place a later displacement.
                    var (c, other) = a.Kind is ValKind.Const or ValKind.Plus ? (a, b) : (b, a);
                    if (other.Kind == ValKind.Unknown && c.Kind == ValKind.Const && c.Value >= 0x1F800000)
                        result = new Val(ValKind.Plus, c.Value, 0, true);
                    else if (other.Kind == ValKind.Unknown && c.Kind == ValKind.Plus)
                        result = c;
                }
                break;
            case 35:
                dest = rt;
                if (GetField(w, v)?.Pointee is { } pointee)
                    result = Val.Unknown with { Ptr = pointee };
                break;
            default:
                dest = DefReg(w);
                break;
        }
        if (dest != 0)
            v[dest] = result;
    }

    static uint DefReg(uint w)
    {
        uint op = w >> 26;
        if (op == 0)
            return (w & 63) is 0 or 2 or 3 or 4 or 6 or 7 or 16 or 18 or (>= 32 and <= 43) ? w >> 11 & 31 : 0;
        if (op is >= 8 and <= 15 or >= 32 and <= 38)
            return w >> 16 & 31;
        if (op == 18 && (w >> 21 & 31) is 0 or 2)
            return w >> 16 & 31;
        return 0;
    }

    State Apply(State s, int i, bool check)
    {
        uint w = fn.Words[i], rs = w >> 21 & 31;
        var (use, def) = UseDef(i);
        if (check)
            CheckUse(use, s, GamePc(i));
        var n = s.Clone();
        n.Def |= def;
        n.May |= def;
        Transfer(w, n.Vals);
        if ((def & G(Gp)) != 0)
            throw new AsmError(GamePc(i), "writes gp");
        if ((def & G(Sp)) != 0)
            SetSp(s, n, w);
        return n;
    }

    /// The scratchpad word the stack switch sites save sp in (`spadSavedSp`).
    const uint SavedSpWord = 0x1F8003FC;

    /// sp's offset after an instruction that writes sp: an adjustment, a switch to the scratchpad (sp set to an address
    /// below spadSavedSp; the switched frame is placed below the current sp) or the load that ends it.
    static void SetSp(State s, State n, uint w)
    {
        uint op = w >> 26, rs = w >> 21 & 31;
        if (op == 9 && rs == Sp)
            n.SpOff = s.SpOff + (short)(w & 0xFFFF);
        else if (op == 35 && s.SwitchSp != null)
            (n.SpOff, n.SwitchSp) = (s.SwitchSp, null);
        else if (IsSwitchValue(n.Vals[Sp]) && s.SpOff != null && s.SwitchSp == null)
            (n.SpOff, n.SwitchSp) = (s.SpOff + (int)(n.Vals[Sp].Value - SavedSpWord), s.SpOff);
        else
            n.SpOff = null;
        n.Vals[Sp] = Val.Unknown;
    }

    static bool IsSwitchValue(Val v) => v.Kind == ValKind.Const && v.Value >= 0x1F800000 && v.Value <= SavedSpWord;

    /// sw sp, 0(rX) with rX at spadSavedSp: the switch saving sp, which the translation drops.
    static bool IsSwitchSave(uint w, Val[] v) => w >> 26 == 43 && (w >> 16 & 31) == Sp
        && v[w >> 21 & 31] is { Kind: ValKind.Const } b && b.Value + (uint)(short)(w & 0xFFFF) == SavedSpWord;

    /// A register no path sets is a true input the signature lacks: rejected in library code (RCaddPolyF3 takes t0).
    /// Game code reads one only on paths for impossible values (dngGetTurnToTarget's switch default), and one that some
    /// path leaves unset reads 0 here where the PS1 reads the caller's value: a note, and the vectors judge.
    void CheckUse(ulong use, State s, uint pc)
    {
        bool library = fn.Start >= Game.PsyqStart && fn.Start < Game.PsyqEnd;
        if ((use & ~s.May) is var none and not 0 && library)
            throw new AsmError(pc, $"reads {RegName(none)} before it is set ({fn.Words[(pc - fn.GameStart) / 4]:X8})");
        result.ExtraArgs |= use & ~s.May & ArgRegs;
        if ((use & ~s.May) is var never and not 0 && unsetReads.Add(RegName(never)))
        {
            result.Notes.Add($"reads {RegName(never)} that no path sets at {pc:X8}");
            result.UnsetReads.Add((RegName(never), pc));
        }
        if ((use & ~s.Def) is var some and not 0 && unsetReads.Add(RegName(some)))
        {
            result.Notes.Add($"reads {RegName(some)} unset on some path at {pc:X8}");
            result.UnsetReads.Add((RegName(some), pc));
        }
    }

    readonly HashSet<string> unsetReads = [];

    static string RegName(ulong m)
    {
        int b = System.Numerics.BitOperations.TrailingZeroCount(m);
        return b < 32 ? "$" + Gpr[b] : b == 32 ? "hi" : "lo";
    }

    State AfterCall(State s, Ctl c) => AfterCall(s, c.Proto!, c.Callee?.Clobbers ?? CallerSaved);

    State AfterCall(State s, Proto p, ulong clobbers = CallerSaved)
    {
        var n = s.Clone();
        n.Def &= ~clobbers;
        if (p.ReturnsValue)
        {
            n.Def |= G(V0);
            n.May |= G(V0);
        }
        for (int r = 1; r < 32; r++)
            if ((clobbers & (1UL << r)) != 0)
                n.Vals[r] = Val.Unknown;
        if (p.Return.Class == 'p' && game.Layouts.GetPointee(p.Return.Spelling) is { } pointee)
            n.Vals[V0] = Val.Unknown with { Ptr = pointee };
        return n;
    }

    // Code that runs past the end falls into the next IDB function (RCpolyF3 into RCpolyF3A, GsTMDfastG4L into
    // GsTMDfastG4L_ret): a tail call to it. Without one there it is rejected.
    Function? fallInto;
    bool fallsThrough;

    bool IsInside(int j, int i, State s, List<(int Return, State State)>? returns)
    {
        if (j < N)
            return true;
        if (fallInto == null)
            throw new AsmError(GamePc(i), "runs past the end of the function");
        fallsThrough = true;
        returns?.Add((i, AfterCall(s, fallInto.Proto!)));
        return false;
    }

    /// Successor states of instruction i (a jump or branch with its delay slot, or one instruction).
    IEnumerable<(int Index, State State)> Step(int i, State s, bool check, List<(int Return, State State)>? returns = null)
    {
        if (ctls[i] is not Ctl c)
        {
            var next = Apply(s, i, check);
            if (IsInside(i + 1, i, next, returns))
                yield return (i + 1, next);
            yield break;
        }
        if (check)
            CheckUse(c.Use, s, GamePc(i));
        var after = Apply(s, i + 1, check);
        switch (c.Kind)
        {
            case Kind.Cond:
                yield return (c.Target, after);
                if (IsInside(i + 2, i, after, returns))
                    yield return (i + 2, after);
                break;
            case Kind.CondTail:
                if (check)
                    CheckArgs(c, after, i);
                returns?.Add((i, AfterCall(after, c)));
                if (IsInside(i + 2, i, after, returns))
                    yield return (i + 2, after);
                break;
            case Kind.Goto:
                yield return (c.Target, after);
                break;
            case Kind.Switch:
                foreach (var (_, index) in c.Cases)
                    yield return (index, after);
                break;
            case Kind.Call or Kind.IndirectCall:
                if (check)
                    CheckArgs(c, after, i);
                var called = AfterCall(after, c);
                if (IsInside(i + 2, i, called, returns))
                    yield return (i + 2, called);
                break;
            case Kind.TailCall or Kind.IndirectTail:
                if (check)
                    CheckArgs(c, after, i);
                returns?.Add((i, AfterCall(after, c)));
                break;
            case Kind.Return:
                returns?.Add((i, after));
                break;
        }
    }

    /// Argument registers of the call's prototype that no path sets before it: evidence for the callee's prototype.
    void CheckArgs(Ctl c, State s, int i)
    {
        ulong regs = ArgRegs & ((1UL << (A0 + Math.Min(c.Proto!.ArgumentWords, 4))) - 1);
        if ((regs & ~s.May) is var unset and not 0 && c.Callee != null)
            result.UnsetArgs.Add((c.Callee, GamePc(i), unset));
    }

    /// The argument registers a prototype passes values in.
    static ulong ArgumentRegs(Proto p)
    {
        int words = Math.Min(p.Variadic ? 4 : p.ArgumentWords, 4);
        return ArgRegs & ((1UL << (A0 + words)) - 1);
    }

    void Flow(State entry)
    {
        states = new State?[N];
        states[0] = entry;
        var work = new Stack<int>();
        work.Push(0);
        while (work.Count > 0)
        {
            int i = work.Pop();
            foreach (var (j, s) in Step(i, states[i]!, false))
            {
                if (states[j] == null)
                {
                    states[j] = s.Clone();
                    work.Push(j);
                }
                else if (states[j]!.MergeFrom(s))
                    work.Push(j);
            }
        }
    }

    void CheckLoadDelays()
    {
        // R3000 loads land one instruction late; the survey found no instruction reading a load's register in its
        // delay slot, so loads take effect at once and a function with such a read is rejected.
        for (int i = 0; i < N; i++)
        {
            uint w = fn.Words[i];
            if (!IsLoad(w))
                continue;
            uint rt = w >> 16 & 31;
            if (rt == 0)
                continue;
            var next = new List<int>();
            if (i > 0 && ctls[i - 1] is Ctl c)
            {
                if (c.Target >= 0) next.Add(c.Target);
                if (c.Kind is Kind.Cond or Kind.CondTail || c.Kind is Kind.Call or Kind.IndirectCall) next.Add(i + 1);
                foreach (var (_, index) in c.Cases) next.Add(index);
            }
            else
                next.Add(i + 1);
            foreach (int j in next)
            {
                if (j >= N || states[i] == null)
                    continue;
                uint u = fn.Words[j];
                ulong use;
                if (ctls[j] is Ctl cj)
                    use = cj.Use;
                else
                    use = UseDef(j).Use;
                // lwl/lwr of one register merge with the pending load.
                bool merge = (w >> 26) is 34 or 38 && (u >> 26) is 34 or 38 && (u >> 16 & 31) == rt;
                if ((use & G(rt)) != 0 && !merge && (w >> 26) != 18)
                    throw new AsmError(GamePc(i), $"load delay hazard: {Gpr[rt]} read at {GamePc(j):X8}");
            }
        }
    }

    // ---------------------------------------------------------------- output

    static string Load(uint op) => op switch
    {
        32 => "s8", 33 => "s16", 35 => "u32", 36 => "u8", 37 => "u16", _ => "u32",
    };

    /// The host address of a memory operand imm(rs) as a base and a displacement, from the constants before it.
    (string Base, int Disp) Address(int i, Val[] v)
    {
        uint w = fn.Words[i], pc = GamePc(i), rs = w >> 21 & 31;
        int d = (short)(w & 0xFFFF);
        var a = v[rs];
        if (rs == 0 || a.Kind == ValKind.Const)
        {
            uint target = (rs == 0 ? 0 : a.Value) + (uint)d;
            if (game.ResolveData(target, fn.View) == null)
                throw new AsmError(pc, $"access at {target:X8} outside game data");
            return (Constant(target, true), 0);
        }
        if (a.Kind == ValKind.Plus)
        {
            uint guess = a.Value + (uint)(a.Exact ? a.Offset : 0) + (uint)d;
            var target = game.ResolveData(guess, fn.View);
            if (target == null)
                throw new AsmError(pc, $"indexed access near {guess:X8} outside game data");
            var anchor = game.ResolveValue(a.Value, fn.View);
            if (anchor is { Function: false } an && an.Block != null && an.Block == target.Value.Block)
                return (R(rs), d);
            // The base register holds the anchor's host value plus the index; move it to the target's block.
            rebases++;
            int k = a.Exact ? a.Offset : 0;
            return ($"({R(rs)} - {Constant(a.Value)} + {Constant(guess, true)} - {Hex((uint)k)})", 0);
        }
        return (R(rs), d);
    }

    /// A load or store whose base is sp at a constant offset below the entry sp: its own frame, which a C local can
    /// hold. The stack argument words at and above the entry sp, and anything further away than any frame, are not.
    /// An aligned load or store through sp at a known offset from the entry sp: a frame word.
    static bool IsSlotAccess(uint w, int? spOff)
    {
        uint op = w >> 26, rs = w >> 21 & 31;
        if (spOff is not int off || rs != Sp || op is not (32 or 33 or 35 or 36 or 37 or 40 or 41 or 43 or 50 or 58))
            return false;
        off += (short)(w & 0xFFFF);
        int size = op is 32 or 36 or 40 ? 1 : op is 33 or 37 or 41 ? 2 : 4;
        return (off & (size - 1)) == 0;
    }

    void NoteFrame(int off)
    {
        frameLow = Math.Min(frameLow, off);
        frameHigh = Math.Max(frameHigh, off + 4);
    }

    /// The u32 local of the frame word holding byte off (offsets from the entry sp).
    string SlotName(int off)
    {
        int word = off & ~3;
        slotWords.Add(word);
        NoteFrame(word);
        return word < 0 ? $"slot_m{-word}" : $"slot_{word}";
    }

    string SlotGet(string type, int off) => type == "u32" ? SlotName(off) : $"A2C_SLOT_GET({type}, {SlotName(off)}, {off & 3})";

    string SlotSet(string type, int off, string value) => type == "u32" ? $"{SlotName(off)} = {value};"
        : $"A2C_SLOT_SET({type}, {SlotName(off)}, {off & 3}, {value});";

    int SlotOffset(int i, int? spOff) => spOff!.Value + (short)(fn.Words[i] & 0xFFFF);

    string Mem(string type, int i, Val[] v, int? spOff, bool write = false)
    {
        if (!frameArray && IsSlotAccess(fn.Words[i], spOff))
            return SlotGet(type, SlotOffset(i, spOff));
        if (spOff != null && (fn.Words[i] >> 21 & 31) == Sp)
            NoteFrame(SlotOffset(i, spOff) & ~3);
        var (b, d) = Address(i, v);
        if (CheckAccess)
            return $"A2C_MEM_CHECKED({type}, {b}, {d}, {Hex(IdbPc(i))}, {(write ? 1 : 0)})";
        return $"A2C_MEM({type}, {b}, {d})";
    }

    /// The field a load or store reaches: through a register that points to a known struct, or at a constant address
    /// inside a typed global.
    Field? GetField(uint w, Val[] v)
    {
        uint op = w >> 26, rs = w >> 21 & 31;
        uint size = op switch { 32 or 36 or 40 => 1u, 33 or 37 or 41 => 2u, 35 or 43 => 4u, _ => 0u };
        if (size == 0 || rs == 0 || rs == Sp)
            return null;
        int d = (short)(w & 0xFFFF);
        var a = v[rs];
        if (a.Kind == ValKind.Unknown && a.Ptr != null)
            return d >= 0 ? game.Layouts.FindField(a.Ptr, (uint)d, size) : null;
        if (a.Kind == ValKind.Const)
            return game.GetGlobalField(a.Value + (uint)d, fn.View, size);
        return null;
    }

    /// The member access `((S *)A2C_PTR(base))->field` of a load or store through a register that points to struct
    /// S, when a field matches its offset and width; null otherwise.
    (string Access, Field Field)? MemberAccess(int i, Val[] v)
    {
        uint w = fn.Words[i], rs = w >> 21 & 31;
        if (CheckAccess || v[rs] is not { Kind: ValKind.Unknown, Ptr: { } type } || GetField(w, v) is not { } f)
            return null;
        result.MemberAccesses++;
        result.Members.Add((type, f.Path, (uint)(short)(w & 0xFFFF), (w >> 26) switch { 32 or 36 or 40 => 1u, 33 or 37 or 41 => 2u, _ => 4u }));
        return ($"(({type} *)A2C_PTR({R(rs)}))->{f.Path}", f);
    }

    /// A load as a u32 register value, through a field when one matches.
    string LoadValue(uint op, int i, Val[] v, int? spOff)
    {
        string type = Load(op);
        if (MemberAccess(i, v) is var (m, f))
        {
            if (f.Pointer)
                return $"A2C_ADDR({m})";
            // A byte or halfword field of the other signedness is read as the instruction's type first.
            string value = op is 35 || Layouts.GetIntegerType(f.Spelling) == type ? m : $"({type}){m}";
            return op is 32 or 33 ? $"(u32)(s32){value}" : $"(u32){value}";
        }
        string mem = Mem(type, i, v, spOff);
        return op is 32 or 33 ? $"(u32)(s32){mem}" : $"(u32){mem}";
    }

    /// A store of value (already of the store's type), through a field when one matches.
    string StoreValue(string type, int i, Val[] v, int? spOff, string value)
    {
        if (MemberAccess(i, v) is var (m, f))
            return f.Pointer ? $"{m} = (__typeof__({m}))A2C_PTR({value});" : $"{m} = {value};";
        return Store(type, i, v, spOff, value);
    }

    string Store(string type, int i, Val[] v, int? spOff, string value)
    {
        if (!frameArray && IsSlotAccess(fn.Words[i], spOff))
            return SlotSet(type, SlotOffset(i, spOff), value);
        return $"{Mem(type, i, v, spOff, true)} = {value};";
    }

    string Unaligned(int i, Val[] v)
    {
        var (b, d) = Address(i, v);
        return d == 0 ? b : d < 0 ? $"{b} - {Hex((uint)-d)}" : $"{b} + {Hex((uint)d)}";
    }

    /// Why a body's frame cannot be u32 locals: the first sp use that is no frame word access.
    void Escape(string why)
    {
        if (escape == "")
            escape = why;
    }

    /// The C statement of one instruction that is no jump or branch, given the state before it.
    static Val[] DefaultVals() => Enumerable.Range(0, 32).Select(r => r == Gp ? Val.Const(Game.Gp) : Val.Unknown).ToArray();

    /// Instructions a GTE command needs between a write to register reg (32-63 control) and itself to read the new
    /// value, from Redux's gte-write-to-use.h (nugget tests/gte/write-to-use); pairs not listed need none.
    static readonly Dictionary<(uint Funct, uint Reg), int> gteWriteNeeds = new()
    {
        [(0x01, 35)] = 2, [(0x01, 39)] = 2, [(0x06, 12)] = 2, [(0x06, 13)] = 1, [(0x06, 14)] = 2, [(0x0C, 10)] = 1,
        [(0x0C, 11)] = 2, [(0x0C, 32)] = 1, [(0x0C, 34)] = 2, [(0x0C, 36)] = 1, [(0x10, 6)] = 2, [(0x10, 53)] = 2,
        [(0x10, 54)] = 1, [(0x11, 9)] = 2, [(0x11, 10)] = 1, [(0x11, 53)] = 2, [(0x11, 54)] = 1, [(0x13, 0)] = 2,
        [(0x13, 40)] = 2, [(0x13, 41)] = 1, [(0x14, 9)] = 2, [(0x14, 45)] = 2, [(0x14, 46)] = 1, [(0x14, 48)] = 2,
        [(0x14, 49)] = 1, [(0x16, 0)] = 2, [(0x1B, 0)] = 2, [(0x1B, 40)] = 2, [(0x1B, 41)] = 1, [(0x1C, 9)] = 2,
        [(0x1C, 45)] = 2, [(0x1C, 46)] = 1, [(0x1C, 48)] = 2, [(0x1C, 49)] = 1, [(0x1E, 0)] = 2, [(0x1E, 40)] = 2,
        [(0x1E, 41)] = 1, [(0x20, 0)] = 2, [(0x28, 9)] = 2, [(0x28, 10)] = 1, [(0x29, 6)] = 2, [(0x29, 9)] = 2,
        [(0x29, 10)] = 1, [(0x29, 53)] = 2, [(0x29, 54)] = 1, [(0x2A, 20)] = 2, [(0x2A, 21)] = 2, [(0x2A, 53)] = 2,
        [(0x2A, 54)] = 1, [(0x2D, 17)] = 2, [(0x2D, 18)] = 1, [(0x2D, 61)] = 2, [(0x2E, 17)] = 2, [(0x2E, 18)] = 1,
        [(0x2E, 62)] = 2, [(0x30, 0)] = 1, [(0x30, 32)] = 1, [(0x30, 35)] = 2, [(0x30, 37)] = 1, [(0x30, 39)] = 2,
        [(0x3D, 8)] = 2, [(0x3D, 9)] = 2, [(0x3D, 10)] = 1, [(0x3E, 8)] = 2, [(0x3E, 9)] = 2, [(0x3E, 10)] = 1,
        [(0x3E, 25)] = 2, [(0x3E, 26)] = 1, [(0x3F, 0)] = 2,
    };

    static int GetGteWriteNeed(uint command, uint reg)
    {
        uint funct = command & 63;
        if (funct != 0x12)
            return gteWriteNeeds.GetValueOrDefault((funct, reg));
        // MVMVA, by the role the register has in this encoding.
        uint mx = command >> 17 & 3, v = command >> 15 & 3, cv = command >> 13 & 3;
        if (reg >= 32)
        {
            uint c = reg - 32;
            if (mx < 3 && c >= mx * 8 && c < mx * 8 + 5)
                return c == mx * 8 ? 2 : c == mx * 8 + 1 ? 1 : 0;
            if (cv < 3 && c >= 5 + cv * 8 && c < 8 + cv * 8)
                return c == 5 + cv * 8 ? 2 : c == 6 + cv * 8 ? 1 : 0;
            return 0;
        }
        if (v == 3)
            return reg == 9 ? 2 : 0;
        return reg == v * 2 ? 2 : 0;
    }

    /// The GTE registers (32-63 control) a write to reg sets, and those a command writes.
    static ulong GetGteWriteTargets(uint reg) => reg switch
    {
        15 => 0xFUL << 12,
        28 => 7UL << 9 | 1UL << 28,
        30 => 3UL << 30,
        31 => 0,
        _ => 1UL << (int)reg,
    };
    static ulong GetGteCommandOutputs(uint command)
    {
        const ulong flag = 1UL << 63, mac0 = 1UL << 24, vector = 7UL << 9 | 7UL << 25, color = vector | 7UL << 20;
        return (command & 63) switch
        {
            0x01 or 0x30 => flag | 0xFFFUL << 8 | 0xFUL << 24,
            0x06 => flag | mac0,
            0x0C or 0x12 or 0x28 => flag | vector,
            0x2D or 0x2E => flag | mac0 | 1UL << 7,
            0x10 or 0x11 or 0x13 or 0x14 or 0x16 or 0x1B or 0x1C or 0x1E or 0x20 or 0x29 or 0x2A or 0x3D or 0x3E or 0x3F
                => flag | color,
            _ => 0,
        };
    }

    /// A GTE write by instruction i lands while a command one or two instructions later runs, when the command reads
    /// the register sooner than that: the command sees the old value, and the write lands after the command's results
    /// when it is the instruction just before, between them when one earlier (Redux's gteRunCommand).
    readonly Dictionary<int, List<(int Write, uint Reg, string Temp, bool OverResults)>> lateGteWrites = [];

    string WriteGte(int i, uint reg, string value)
    {
        for (int k = i + 1; k <= i + 2 && k < N && !(i > 0 && ctls[i - 1] != null); k++)
        {
            uint w = fn.Words[k];
            if (IsControl(w) || ctls[k] != null || usedLabels.Contains(IdbPc(k)) || (k > 0 && ctls[k - 1] != null))
                break;
            if (w >> 25 != 0x25)
                continue;
            if (k - i - 1 >= GetGteWriteNeed(w & 0x1FFFFFF, reg))
                break;
            if (!lateGteWrites.TryGetValue(k, out var late))
                lateGteWrites[k] = late = [];
            int n = late.FindIndex(l => l.Write == i);
            if (n < 0)
            {
                n = late.Count;
                late.Add((i, reg, $"gteLate{n}", k == i + 1));
                names.Add($"gteLate{n}");
            }
            return $"{late[n].Temp} = {value};";
        }
        return $"smtGteWrite({reg}, {value});";
    }

    string RunGteCommand(int i, uint command)
    {
        string s = $"smtGteCommand(0x{command:X}u);";
        if (!lateGteWrites.TryGetValue(i, out var late))
            return s;
        foreach (var (_, reg, temp, overResults) in late)
        {
            if (!overResults && (GetGteWriteTargets(reg) & ~GetGteCommandOutputs(command)) != GetGteWriteTargets(reg))
                throw new AsmError(GamePc(i), $"late GTE write to {reg} overlaps the command's results");
            s += $" smtGteWrite({reg}, {temp});";
        }
        return s;
    }

    string EmitOp(int i, State? st)
    {
        uint w = fn.Words[i], op = w >> 26, rs = w >> 21 & 31, rt = w >> 16 & 31, rd = w >> 11 & 31, sa = w >> 6 & 31;
        uint imm = w & 0xFFFF;
        int simm = (short)imm;
        var before = st?.Vals ?? DefaultVals();
        int? spOff = st?.SpOff;
        if (spOff is int now)
            NoteFrame(now);
        if (st != null && IsSwitchSave(w, before))
            return "";    // the scratchpad stack switch only moves the stack: no saved sp
        if ((UseDef(i).Def & G(Sp)) != 0)
        {
            // sp moves by a known amount: an adjustment, a scratchpad switch or the load that ends it.
            var n = st?.Clone() ?? new State();
            Transfer(w, n.Vals);
            if (st != null)
                SetSp(st, n, w);
            if (spOff == null || n.SpOff == null)
                throw new AsmError(GamePc(i), "sp written other than by an adjustment or a scratchpad switch");
            NoteFrame(n.SpOff.Value);
            int delta = n.SpOff.Value - spOff.Value;
            return !frameArray || delta == 0 ? "" : $"sp = sp {(delta < 0 ? "-" : "+")} {Hex((uint)Math.Abs(delta))};";
        }
        if ((UseDef(i).Use & G(Sp)) != 0 && spOff is int at && op == 9 && rs == Sp)
            NoteFrame(at + simm);
        if ((UseDef(i).Use & G(Sp)) != 0 && !IsSlotAccess(w, spOff))
            Escape(op is 34 or 38 or 42 or 46 ? "unaligned access through sp" : spOff == null ? "sp offset unknown" : "frame address taken");
        var after = (Val[])before.Clone();
        Transfer(w, after);
        uint dest = DefReg(w);
        string Set(uint r, string e) => r == 0 || (r == Ra && !IsRaValue) ? "" : $"{R(r)} = {e};";
        // A constant result is written as its value, a host address when it names game data or a function.
        if (dest != 0 && after[dest].Kind == ValKind.Const && op is 9 or 13 or 15 or 0)
            return Set(dest, Constant(after[dest].Value, multiplier: (multiplyRegs & G(dest)) != 0));
        switch (op)
        {
            case 0:
                switch (w & 63)
                {
                    case 0: return w == 0 ? "" : Set(rd, $"{R(rt)} << {sa}");
                    case 2: return Set(rd, $"{R(rt)} >> {sa}");
                    case 3: return Set(rd, $"(u32)({S(rt)} >> {sa})");
                    case 4: return Set(rd, $"{R(rt)} << ({R(rs)} & 31)");
                    case 6: return Set(rd, $"{R(rt)} >> ({R(rs)} & 31)");
                    case 7: return Set(rd, $"(u32)({S(rt)} >> ({R(rs)} & 31))");
                    case 13: return $"a2cBreak(0x{GamePc(i):X8}u);";
                    case 16: names.Add("hi"); return Set(rd, "hi");
                    case 17: names.Add("hi"); return $"hi = {R(rs)};";
                    case 18: names.Add("lo"); return Set(rd, "lo");
                    case 19: names.Add("lo"); return $"lo = {R(rs)};";
                    case 24: names.Add("hi"); names.Add("lo"); return $"A2C_SET_HILO(A2C_MULS({R(rs)}, {R(rt)}));";
                    case 25: names.Add("hi"); names.Add("lo"); return $"A2C_SET_HILO(A2C_MULU({R(rs)}, {R(rt)}));";
                    case 26: names.Add("hi"); names.Add("lo"); return $"A2C_SET_HILO(a2cDiv({R(rs)}, {R(rt)}));";
                    case 27: names.Add("hi"); names.Add("lo"); return $"A2C_SET_HILO(a2cDivu({R(rs)}, {R(rt)}));";
                    case 32 or 33: return Set(rd, $"{R(rs)} + {R(rt)}");
                    case 34 or 35: return Set(rd, $"{R(rs)} - {R(rt)}");
                    case 36: return Set(rd, $"{R(rs)} & {R(rt)}");
                    case 37: return Set(rd, rt == 0 ? R(rs) : rs == 0 ? R(rt) : $"{R(rs)} | {R(rt)}");
                    case 38: return Set(rd, $"{R(rs)} ^ {R(rt)}");
                    case 39: return Set(rd, $"~({R(rs)} | {R(rt)})");
                    case 42: return Set(rd, $"{S(rs)} < {S(rt)}");
                    case 43: return Set(rd, $"{R(rs)} < {R(rt)}");
                }
                break;
            case 8 or 9:
                return Set(rt, rs == 0 ? Hex((uint)simm) : simm < 0 ? $"{R(rs)} - {Hex((uint)-simm)}" : $"{R(rs)} + {Hex(imm)}");
            case 10: return Set(rt, $"{S(rs)} < {simm}");
            case 11: return Set(rt, $"{R(rs)} < {Hex((uint)simm)}");
            case 12: return Set(rt, $"{R(rs)} & {Hex(imm)}");
            case 13: return Set(rt, $"{R(rs)} | {Hex(imm)}");
            case 14: return Set(rt, $"{R(rs)} ^ {Hex(imm)}");
            case 15: return Set(rt, Hex(imm << 16));
            case 18:
                result.UsesGte = true;
                if ((rs & 0x10) != 0)
                    return RunGteCommand(i, w & 0x1FFFFFF);
                return rs switch
                {
                    0 => Set(rt, $"smtGteRead({rd})"),
                    2 => Set(rt, $"smtGteRead({32 + rd})"),
                    4 => WriteGte(i, rd, R(rt)),
                    _ => WriteGte(i, 32 + rd, R(rt)),
                };
            case 34: return Set(rt, $"a2cLwl({Unaligned(i, before)}, {R(rt)})");
            case 38: return Set(rt, $"a2cLwr({Unaligned(i, before)}, {R(rt)})");
            case >= 32 and <= 37:
                return rt == 0 ? $"(void){Mem(Load(op), i, before, spOff)};" : Set(rt, LoadValue(op, i, before, spOff));
            case 40: return StoreValue("u8", i, before, spOff, $"(u8){R(rt)}");
            case 41: return StoreValue("u16", i, before, spOff, $"(u16){R(rt)}");
            case 42: return $"a2cSwl({Unaligned(i, before)}, {R(rt)});";
            case 43: return StoreValue("u32", i, before, spOff, R(rt));
            case 46: return $"a2cSwr({Unaligned(i, before)}, {R(rt)});";
            case 50: result.UsesGte = true; return WriteGte(i, rt, Mem("u32", i, before, spOff));
            case 58:
                result.UsesGte = true;
                // SXY stores go through the GTE, which keeps the sub-pixel point stored at the address.
                if (rt is >= 12 and <= 15 && (frameArray || !IsSlotAccess(fn.Words[i], spOff)))
                    return $"smtGteStore(A2C_ADDR(&{Mem("u32", i, before, spOff, true)}), {rt});";
                return Store("u32", i, before, spOff, $"smtGteRead({rt})");
        }
        throw new AsmError(GamePc(i), $"unsupported instruction {w:X8}");
    }

    /// The C expression of argument word k at a call: a0-a3, then the words the caller stored at sp + 4k.
    string GetWord(int k)
    {
        if (k < 4)
            return R((uint)(A0 + k));
        if (curSpOff is not int off)
        {
            Escape("sp offset unknown at a call");
            return $"A2C_MEM(u32, {R(Sp)}, {4 * k})";
        }
        if (!frameArray)
            return SlotName(off + 4 * k);
        NoteFrame(off + 4 * k);
        return $"A2C_MEM(u32, {R(Sp)}, {4 * k})";
    }

    /// A call through prototype p of target: its arguments from the argument words, its result into v0.
    string CallStatement(Proto p, string target)
    {
        var first = p.GetFirstWords();
        var args = new List<string>();
        for (int k = 0; k < p.Params.Count; k++)
            args.Add(GetArgument(p.Params[k], first[k], GetWord));
        // Variadic: the argument words past the fixed ones, as many as the callee may read.
        if (p.Variadic)
            for (int k = p.ArgumentWords; k < VariadicWords; k++)
                args.Add(GetWord(k));
        string call = $"{target}({string.Join(", ", args)})";
        return p.Return.Class switch
        {
            'v' => $"{call};",
            'p' => $"{R(V0)} = A2C_ADDR({call});",
            _ => $"{R(V0)} = (u32){call};",
        };
    }

    /// A parameter of type t from argument words first, first + 1, ...
    public static string GetArgument(CType t, int first, Func<int, string> word) => t.Class switch
    {
        'p' => $"({t.Specifier})A2C_PTR({word(first)})",
        's' => $"A2C_STRUCT({t.Specifier}, {t.Words}, {string.Join(", ", Enumerable.Range(first, t.Words).Select(word))})",
        _ => $"({t.Specifier}){word(first)}",
    };

    /// Statements at entry: parameters into argument registers and frame words (stack parameters, where the function
    /// reads them as the caller stored them on the PS1), variadic words from the va_list.
    List<string> GetEntryCode()
    {
        var code = new List<string>();
        var first = proto.GetFirstWords();
        void Store(int k, string value)
        {
            if (k < 4)
                code.Add($"{R((uint)(A0 + k))} = {value};");
            else if (frameArray)
            {
                NoteFrame(4 * k);
                code.Add($"A2C_MEM(u32, sp, {4 * k}) = {value};");
            }
            else
                code.Add($"{SlotName(4 * k)} = {value};");
        }
        for (int k = 0; k < proto.Params.Count; k++)
        {
            var t = proto.Params[k];
            if (t.Class == 's')
            {
                code.Add($"{{ A2C_WORDS({t.Specifier}, {t.Words}) w = {{ .value = p{k} }};");
                for (int j = 0; j < t.Words; j++)
                    Store(first[k] + j, $"w.words[{j}]");
                code.Add("}");
            }
            else
                Store(first[k], t.Class == 'p' ? $"A2C_ADDR(p{k})" : $"(u32)p{k}");
        }
        if (proto.Variadic)
        {
            code.Add($"{{ __builtin_va_list list; __builtin_va_start(list, p{proto.Params.Count - 1});");
            for (int k = proto.ArgumentWords; k < VariadicWords; k++)
                Store(k, "__builtin_va_arg(list, u32)");
            code.Add("__builtin_va_end(list); }");
        }
        return code;
    }

    string Emit()
    {
        ctls = new Ctl?[N];
        for (int i = 0; i < N; i++)
        {
            uint w = fn.Words[i];
            if (IsControl(w))
            {
                if (i + 1 >= N)
                    throw new AsmError(GamePc(i), "branch without a delay slot");
                if (IsControl(fn.Words[i + 1]))
                    throw new AsmError(GamePc(i + 1), "branch in a delay slot");
                ctls[i] = DecodeControl(i);
            }
            else
                GetUseDef(w, GamePc(i));
        }
        PairLoads();
        if (game.ByStart.TryGetValue(fn.End, out var following) && following.Segment == fn.Segment)
            fallInto = following;
        ulong paramRegs = ArgumentRegs(proto);
        var entry = new State { Def = EntryDef | paramRegs, May = EntryDef | paramRegs, SpOff = 0 };
        entry.Vals[Gp] = Val.Const(Game.Gp);
        var firstWords = proto.GetFirstWords();
        for (int k = 0; k < proto.Params.Count; k++)
            if (firstWords[k] < 4 && proto.Params[k].Class == 'p' && game.Layouts.GetPointee(proto.Params[k].Spelling) is { } pointee)
                entry.Vals[A0 + firstWords[k]] = Val.Unknown with { Ptr = pointee };
        Flow(entry);
        var returns = new List<(int, State)>();
        for (int i = 0; i < N; i++)
            if (states[i] is State s)
                foreach (var _ in Step(i, s, true, returns)) { }
        CheckLoadDelays();
        if (proto.ReturnsValue)
            result.UnsetReturn = GetUnsetReturn();
        result.ReadsParams = GetParamReads(paramRegs);
        FindVoidResultReads();

        var body = new List<string>();
        void Label(int i)
        {
            if (usedLabels.Contains(IdbPc(i)))
                body.Add($"L_{IdbPc(i):X8}:;");
        }
        void Add(string s)
        {
            if (s != "")
                body.Add("    " + s);
        }
        string ReturnStmt() => proto.Return.Class switch
        {
            'v' => "return;",
            'p' => $"return ({proto.Return.Specifier})A2C_PTR({R(V0)});",
            _ => $"return ({proto.Return.Specifier}){R(V0)};",
        };
        string IndirectCall(Ctl c, string reg, uint pc) => Call(c, $"A2C_FUNC({c.Proto!.PointerType}, {reg}, 0x{pc:X8}u)");
        string Call(Ctl c, string target) => CallStatement(c.Proto!, target);
        string GetCallName(Ctl c, int i)
        {
            if (!(game == link.English && link.EnglishRedirects.TryGetValue((fn.Name, IdbPc(i)), out var target))
                && !link.Redirects.TryGetValue((fn.Name, IdbPc(i)), out target))
                return callName(c.Callee!);
            result.Redirects.Add((target, c.Callee!, IdbPc(i)));
            result.Notes.Add($"calls {target} for {c.Callee!.Name} at {IdbPc(i):X8}");
            return target;
        }
        for (int i = 0; i < N;)
        {
            Label(i);
            curSpOff = states[i]?.SpOff;
            if (ctls[i] is not Ctl c)
            {
                Add(EmitOp(i, states[i]));
                i++;
                continue;
            }
            uint pc = GamePc(i);
            if ((c.Use & G(Sp)) != 0)
                Escape("branch on sp");
            // The delay slot runs in the branch's state; states[i + 1] is the state after it.
            string delay = EmitOp(i + 1, states[i]);
            ulong slotDef = GetUseDef(fn.Words[i + 1], GamePc(i + 1)).Def;
            string Hold(uint reg)
            {
                if ((G(reg) & slotDef) == 0)
                    return R(reg);
                names.Add("target");
                Add($"target = {R(reg)};");
                return "target";
            }
            switch (c.Kind)
            {
                case Kind.Cond:
                    if ((c.Use & slotDef) != 0)
                    {
                        names.Add("bcond");
                        Add($"bcond = {c.Cond};");
                        Add(delay);
                        Add($"if (bcond) goto L_{IdbPc(c.Target):X8};");
                    }
                    else
                    {
                        Add(delay);
                        Add($"if ({c.Cond}) goto L_{IdbPc(c.Target):X8};");
                    }
                    break;
                case Kind.Goto:
                    Add(delay);
                    Add($"goto L_{IdbPc(c.Target):X8};");
                    break;
                case Kind.CondTail:
                    names.Add("bcond");
                    Add($"bcond = {c.Cond};");
                    Add(delay);
                    Add("if (bcond) {");
                    Add("    " + Call(c, GetCallName(c, i)));
                    Add("    " + ReturnStmt());
                    Add("}");
                    break;
                case Kind.Call:
                    Add(delay);
                    Add(Call(c, GetCallName(c, i)));
                    break;
                case Kind.IndirectCall:
                {
                    string reg = Hold(c.Reg);
                    Add(delay);
                    Add(IndirectCall(c, reg, pc));
                    break;
                }
                case Kind.TailCall:
                    Add(delay);
                    Add(Call(c, GetCallName(c, i)));
                    Add(ReturnStmt());
                    break;
                case Kind.IndirectTail:
                {
                    string reg = Hold(c.Reg);
                    Add(delay);
                    Add(IndirectCall(c, reg, pc));
                    Add(ReturnStmt());
                    break;
                }
                case Kind.Return:
                    Add(delay);
                    Add(ReturnStmt());
                    break;
                case Kind.Switch:
                {
                    string reg = Hold(c.Reg);
                    Add(delay);
                    Add($"switch ({reg}) {{");
                    foreach (var (value, index) in c.Cases)
                        Add($"case 0x{value:X8}u: goto L_{IdbPc(index):X8};");
                    Add($"default: a2cBadJump({reg}, 0x{pc:X8}u);");
                    Add("}");
                    break;
                }
            }
            if (usedLabels.Contains(IdbPc(i + 1)))
            {
                // The delay slot is also a branch target: there it runs as a plain instruction.
                string next = $"L_{IdbPc(i + 1):X8}_next";
                Add($"goto {next};");
                Label(i + 1);
                curSpOff = states[i + 1]?.SpOff;
                Add(EmitOp(i + 1, states[i + 1]));
                body.Add($"{next}:;");
            }
            i += 2;
        }
        if (fallsThrough)
        {
            result.Callees.Add(fallInto!.Name);
            curSpOff = states[N - 1]?.SpOff;
            Add(Call(new Ctl { Proto = fallInto!.Proto }, callName(fallInto!)));
            Add(ReturnStmt());
        }

        if (rebases > 0)
            result.Notes.Add($"rebased {rebases}");
        if (unnamed > 0)
            result.Notes.Add($"unnamed {unnamed}");
        var sb = new StringBuilder();
        sb.Append($"/* {fn.Name}: {fn.Segment} {fn.GameStart:X8} (IDB {fn.Start:X8}) */\n");
        // A definition takes no asm label: a host name's symbol comes from the declaration before it.
        if (Game.GetSymbol(cname) != "")
            sb.Append($"{proto.Declare(cname)};\n");
        if (masked)
        {
            if (proto.Variadic)
                throw new AsmError(fn.GameStart, "variadic function under the interrupt mask");
            string maskedBody = cname + "_masked";
            string call = $"{maskedBody}({string.Join(", ", proto.Params.Select((_, k) => $"p{k}"))})";
            sb.Append($"static {proto.Declare(maskedBody, false)};\n{proto.Declare(cname, false)}\n{{\n    smtMaskInterrupts();\n");
            sb.Append(proto.ReturnsValue
                ? $"    {proto.Return.Specifier} result = {call};\n    smtUnmaskInterrupts();\n    return result;\n}}\n"
                : $"    {call};\n    smtUnmaskInterrupts();\n}}\n");
            sb.Append($"static {proto.Declare(maskedBody, false)}\n{{\n");
            result.Notes.Add("interrupt mask");
        }
        else
            sb.Append($"{proto.Declare(cname, false)}\n{{\n");
        if (english != null)
        {
            if (proto.Variadic)
                throw new AsmError(fn.GameStart, "variadic function with an English variant");
            string call = $"{english}({string.Join(", ", proto.Params.Select((_, k) => $"p{k}"))})";
            sb.Append(proto.ReturnsValue ? $"    if (smtEnglishText)\n        return {call};\n"
                : $"    if (smtEnglishText) {{\n        {call};\n        return;\n    }}\n");
        }
        var entryCode = GetEntryCode();
        result.HasFrame = slotWords.Count > 0 || frameArray;
        if (frameArray)
        {
            // The frame as the PS1 lays it out, from the lowest sp up to the last argument word; sp its host address.
            int low = Math.Min(frameLow, 0) & ~7, size = (Math.Max(frameHigh, 16) - low + 7) & ~7;
            sb.Append($"    u8 frame[{size}] __attribute__((aligned(8))) = {{0}};\n");
            sb.Append($"    u32 sp = A2C_ADDR(frame) + {-low};\n");
            if (CheckAccess)
                sb.Append("    A2C_FRAME_CHECK(frame);\n");
        }
        var locals = Gpr.Where(r => names.Contains(r) && r is not ("sp" or "gp")).ToList();
        foreach (var extra in new[] { "hi", "lo", "target", "gteLate0", "gteLate1" })
            if (names.Contains(extra))
                locals.Add(extra);
        if (locals.Count > 0)
            sb.Append($"    u32 {string.Join(", ", locals.Select(r => r + " = 0"))};\n");
        foreach (int w in slotWords)
            sb.Append($"    u32 {(w < 0 ? $"slot_m{-w}" : $"slot_{w}")} = 0;\n");
        if (names.Contains("gp"))
            sb.Append($"    u32 gp = {Constant(Game.Gp)};\n");
        if (names.Contains("bcond"))
            sb.Append("    a2c_bool bcond = 0;\n");
        foreach (var l in entryCode)
            sb.Append("    ").Append(l).Append('\n');
        foreach (var l in body)
            sb.Append(l).Append('\n');
        sb.Append("}\n");
        return sb.ToString();
    }

    /// Successors of instruction i in a must-define flow (Def only), with the state after a call by its prototype.
    IEnumerable<(int Index, State State)> StepDef(int i, State s, Action<int, State, Ctl?> onExit)
    {
        if (ctls[i] is not Ctl c)
        {
            var n = ApplyDef(s, i);
            if (i + 1 < N)
                yield return (i + 1, n);
            else if (fallInto != null)
                onExit(i, Called(n, fallInto.Proto!), null);
            yield break;
        }
        var after = ApplyDef(s, i + 1);
        static State Called(State a, Proto p, ulong clobbers = CallerSaved) => new() { Def = (a.Def & ~clobbers) | (p.ReturnsValue ? G(V0) : 0) };
        switch (c.Kind)
        {
            case Kind.Cond: yield return (c.Target, after); if (i + 2 < N) yield return (i + 2, after); break;
            case Kind.Goto: yield return (c.Target, after); break;
            case Kind.Switch: foreach (var (_, index) in c.Cases) yield return (index, after); break;
            case Kind.Call or Kind.IndirectCall: if (i + 2 < N) yield return (i + 2, Called(after, c.Proto!, c.Callee?.Clobbers ?? CallerSaved)); break;
            case Kind.CondTail: onExit(i, Called(after, c.Proto!), c); if (i + 2 < N) yield return (i + 2, after); break;
            case Kind.TailCall or Kind.IndirectTail: onExit(i, Called(after, c.Proto!), c); break;
            default: onExit(i, after, c); break;
        }
    }

    /// Runs the must-define flow from the entry registers; visit sees each reachable instruction with its state.
    void FlowDef(ulong entryDef, Action<int, State> visit, Action<int, State, Ctl?> onExit)
    {
        var st = new State?[N];
        st[0] = new State { Def = entryDef };
        var work = new Stack<int>();
        work.Push(0);
        while (work.Count > 0)
        {
            int i = work.Pop();
            foreach (var (j, n) in StepDef(i, st[i]!, (_, _, _) => { }))
            {
                if (st[j] == null)
                    (st[j], _) = (n.Clone(), 0);
                else if ((st[j]!.Def & n.Def) != st[j]!.Def)
                    st[j]!.Def &= n.Def;
                else
                    continue;
                work.Push(j);
            }
        }
        for (int i = 0; i < N; i++)
            if (st[i] is State s)
            {
                visit(i, s);
                foreach (var _ in StepDef(i, s, onExit)) { }
            }
    }

    /// The address of the first return that leaves v0 unset although the prototype returns a value, or null.
    uint? GetUnsetReturn()
    {
        uint? first = null;
        FlowDef(EntryDef & ~G(V0) | ArgumentRegs(proto), (_, _) => { }, (i, s, _) =>
        {
            if ((s.Def & G(V0)) == 0 && (first == null || GamePc(i) < first))
                first = GamePc(i);
        });
        return first;
    }

    /// Parameter registers the function reads before setting them.
    ulong GetParamReads(ulong paramRegs)
    {
        ulong reads = 0;
        FlowDef(EntryDef, (i, s) =>
        {
            ulong use = ctls[i] is Ctl c ? c.Use : UseDef(i).Use;
            reads |= use & paramRegs & ~s.Def;
            if (ctls[i] is Ctl k && k.Proto != null)
                reads |= ArgRegs & ((1UL << (A0 + Math.Min(k.Proto.ArgumentWords, 4))) - 1) & paramRegs & ~ApplyDef(s, i + 1).Def;
        }, (_, _, _) => { });
        return reads;
    }

    /// Calls of a void function after which the caller reads v0 before setting it (straight line from the call).
    void FindVoidResultReads()
    {
        for (int i = 0; i < N; i++)
        {
            if (ctls[i] is not { Kind: Kind.Call, Proto.ReturnsValue: false } c || (GetUseDef(fn.Words[i + 1], GamePc(i + 1)).Def & G(V0)) != 0)
                continue;
            for (int k = i + 2; k < N && (k == i + 2 || !usedLabels.Contains(IdbPc(k))); k++)
            {
                var (use, def) = ctls[k] is Ctl ck ? (ck.Use, 0UL) : UseDef(k);
                if ((use & G(V0)) != 0)
                {
                    result.VoidResultReads.Add((c.Callee!, GamePc(k)));
                    break;
                }
                if ((def & G(V0)) != 0 || ctls[k] != null)
                    break;
            }
        }
    }

    State ApplyDef(State s, int i)
    {
        var n = new State { Def = s.Def | GetUseDef(fn.Words[i], GamePc(i)).Def };
        return n;
    }
}

static class Commands
{
    public static int Translate(Game game, Game? english, string replacePath, string redirectPath, string leftoversPath,
        string functionsPath, string output, bool checkAccess = false, string? threadingPath = null)
    {
        Translator.CheckAccess = checkAccess;
        // The kind column: a patch is a marked body in src/patch.c, a native one in its service's unit (src/card.cpp ...), drop is never called;
        // an exact one is a native body the replay runs against the vectors in place of the translation.
        var replaced = new SortedDictionary<string, string>(StringComparer.Ordinal);
        foreach (var r in Game.ReadTsv(replacePath))
            replaced[r[0]] = r[2];
        foreach (var name in replaced.Keys)
            if (!game.ByName.ContainsKey(name))
                throw new InvalidOperationException($"{nameof(Translate)}: {name} in {replacePath} is no IDB function");

        // Every function is its IDB name with its IDB prototype, translated or native. A replaced function is also
        // translated where it can be; the replay links that translation in place of the native body.
        Dictionary<string, Translation> done = [], originals = [];
        var errors = new SortedDictionary<string, string>(StringComparer.Ordinal);
        var addressTaken = new HashSet<string>(File.ReadLines(functionsPath).Where(l => l.Length > 0), StringComparer.Ordinal);
        static string CallName(Function f) => Game.GetCName(f.Name);
        string DeclareAddress(Function f) => f.Proto?.Declare(CallName(f)) ?? $"void {CallName(f)}(void)";
        // REDIRECT: caller, IDB address of a direct call in it, the function to call there, reason.
        // English redirect rows (src/enpatch.tsv) name call sites of the English game.
        var redirects = new Dictionary<(string, uint), string>();
        var englishRedirects = new Dictionary<(string, uint), string>();
        var redirectRows = Game.ReadTsv(redirectPath).Select(r => (Game: game, Row: r))
            .Concat(english?.PatchRows.Where(r => r[0] == "redirect").Select(r => (Game: english, Row: r[1..])) ?? []);
        foreach (var (g, r) in redirectRows)
        {
            uint pc = Convert.ToUInt32(r[1], 16);
            if (!g.ByName.TryGetValue(r[0], out var caller) || pc < caller.Start || pc >= caller.End)
                throw new InvalidOperationException($"{nameof(Translate)}: {r[0]} {r[1]} in {redirectPath} is no address in an IDB function");
            if (game.ByName.ContainsKey(r[2]))
                throw new InvalidOperationException($"{nameof(Translate)}: {r[2]} in {redirectPath} is an IDB function");
            (g == game ? redirects : englishRedirects)[(r[0], pc)] = r[2];
        }
        var link = new Linkage(CallName, redirects, englishRedirects, english);
        // THREADING: site, functions, class, assumption, fix, evidence. An "interrupt mask" fix names translated
        // functions that run holding the mask; a native one takes it in its own body.
        var masked = new HashSet<string>(StringComparer.Ordinal);
        foreach (var r in threadingPath == null ? [] : Game.ReadTsv(threadingPath))
        {
            if (!r[4].StartsWith("interrupt mask"))
                continue;
            foreach (var name in r[1].Split(',', StringSplitOptions.TrimEntries | StringSplitOptions.RemoveEmptyEntries))
            {
                if (!game.ByName.ContainsKey(name) || replaced.ContainsKey(name))
                    throw new InvalidOperationException($"{nameof(Translate)}: {name} in {threadingPath} is no translated IDB function");
                masked.Add(name);
            }
        }
        // English variants: functions whose code the English disc changes, after the patch's installs. A replaced
        // function's body handles English itself.
        // One the patch replaces whole (its entry jumps to a patch function) calls that one instead.
        var variants = new SortedDictionary<string, Function>(StringComparer.Ordinal);
        var entryJumps = new SortedDictionary<string, Function>(StringComparer.Ordinal);
        var englishReplaced = new List<string>();
        foreach (var f in english == null ? [] : game.Functions)
        {
            var e = english!.ByStart[f.Start];
            if (e.Words.SequenceEqual(f.Words))
                continue;
            if (replaced.ContainsKey(f.Name))
                englishReplaced.Add(f.Name);
            else if (f.Proto == null)
                continue;
            else if (GetEntryJump(english, e) is { } target)
                entryJumps[f.Name] = target;
            else
                variants[f.Name] = e;
        }
        static string EnglishName(Function f) => Game.GetCName(f.Name) + "_en";
        string? GetEnglishCall(Function f) =>
            variants.ContainsKey(f.Name) ? EnglishName(f) : entryJumps.TryGetValue(f.Name, out var t) ? CallName(t) : null;
        foreach (var f in game.Functions)
        {
            bool replace = replaced.ContainsKey(f.Name);
            try
            {
                (replace ? originals : done)[f.Name] = Translator.Translate(game, f, link, CallName(f), GetEnglishCall(f),
                    masked.Contains(f.Name));
            }
            catch (AsmError e)
            {
                if (!replace)
                    errors[f.Name] = e.Message;
            }
        }
        foreach (var t in done.Values.Concat(originals.Values))
            addressTaken.UnionWith(t.FuncRefs);
        // English variants and the patch's functions, by C symbol.
        var englishDone = new SortedDictionary<string, (Function F, Translation T)>(StringComparer.Ordinal);
        var englishErrors = new SortedDictionary<string, (Function F, string Error)>(StringComparer.Ordinal);
        var patchFunctions = english?.Functions.Where(f => f.Segment == "enpatch").ToList() ?? [];
        foreach (var (f, cname) in variants.Values.Select(f => (f, EnglishName(f))).Concat(patchFunctions.Where(f => !f.Written).Select(f => (f, CallName(f)))))
        {
            try
            {
                englishDone[cname] = (f, Translator.Translate(english!, f, link, cname));
            }
            catch (AsmError e)
            {
                englishErrors[cname] = (f, e.Message);
            }
        }
        var redirected = done.Values.Concat(originals.Values).Concat(englishDone.Values.Select(v => v.T)).SelectMany(t => t.Redirects).ToList();
        foreach (var ((caller, pc), target) in redirects.Concat(englishRedirects).Where(kv => !redirected.Any(r => r.Pc == kv.Key.Item2 && r.Target == kv.Value)))
            throw new InvalidOperationException($"{nameof(Translate)}: {caller} {pc:X8} in {redirectPath} is no direct call in a translation");

        string cdir = Path.Combine(output, "c");
        Directory.CreateDirectory(cdir);
        // Translations grouped by segment, 32 per file, so the marked build runs fewer compiler processes. Originals
        // of replaced functions go to their own files, which only the replay links (in place of the native bodies).
        var files = new SortedDictionary<string, List<Function>>(StringComparer.Ordinal);
        Translation Get(Function f) => done.TryGetValue(f.Name, out var t) ? t : originals[f.Name];
        foreach (var f in game.Functions.Where(f => done.ContainsKey(f.Name) || originals.ContainsKey(f.Name)))
        {
            if (originals.ContainsKey(f.Name) && replaced[f.Name] is "patch" or "exact")
                continue;
            string prefix = (originals.ContainsKey(f.Name) ? "replay_" : "") + f.Segment + "_";
            var group = files.Where(kv => kv.Key.StartsWith(prefix) && kv.Value.Count < 32).Select(kv => kv.Key).FirstOrDefault()
                ?? $"{prefix}{files.Count(kv => kv.Key.StartsWith(prefix)):D3}";
            if (!files.TryGetValue(group, out var list))
                files[group] = list = [];
            list.Add(f);
        }
        var keep = new HashSet<string>();
        foreach (var (group, list) in files)
        {
            var refs = list.Select(Get).ToList();
            var text = new StringBuilder("/* Generated by tools/asm2c.cs from the disc files and the IDB export. */\n#include \"a2c.h\"\n\n");
            foreach (var d in refs.SelectMany(t => t.DataRefs).Distinct().Order(StringComparer.Ordinal))
                text.Append($"extern u8 {d}[];\n");
            foreach (var name in refs.SelectMany(t => t.Callees.Concat(t.FuncRefs)).Distinct().Order(StringComparer.Ordinal))
                text.Append(DeclareAddress(game.ByName[name]) + ";\n");
            foreach (var (target, callee, _) in refs.SelectMany(t => t.Redirects).DistinctBy(r => r.Target))
                text.Append(callee.Proto!.Declare(target) + ";\n");
            foreach (var f in list.Where(f => variants.ContainsKey(f.Name) && done.ContainsKey(f.Name)))
                text.Append(f.Proto!.Declare(EnglishName(f)) + ";\n");
            foreach (var f in list.Where(f => entryJumps.ContainsKey(f.Name) && done.ContainsKey(f.Name)))
                text.Append(DeclareAddress(entryJumps[f.Name]) + ";\n");
            AppendMemberAsserts(text, refs);
            foreach (var f in list)
                text.Append('\n').Append(Get(f).Code);
            string path = Path.Combine(cdir, group + ".c");
            WriteIfChanged(path, text.ToString());
            keep.Add(path);
        }
        // English variants and the patch's functions, 32 per file; callees are declared from the English game.
        foreach (var chunk in englishDone.GroupBy(kv => kv.Value.F.Segment == "enpatch" ? "enpatch" : "english")
                     .SelectMany(g => g.Chunk(32).Select((c, k) => (Group: $"{g.Key}_{k:D3}", Items: c))))
        {
            var refs = chunk.Items.Select(kv => kv.Value.T).ToList();
            var text = new StringBuilder("/* Generated by tools/asm2c.cs from the English patch disc and src/enpatch.tsv. */\n#include \"a2c.h\"\n\n");
            foreach (var d in refs.SelectMany(t => t.DataRefs).Distinct().Order(StringComparer.Ordinal))
                text.Append($"extern u8 {d}[];\n");
            foreach (var name in refs.SelectMany(t => t.Callees.Concat(t.FuncRefs)).Distinct().Order(StringComparer.Ordinal))
                text.Append(DeclareAddress(english!.ByName[name]) + ";\n");
            foreach (var (target, callee, _) in refs.SelectMany(t => t.Redirects).DistinctBy(r => r.Target))
                text.Append(callee.Proto!.Declare(target) + ";\n");
            AppendMemberAsserts(text, refs);
            foreach (var kv in chunk.Items)
                text.Append('\n').Append(kv.Value.T.Code);
            string path = Path.Combine(cdir, chunk.Group + ".c");
            WriteIfChanged(path, text.ToString());
            keep.Add(path);
        }
        foreach (var path in Directory.EnumerateFiles(cdir, "*.c").Where(p => !keep.Contains(p)).ToList())
            File.Delete(path);

        // Bodies of functions the game names that are neither translated nor replaced: each aborts. Plain C with
        // pointers as u32 words, ABI-identical to the marked translations' __ptr32 ones.
        var plainTypes = "typedef unsigned char u8;\ntypedef unsigned short u16;\ntypedef unsigned int u32;\ntypedef unsigned long long u64;\n"
            + "typedef signed char s8;\ntypedef short s16;\ntypedef int s32;\ntypedef long long s64;\n"
            + "#include \"compiler.h\"\n__attribute__((noreturn)) void smtMissingCall(const char *name);\n";
        var missing = new StringBuilder("/* Generated by tools/asm2c.cs: bodies of game functions that are not translated. */\n" + plainTypes);
        foreach (var f in game.Functions.Where(f => !done.ContainsKey(f.Name) && !replaced.ContainsKey(f.Name) && f.Proto != null))
            missing.Append($"{f.Proto!.DeclareNative(CallName(f))};\n{f.Proto!.DeclareNative(CallName(f), symbol: false)} {{ smtMissingCall(__func__); }}\n");
        foreach (var (cname, (f, _)) in englishErrors.Where(e => e.Value.F.Proto != null))
            missing.Append($"{f.Proto!.DeclareNative(cname, symbol: false)} {{ smtMissingCall(__func__); }}\n");
        WriteIfChanged(Path.Combine(output, "missing.c"), missing.ToString());
        // Native bodies not written yet: weak, each aborts.
        var natives = new StringBuilder("/* Generated by tools/asm2c.cs: native bodies not written yet; each aborts when called. */\n" + plainTypes);
        foreach (var name in replaced.Keys)
        {
            var f = game.ByName[name];
            natives.Append(f.Proto is { } np ? $"{np.DeclareNative(name)};\n__attribute__((weak)) {np.DeclareNative(name, symbol: false)} {{ smtMissingCall(__func__); }}\n"
                : $"__attribute__((weak)) void {name}(void) {{ smtMissingCall(__func__); }}\n");
        }
        WriteIfChanged(Path.Combine(output, "native_stubs.c"), natives.ToString());

        // Prototypes as the marked units see them (src/patch.c includes these), and as the C++ natives do.
        var prototypes = new StringBuilder("/* Generated by tools/asm2c.cs: every game function with its IDB prototype. */\n#pragma once\n#include \"a2c.h\"\n\n");
        foreach (var f in game.Functions)
            prototypes.Append(DeclareAddress(f) + ";\n");
        foreach (var f in patchFunctions)
            prototypes.Append(DeclareAddress(f) + ";\n");
        foreach (var f in variants.Values)
            prototypes.Append(f.Proto!.Declare(EnglishName(f)) + ";\n");
        foreach (var (target, callee, _) in redirected.DistinctBy(r => r.Target))
            prototypes.Append(callee.Proto!.Declare(target) + ";\n");
        WriteIfChanged(Path.Combine(output, "a2c_prototypes.h"), prototypes.ToString());
        var header = new StringBuilder("/* Generated by tools/asm2c.cs: native bodies of src/replace.tsv rows. */\n#pragma once\n#include \"types.h\"\n\nextern \"C\" {\n");
        // Natives with a host name are defined in a unit without libc headers, which declares them itself.
        foreach (var name in replaced.Keys.Where(n => replaced[n] != "drop" && !Game.HostNames.Contains(n)))
            header.Append($"{game.ByName[name].Proto?.DeclareNative(CallName(game.ByName[name]), "smt::") ?? $"void {name}(void)"};\n");
        header.Append("}\n");
        WriteIfChanged(Path.Combine(output, "native_cpp.h"), header.ToString());
        // Symbols of replaced functions stay global in game.o (build link-game), so the native bodies outside it win
        // over the aborting weak ones inside.
        WriteIfChanged(Path.Combine(output, "exports.txt"), string.Concat(replaced.Keys.Select(n => (Game.GetSymbol(n) != "" ? $"game.{n}" : n) + "\n")));

        // Tables for the replay and the debug call check: every IDB function with its host body and its integer entry
        // (static here: argument words in, v0 out), every block, every jump table.
        // The patch's functions are in the table too: the game calls the ones it stores into function tables
        // through them. Its block comes last, so the heap's range is found first.
        var tableFunctions = game.Functions.Concat(patchFunctions).ToList();
        var tableBlocks = game.Blocks.Concat(english?.Blocks.Where(b => b.Name == "enpatch") ?? []).ToList();
        var table = new StringBuilder("/* Generated by tools/asm2c.cs: game functions and data blocks with their host addresses. */\n#include \"a2c.h\"\n\n");
        foreach (var f in tableFunctions)
            table.Append(DeclareAddress(f) + ";\n");
        foreach (var b in tableBlocks)
            table.Append($"extern u8 {b.Symbol}[];\n");
        var entries = new Dictionary<string, int>(StringComparer.Ordinal);
        foreach (var f in tableFunctions.Where(f => f.Proto != null && (done.ContainsKey(f.Name) || replaced.ContainsKey(f.Name)
                     || f.Segment == "enpatch" && (f.Written || englishDone.ContainsKey(f.Name)))))
        {
            entries[f.Name] = entries.Count;
            table.Append('\n').Append(Translator.EmitCallEntry(f, CallName(f), entries[f.Name]));
        }
        table.Append("\nconst struct A2cFunction smtTable_functions[] = {\n");
        foreach (var f in tableFunctions.OrderBy(f => f.GameStart).ThenBy(f => f.Overlay))
        {
            bool replacedHere = replaced.ContainsKey(f.Name);
            bool hasBody = entries.ContainsKey(f.Name);
            bool patchDone = f.Segment == "enpatch" && englishDone.ContainsKey(f.Name);
            uint flags = (f.Written ? 2u : replacedHere && replaced[f.Name] == "exact" ? 2u | 32u
                    : done.ContainsKey(f.Name) || originals.ContainsKey(f.Name) || patchDone ? 1u : replacedHere ? 2u : 4u)
                | (f.Proto?.ReturnsValue == true ? 16u : 0)
                | (Get2(f)?.UsesGte == true ? 8u : 0);
            string host = hasBody ? $"(void (*)(void)){CallName(f)}" : "0";
            string call = hasBody ? $"entry{entries[f.Name]}" : "0";
            table.Append($"    {{0x{f.GameStart:X8}u, 0x{f.Start:X8}u, {f.Overlay}, {flags}u, {host}, {call}, \"{f.Name}\"}},\n");
        }
        Translation? Get2(Function f) => f.Segment == "enpatch" ? englishDone.GetValueOrDefault(f.Name).T
            : done.TryGetValue(f.Name, out var t) ? t : originals.GetValueOrDefault(f.Name);
        table.Append("};\nconst u32 smtTable_functionCount = sizeof smtTable_functions / sizeof smtTable_functions[0];\n\n");
        table.Append("const struct A2cBlock smtTable_blocks[] = {\n");
        foreach (var b in tableBlocks)
        {
            uint start = b.Overlay >= 0 ? b.Start - game.Overlays[b.Overlay].Delta : b.Start;
            table.Append($"    {{0x{start:X8}u, 0x{b.Size:X}u, {b.Overlay}, {b.Symbol}, \"{b.Name}\"}},\n");
        }
        table.Append("};\nconst u32 smtTable_blockCount = sizeof smtTable_blocks / sizeof smtTable_blocks[0];\n");
        table.Append($"const u32 smtTable_overlayIds[8] = {{{string.Join(", ", game.OverlayIds)}}};\n");
        // Jump tables hold PS1 code addresses that translated code switches on: the replay never maps them.
        table.Append("const struct A2cJumpTable smtTable_jumpTables[] = {\n");
        foreach (var (start, size, overlay) in game.TableRanges.Distinct().OrderBy(t => t.Start))
            table.Append($"    {{0x{start:X8}u, {size}u, {overlay}}},\n");
        table.Append("};\nconst u32 smtTable_jumpTableCount = sizeof smtTable_jumpTables / sizeof smtTable_jumpTables[0];\n");
        WriteIfChanged(Path.Combine(output, "table.c"), table.ToString());

        var sources = new StringBuilder("set(asm2c_sources\n");
        foreach (var path in keep.Where(p => !Path.GetFileName(p).StartsWith("replay_")).Order(StringComparer.Ordinal))
            sources.Append($"    \"{path}\"\n");
        sources.Append($"    \"{Path.Combine(output, "table.c")}\"\n)\nset(asm2c_replay_sources\n");
        foreach (var path in keep.Where(p => Path.GetFileName(p).StartsWith("replay_")).Order(StringComparer.Ordinal))
            sources.Append($"    \"{path}\"\n");
        sources.Append(")\n");
        WriteIfChanged(Path.Combine(output, "sources.cmake"), sources.ToString());

        // Report: one row per function; proto_suspects.tsv: where the asm disagrees with the IDB's types or reads a
        // register no path sets, with the reason from LEFTOVERS for the ones explained there.
        static string RegNames(ulong regs) => string.Join(",", new[] { "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2",
            "t3", "t4", "t5", "t6", "t7", "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1", "gp", "sp",
            "fp", "ra" }.Where((_, i) => (regs & (1UL << (i + 1))) != 0));
        var rows = new List<(string Name, Function F, string Kind, string Detail)>();
        var report = new StringBuilder("name\tsegment\tgame\tstatus\tdetail\n");
        void AddRows(string name, Function f, Translation t)
        {
            if (t.ExtraArgs != 0)
                rows.Add((name, f, "extra args", $"reads {RegNames(t.ExtraArgs)}, which the prototype does not pass"));
            if (t.ReadsParams != 0)
                rows.Add((name, f, "unread param", $"reads {RegNames(t.ReadsParams)} before setting it"));
            if (t.UnsetReturn is uint unset)
                rows.Add((name, f, "unset return", $"returns at {unset:X8} without setting v0"));
            foreach (var g in t.UnsetArgs.GroupBy(a => (a.Callee.Name, a.Unset)))
                rows.Add((name, f, "unset arg", $"calls {g.Key.Name} at {g.Min(a => a.Pc):X8} ({g.Count()} sites) without setting {RegNames(g.Key.Unset)}"));
            foreach (var g in t.VoidResultReads.GroupBy(a => a.Callee.Name))
                rows.Add((name, f, "void result", $"reads v0 of {g.Key} at {g.Min(a => a.Pc):X8}, whose prototype returns void"));
            foreach (var (reg, pc) in t.UnsetReads)
                rows.Add((name, f, "unset local", $"reads {reg} at {pc:X8}"));
        }
        foreach (var f in game.Functions)
        {
            string status = done.ContainsKey(f.Name) ? "ok" : replaced.ContainsKey(f.Name) ? "replaced" : "rejected";
            string detail = done.TryGetValue(f.Name, out var t) ? string.Join("; ", t.Notes.Prepend(t.UsesGte ? "gte" : "").Where(s => s.Length > 0))
                : replaced.TryGetValue(f.Name, out var why) ? why : errors[f.Name];
            report.Append($"{f.Name}\t{f.Segment}\t{f.GameStart:x8}\t{status}\t{detail}\n");
            if (done.TryGetValue(f.Name, out var t2))
                AddRows(f.Name, f, t2);
        }
        // English variants (name_en) and the patch's functions, under their C symbol.
        foreach (var (cname, f) in englishDone.Select(kv => (kv.Key, kv.Value.F)).Concat(englishErrors.Select(kv => (kv.Key, kv.Value.F)))
                     .OrderBy(v => v.F.GameStart))
        {
            bool ok = englishDone.TryGetValue(cname, out var e);
            string detail = ok ? string.Join("; ", e.T.Notes.Prepend(e.T.UsesGte ? "gte" : "").Where(s => s.Length > 0)) : englishErrors[cname].Error;
            report.Append($"{cname}\t{f.Segment}\t{f.GameStart:x8}\t{(ok ? "ok" : "rejected")}\t{detail}\n");
            if (ok)
                AddRows(cname, f, e.T);
        }
        foreach (var name in englishReplaced)
            report.Append($"{name}_en\tenglish\t{game.ByName[name].GameStart:x8}\treplaced\tthe replaced body handles English\n");
        // LEFTOVERS: name, kind, reason; a row that matches no suspect is stale.
        // enpatch.tsv leftover rows: name, kind, reason, for the English code.
        var known = Game.ReadTsv(leftoversPath).Select(r => r[..3])
            .Concat(english?.PatchRows.Where(r => r[0] == "leftover").Select(r => r[1..4]) ?? []).ToDictionary(r => (r[0], r[1]), r => r[2]);
        foreach (var (name, kind) in known.Keys.Where(k => !rows.Any(r => (r.Name, r.Kind) == k)))
            throw new InvalidOperationException($"{nameof(Translate)}: {name} {kind} in {leftoversPath} is no suspect");
        var suspects = new StringBuilder("name\tsegment\tgame\tkind\tdetail\tknown\n");
        foreach (var (name, f, kind, detail) in rows)
            suspects.Append($"{name}\t{f.Segment}\t{f.GameStart:x8}\t{kind}\t{detail}\t{known.GetValueOrDefault((name, kind), "")}\n");
        int unexplained = rows.Count(r => r.Kind != "unread param" && !known.ContainsKey((r.Name, r.Kind)));
        WriteIfChanged(Path.Combine(output, "report.tsv"), report.ToString());
        WriteIfChanged(Path.Combine(output, "proto_suspects.tsv"), suspects.ToString());
        WriteOverlayReturns(game, done.Concat(originals).ToDictionary(), output);

        var all = done.Values.Concat(originals.Values).ToList();
        Console.WriteLine($"asm2c: {game.Functions.Count} functions, {done.Count} translated, {replaced.Count} replaced ({originals.Count} also translated for the replay), {errors.Count} rejected; " +
            $"{done.Values.Count(t => t.UsesGte)} use the gte, {done.Values.Count(t => t.Notes.Any(n => n.StartsWith("rebased")))} rebase, " +
            $"{done.Values.Count(t => t.Notes.Any(n => n.StartsWith("unnamed")))} use unnamed addresses; " +
            $"{all.Sum(t => t.MemberAccesses)} member accesses; " +
            $"{all.Count(t => t.HasFrame && !t.FrameArray)} with the frame as u32 locals, {all.Count(t => t.FrameArray)} as an addressable array; " +
            $"{unexplained} suspects not in {Path.GetFileName(leftoversPath)}");
        foreach (var g in all.Where(t => t.FrameArray).GroupBy(t => t.Escape).OrderByDescending(g => g.Count()))
            Console.WriteLine($"  frame array, {g.Key}: {g.Count()}");
        foreach (var g in errors.GroupBy(e => Classify(e.Value)).OrderByDescending(g => g.Count()))
            Console.WriteLine($"  rejected, {g.Key}: {g.Count()} ({string.Join(' ', g.Take(6).Select(e => e.Key))})");
        if (english != null)
        {
            Console.WriteLine($"  english: {variants.Count} variants, {entryJumps.Count} replaced by patch functions, {patchFunctions.Count} patch functions, {englishDone.Count} translated, " +
                $"{englishErrors.Count} rejected; replaced bodies handle {englishReplaced.Count}: {string.Join(' ', englishReplaced)}");
            foreach (var g in englishErrors.GroupBy(e => Classify(e.Value.Error)).OrderByDescending(g => g.Count()))
                Console.WriteLine($"  english rejected, {g.Key}: {g.Count()} ({string.Join(' ', g.Take(6).Select(e => e.Key))})");
        }
        return 0;
    }

    /// The patch function a function's English code jumps to at its entry, when that is all it runs: `j` with a
    /// delay slot that is a nop, a load into v0 or v1, or a store through sp (the old prologue's, into the caller's
    /// argument area), and the patch function has the same parameters.
    /// The offset and size of each field the code reaches by member access, as types.tsv gives them.
    static void AppendMemberAsserts(StringBuilder text, List<Translation> refs)
    {
        foreach (var (type, path, offset, size) in refs.SelectMany(t => t.Members).Distinct().OrderBy(m => m.Type, StringComparer.Ordinal).ThenBy(m => m.Offset).ThenBy(m => m.Path, StringComparer.Ordinal))
            text.Append($"_Static_assert(__builtin_offsetof({type}, {path}) == 0x{offset:X} && sizeof((({type} *)0)->{path}) == {size}, \"{type}.{path}\");\n");
    }

    static Function? GetEntryJump(Game english, Function e)
    {
        uint w = e.Words[0], slot = e.Words[1];
        bool harmless = slot == 0 || slot >> 26 is >= 32 and <= 37 && (slot >> 16 & 31) is 2 or 3
            || slot >> 26 is 40 or 41 or 43 && (slot >> 21 & 31) == 29;
        if (w >> 26 != 2 || !harmless)
            return null;
        uint target = (e.GameStart + 4 & 0xF0000000) | (w & 0x3FFFFFF) << 2;
        if (!english.ByStart.TryGetValue(target, out var t) || t.Segment != "enpatch")
            return null;
        if (t.Proto is not { } p || p.Params.Count != e.Proto!.Params.Count || p.ReturnsValue != e.Proto.ReturnsValue)
            throw new InvalidOperationException($"{nameof(GetEntryJump)}: {t.Name} needs the prototype of {e.Name}");
        return t;
    }

    static string Classify(string error)
    {
        string m = error.Length > 10 ? error[10..] : error;
        foreach (var p in new[] { "reads $", "access at", "indexed access", "branch target", "call target", "call into the window", "syscall", "cop0",
                     "unsupported", "load delay", "runs past", "writes gp", "jalr with", "branch and link", "branch in a delay" })
            if (m.StartsWith(p))
                return p.TrimEnd('$', ' ');
        return m;
    }

    // Window functions whose calls can load another overlay before they return.
    static void WriteOverlayReturns(Game game, Dictionary<string, Translation> done, string output)
    {
        var callees = done.ToDictionary(kv => kv.Key, kv => kv.Value.Callees.ToList());
        string[] loaders = ["UpdateFileRequests", "OnOverlayLoaded", "RequestDataBinFile"];
        var text = new StringBuilder("function\toverlay\treaches\tpath\n");
        foreach (var f in game.Functions.Where(f => f.Overlay >= 0 && done.ContainsKey(f.Name)))
        {
            foreach (var target in loaders)
            {
                var path = FindPath(callees, f.Name, target);
                if (path != null)
                    text.Append($"{f.Name}\t{f.Overlay}\t{target}\t{string.Join(" > ", path)}\n");
            }
        }
        WriteIfChanged(Path.Combine(output, "overlay_returns.tsv"), text.ToString());
    }

    static List<string>? FindPath(Dictionary<string, List<string>> callees, string from, string to)
    {
        var prev = new Dictionary<string, string?> { [from] = null };
        var queue = new Queue<string>([from]);
        while (queue.Count > 0)
        {
            string n = queue.Dequeue();
            if (n == to)
            {
                var path = new List<string>();
                for (string? p = n; p != null; p = prev[p])
                    path.Add(p);
                path.Reverse();
                return path;
            }
            foreach (var c in callees.GetValueOrDefault(n) ?? [])
                if (prev.TryAdd(c, n))
                    queue.Enqueue(c);
        }
        return null;
    }

    public static void WriteIfChanged(string path, string text)
    {
        if (!File.Exists(path) || File.ReadAllText(path) != text)
            File.WriteAllText(path, text);
    }

    // vectors.bin: see src/replay.cpp for the layout.
    public static int Pack(Game game, string output, string[] runs)
    {
        var byKey = new Dictionary<(uint, uint), Function>();
        foreach (var f in game.Functions)
        {
            uint hash = f.Overlay < 0 ? Fnv(game.Exe, (long)f.GameStart - Game.ExeStart + 0x800)
                : Fnv(game.OverlayFiles[f.Overlay], f.GameStart - Game.WindowStart);
            byKey.TryAdd((f.GameStart, hash), f);
        }
        var exeByStart = game.Functions.Where(f => f.Overlay < 0).ToDictionary(f => f.GameStart);
        Directory.CreateDirectory(output);
        using var stream = File.Create(Path.Combine(output, "vectors.bin"));
        using var w = new BinaryWriter(stream);
        w.Write(0x56544D53u);   // "SMTV"
        w.Write(1u);
        int count = 0, unknown = 0;
        for (int run = 0; run < runs.Length; run++)
        {
            using var file = File.OpenRead(Path.Combine(runs[run], "vectors.jsonl.gz"));
            using var gz = new GZipStream(file, CompressionMode.Decompress);
            using var reader = new StreamReader(gz);
            for (string? line; (line = reader.ReadLine()) != null;)
            {
                using var doc = JsonDocument.Parse(line);
                var v = doc.RootElement;
                uint entry = Hex(v.GetProperty("entry")), hash = Hex(v.GetProperty("hash"));
                if (!byKey.TryGetValue((entry, hash), out var f) && !exeByStart.TryGetValue(entry, out f))
                {
                    unknown++;
                    continue;
                }
                uint flags = 0;
                if (v.GetProperty("io").GetInt64() > 0) flags |= 1;
                if (v.GetProperty("bios").GetArrayLength() > 0) flags |= 2;
                if (v.GetProperty("interrupts").GetInt64() > 0) flags |= 4;
                if (v.GetProperty("syscalls").GetInt64() > 0) flags |= 8;
                if (v.GetProperty("driver").GetBoolean()) flags |= 16;
                if (v.GetProperty("isr").GetBoolean()) flags |= 32;
                string check = v.GetProperty("check").GetString() ?? "";
                flags |= check == "pass" ? 64u : check.StartsWith("skipped") ? 0u : 128u;
                w.Write(f.Start);
                w.Write(entry);
                w.Write(Hex(v.GetProperty("overlay")));
                w.Write(flags);
                w.Write((uint)run);
                w.Write((uint)v.GetProperty("call").GetInt64());
                w.Write(Hex(v.GetProperty("stack_low")));
                foreach (var name in new[] { "regs_in", "regs_out" })
                    foreach (var r in v.GetProperty(name).EnumerateArray())
                        w.Write(Hex(r));
                foreach (var name in new[] { "gte_in", "gte_out" })
                    foreach (var r in v.GetProperty(name).EnumerateArray())
                        w.Write(Hex(r));
                var reads = v.GetProperty("reads");
                var writes = v.GetProperty("writes");
                w.Write((uint)reads.GetArrayLength());
                w.Write((uint)writes.GetArrayLength());
                foreach (var chunk in reads.EnumerateArray().Concat(writes.EnumerateArray()))
                {
                    var c = chunk.EnumerateArray().ToArray();
                    byte[] bytes = Convert.FromHexString(c[2].GetString()!);
                    w.Write(Hex(c[0]));
                    w.Write((uint)bytes.Length);
                    w.Write(bytes);
                    for (int pad = bytes.Length; pad % 4 != 0; pad++)
                        w.Write((byte)0);
                }
                count++;
            }
        }
        Console.WriteLine($"pack: {count} vectors from {runs.Length} runs, {unknown} match no function");
        return 0;
    }

    static uint Hex(JsonElement e) => Convert.ToUInt32(e.GetString(), 16);

    static uint Fnv(byte[] data, long offset)
    {
        uint hash = 2166136261;
        for (int i = 0; i < 32; i++)
        {
            long p = offset + i;
            hash ^= p >= 0 && p < data.Length ? data[p] : 0u;
            hash *= 16777619;
        }
        return hash;
    }
}
