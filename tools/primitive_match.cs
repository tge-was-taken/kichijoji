// Matches the primitives of consecutive game frames in an kichijoji --dump-primitives log, to measure how stable primitive
// identity is for frame interpolation.
//
//     primitive_match LOG [FIRST [LAST]] [--frames] [--gap=N] [--packet=D,D...]
//         Pairs each GP0 draw command of frame N with one of frame N-gap (default 1) by its list's position in the
//         frame, its ordering table slot (entries from the list start) and its position among the slot's commands,
//         with the same command code. --packet pairs by packet address instead: the same command of the packet at
//         the address plus the first D (bytes, signed) that has one, so D gives the distance of double buffers.
//         --texture pairs by texture instead: the nearest unpaired command with the same code, texture page, CLUT and
//         UVs (untextured: the same code); "ambiguous" counts pairs whose second nearest candidate was within 4 pixels.
//
//     primitive_match LOG [FIRST [LAST]] --world
//         Takes each 3D polygon's points before projection back to world space by the frame's view (GsWSMATRIX) and
//         pairs it with the polygon of frame N-1 with the same texture and the nearest world points. Prints the share
//         whose farthest point is within 1, 4 and 16 world units, and the share of frame N-1's polygons left unpaired.
//
//     primitive_match LOG --coverage=FRAME OUT.pgm
//         Fills the 3D polygons of FRAME into a 640x240 picture centred on the draw offset, writes it, and prints the
//         share of covered pixels in the view window's rows (y -54..65) by column band from the centre. Prints per kind (3D polygons, 2D polygons, rectangles, lines, fills) the count,
//         the share paired, the share of pairs unmoved, moved by at most 32 pixels and moved further, and the packet
//         address deltas of the pairs. --frames adds a line per frame.
using System.Globalization;

if (args.Length < 1)
{
    Console.Error.WriteLine("usage: primitive_match LOG [FIRST [LAST]] [--frames] [--gap=N] (see tools/primitive_match.cs)");
    return 2;
}
var positional = args.Where(a => !a.StartsWith("--")).ToArray();
bool perFrame = args.Contains("--frames");
int gap = int.Parse(args.FirstOrDefault(a => a.StartsWith("--gap="))?[6..] ?? "1");
string? coverageArg = args.FirstOrDefault(a => a.StartsWith("--coverage="));
uint first = positional.Length > 1 && coverageArg == null ? uint.Parse(positional[1]) : 0;
uint last = positional.Length > 2 ? uint.Parse(positional[2]) : uint.MaxValue;
bool byTexture = args.Contains("--texture");
int ambiguous = 0;
long[]? packetDeltas = args.FirstOrDefault(a => a.StartsWith("--packet="))?[9..].Split(',').Select(long.Parse).ToArray();

var frames = ReadFrames(positional[0]);
if (args.Contains("--world"))
{
    MatchWorld(frames, first, last);
    return 0;
}
if (coverageArg != null)
{
    uint frame = uint.Parse(coverageArg[11..]);
    WriteCoverage(frames.First(f => f.Number == frame).Prims, positional[1]);
    return 0;
}
var totals = new Dictionary<Kind, Stats>();
var deltas = new Dictionary<long, int>();
for (int i = gap; i < frames.Count; ++i)
{
    var (number, now) = frames[i];
    if (number < first || number > last)
        continue;
    var before = packetDeltas == null ? frames[i - gap].Prims.ToDictionary(p => p.Key)
        : frames[i - gap].Prims.ToDictionary(p => p.PacketKey);
    var byTex = frames[i - gap].Prims.GroupBy(p => p.TexKey).ToDictionary(g => g.Key, g => g.ToList());
    var frameStats = new Dictionary<Kind, Stats>();
    foreach (var prim in now)
    {
        var stats = Get(totals, prim.Kind);
        var local = Get(frameStats, prim.Kind);
        stats.Count++; local.Count++;
        if (prim.Points.Length > 0 && (prim.Points.All(p => p.X < -144) || prim.Points.All(p => p.X > 144)))
            stats.Outside++;
        foreach (var (x, y) in prim.Points)
        {
            stats.MinX = Math.Min(stats.MinX, x); stats.MaxX = Math.Max(stats.MaxX, x);
            stats.MinY = Math.Min(stats.MinY, y); stats.MaxY = Math.Max(stats.MaxY, y);
        }
        Prim? old = null;
        if (byTexture)
        {
            if (byTex.TryGetValue(prim.TexKey, out var candidates) && candidates.Count > 0)
            {
                var ranked = candidates.Where(c => c.Points.Length == prim.Points.Length)
                    .OrderBy(c => GetMove(prim, c)).Take(2).ToList();
                if (ranked.Count > 0)
                {
                    old = ranked[0];
                    candidates.Remove(old);
                    if (ranked.Count > 1 && GetMove(prim, ranked[1]) <= GetMove(prim, old) + 4)
                        ++ambiguous;
                }
            }
        }
        else if (packetDeltas == null)
            before.TryGetValue(prim.Key, out old);
        else
            foreach (long d in packetDeltas)
                if (before.TryGetValue(prim.PacketKey - (d << 8), out old))
                    break;
        if (old == null || old.Code != prim.Code || old.Points.Length != prim.Points.Length)
            continue;
        stats.Paired++; local.Paired++;
        int move = GetMove(prim, old);
        if (old.TexKey != prim.TexKey) { stats.Retextured++; local.Retextured++; }
        stats.Moves[move] = stats.Moves.GetValueOrDefault(move) + 1;
        if (move == 0) { stats.Still++; local.Still++; }
        else if (move <= 32) { stats.Near++; local.Near++; }
        else { stats.Far++; local.Far++; }
        long delta = (long)prim.Packet - old.Packet;
        deltas[delta] = deltas.GetValueOrDefault(delta) + 1;
    }
    if (perFrame)
        Console.WriteLine($"frame {number}: " + string.Join("  ", frameStats.OrderBy(k => k.Key).Select(k => $"{k.Key} {k.Value}")));
}
Console.WriteLine("kind      count  paired  still  near  far  retextured  (shares of count; the rest of paired)  moves");
foreach (var (kind, s) in totals.OrderBy(k => k.Key))
    Console.WriteLine($"{kind,-8} {s.Count,7} {Share(s.Paired, s.Count),6} {Share(s.Still, s.Paired),6} {Share(s.Near, s.Paired),5} {Share(s.Far, s.Paired),5} {Share(s.Retextured, s.Paired),6}  "
        + string.Join(" ", s.Moves.Where(m => m.Key > 0).OrderByDescending(m => m.Value).Take(6).Select(m => $"{m.Key}:{Share(m.Value, s.Paired)}")));
Console.WriteLine("extent (vertex x and y, draw offset not applied): " + string.Join(", ",
    totals.OrderBy(k => k.Key).Select(k => $"{k.Key} x {k.Value.MinX}..{k.Value.MaxX} y {k.Value.MinY}..{k.Value.MaxY} wholly past x 144: {k.Value.Outside}")));
int pairs = deltas.Values.Sum();
Console.WriteLine("packet address delta of pairs: " + string.Join(", ",
    deltas.OrderByDescending(d => d.Value).Take(6).Select(d => $"{d.Key:+#;-#;0} {Share(d.Value, pairs)}")));
if (byTexture)
    Console.WriteLine($"ambiguous pairs: {ambiguous}");
return 0;

static void MatchWorld(List<(uint Number, List<Prim> Prims)> frames, uint first, uint last)
{
    int close = 0;
    int count = 0, missing = 0, unpairedBefore = 0, beforeCount = 0;
    var bands = new int[4];
    for (int i = 1; i < frames.Count; ++i)
    {
        if (frames[i].Number < first || frames[i].Number > last)
            continue;
        var now = frames[i].Prims.Where(p => p.Kind == Kind.poly3d && p.World != null).ToList();
        var before = frames[i - 1].Prims.Where(p => p.Kind == Kind.poly3d && p.World != null).ToList();
        missing += frames[i].Prims.Count(p => p.Kind == Kind.poly3d && p.World == null);
        var byTexture = before.GroupBy(p => p.TexKey).ToDictionary(g => g.Key, g => g.ToList());
        var used = new HashSet<Prim>();
        foreach (var prim in now)
        {
            ++count;
            double best = double.MaxValue, second = double.MaxValue;
            Prim? pick = null;
            if (byTexture.TryGetValue(prim.TexKey, out var candidates))
                foreach (var c in candidates)
                {
                    if (c.World!.Length != prim.World!.Length) continue;
                    double far = 0;
                    for (int v = 0; v < c.World.Length; ++v)
                        far = Math.Max(far, Distance(c.World[v], prim.World[v]));
                    if (far < best) { second = best; best = far; pick = c; }
                    else if (far < second) second = far;
                }
            if (pick != null) used.Add(pick);
            bands[best <= 1 ? 0 : best <= 4 ? 1 : best <= 16 ? 2 : 3]++;
            if (best <= 16 && second <= 32) ++close;
        }
        beforeCount += before.Count;
        unpairedBefore += before.Count(p => !used.Contains(p));
    }
    Console.WriteLine($"3D polygons {count} (and {missing} without points); nearest same-texture polygon of N-1 in world units:");
    Console.WriteLine($"  <=1 {Share(bands[0], count)}, <=4 {Share(bands[1], count)}, <=16 {Share(bands[2], count)}, further or none {Share(bands[3], count)}");
    Console.WriteLine($"pairs within 16 with a second candidate within 32: {Share(close, count)}");
    Console.WriteLine($"N-1 polygons no N polygon picked: {Share(unpairedBefore, beforeCount)} of {beforeCount}");

    static double Distance((double X, double Y, double Z) a, (double X, double Y, double Z) b) =>
        Math.Max(Math.Abs(a.X - b.X), Math.Max(Math.Abs(a.Y - b.Y), Math.Abs(a.Z - b.Z)));
}

static void WriteCoverage(List<Prim> prims, string path)
{
    const int width = 640, height = 240, centerX = 320, centerY = 120;
    var picture = new byte[width * height];
    foreach (var prim in prims.Where(p => p.Kind == Kind.poly3d))
    {
        var p = prim.Points;
        FillTriangle(picture, p[0], p[1], p[2]);
        if (p.Length == 4)
            FillTriangle(picture, p[1], p[3], p[2]);
    }
    for (int x = -144; x < 144; ++x)
    {
        picture[(centerY - 55) * width + centerX + x] = 255;
        picture[(centerY + 66) * width + centerX + x] = 255;
    }
    using (var file = File.Create(path))
    {
        file.Write(System.Text.Encoding.ASCII.GetBytes($"P5 {width} {height} 255\n"));
        file.Write(picture);
    }
    foreach (var (from, to) in new[] { (0, 144), (144, 192), (192, 214), (214, 320) })
    {
        int covered = 0, all = 0;
        for (int y = -54; y <= 65; ++y)
            for (int x = from; x < to; ++x)
                foreach (int sx in new[] { x, -x - 1 })
                {
                    ++all;
                    if (picture[(centerY + y) * width + centerX + sx] != 0)
                        ++covered;
                }
        Console.WriteLine($"|x| {from}..{to - 1}: {Share(covered, all)} covered");
    }

    void FillTriangle(byte[] picture, (int X, int Y) a, (int X, int Y) b, (int X, int Y) c)
    {
        long area = (long)(b.X - a.X) * (c.Y - a.Y) - (long)(b.Y - a.Y) * (c.X - a.X);
        if (area == 0) return;
        int minX = Math.Max(-centerX, Math.Min(a.X, Math.Min(b.X, c.X))), maxX = Math.Min(width - centerX - 1, Math.Max(a.X, Math.Max(b.X, c.X)));
        int minY = Math.Max(-centerY, Math.Min(a.Y, Math.Min(b.Y, c.Y))), maxY = Math.Min(height - centerY - 1, Math.Max(a.Y, Math.Max(b.Y, c.Y)));
        for (int y = minY; y <= maxY; ++y)
            for (int x = minX; x <= maxX; ++x)
            {
                long w0 = (long)(b.X - a.X) * (y - a.Y) - (long)(b.Y - a.Y) * (x - a.X);
                long w1 = (long)(c.X - b.X) * (y - b.Y) - (long)(c.Y - b.Y) * (x - b.X);
                long w2 = (long)(a.X - c.X) * (y - c.Y) - (long)(a.Y - c.Y) * (x - c.X);
                if ((w0 >= 0 && w1 >= 0 && w2 >= 0) || (w0 <= 0 && w1 <= 0 && w2 <= 0))
                    picture[(centerY + y) * width + centerX + x] = 128;
            }
    }
}

static int GetMove(Prim a, Prim b)
{
    int move = 0;
    for (int v = 0; v < a.Points.Length; ++v)
        move = Math.Max(move, Math.Max(Math.Abs(a.Points[v].X - b.Points[v].X), Math.Abs(a.Points[v].Y - b.Points[v].Y)));
    return move;
}

static Stats Get(Dictionary<Kind, Stats> map, Kind kind)
{
    if (!map.TryGetValue(kind, out var stats))
        map[kind] = stats = new Stats();
    return stats;
}

static string Share(int part, int whole) => whole == 0 ? "-" : (100.0 * part / whole).ToString("0.0", CultureInfo.InvariantCulture) + "%";

static List<(uint Number, List<Prim> Prims)> ReadFrames(string path)
{
    var frames = new List<(uint, List<Prim>)>();
    var prims = new List<Prim>();
    var listStart = new Dictionary<ulong, (int Ordinal, uint Start)>();
    var slotCounts = new Dictionary<(int, uint), int>();
    uint lastPacket = 0;
    double[]? view = null;
    int inPacket = 0;
    foreach (var line in File.ReadLines(path))
    {
        var parts = line.Split(' ');
        switch (parts[0])
        {
        case "F":
            var next = parts.Length >= 14 ? parts[2..14].Select(double.Parse).ToArray() : null;
            foreach (var prim in prims)
                prim.ToWorld(view);
            view = next;
            frames.Add((uint.Parse(parts[1]), prims));
            prims = new List<Prim>();
            listStart.Clear();
            slotCounts.Clear();
            break;
        case "L":
            break;
        case "P":
            ulong list = ulong.Parse(parts[1]);
            uint slot = Convert.ToUInt32(parts[2], 16);
            uint packet = Convert.ToUInt32(parts[3], 16);
            int gte = int.Parse(parts[4]);
            int bar = Array.IndexOf(parts, "|");
            var words = parts[5..(bar < 0 ? parts.Length : bar)].Select(w => Convert.ToUInt32(w, 16)).ToArray();
            (double, double, double)[]? camera = bar < 0 ? null : parts[(bar + 1)..].Select(t => t.Split(','))
                .Select(c => (double.Parse(c[0]), double.Parse(c[1]), double.Parse(c[2]))).ToArray();
            if (!listStart.TryGetValue(list, out var entry))
                listStart[list] = entry = (listStart.Count, slot);
            var (kind, points) = Decode(words, gte);
            if (kind == Kind.none)
                break;
            // ClearOTagR links entries downward, so a list starts at its highest entry.
            uint slotIndex = (entry.Start - slot) / 4;
            var slotKey = (entry.Ordinal, slotIndex);
            int index = slotCounts.GetValueOrDefault(slotKey);
            slotCounts[slotKey] = index + 1;
            inPacket = packet == lastPacket ? inPacket + 1 : 0;
            lastPacket = packet;
            prims.Add(new Prim(((long)entry.Ordinal << 48) | ((long)slotIndex << 20) | (uint)index, ((long)packet << 8) | (uint)inPacket,
                words[0] >> 24, kind, points, packet, GetTextureKey(words)) { Camera = camera });
            break;
        }
    }
    return frames;
}

// The code and, for a textured polygon, its UV, CLUT and page words.
static string GetTextureKey(uint[] words)
{
    uint code = words[0] >> 24;
    var key = $"{code:x2}";
    if (code >= 0x20 && code < 0x40 && (code & 4) != 0)
    {
        bool gouraud = (code & 0x10) != 0;
        int count = (code & 8) != 0 ? 4 : 3, at = 1;
        for (int v = 0; v < count; ++v)
        {
            if (gouraud && v > 0) ++at;
            key += $" {words[at + 1]:x8}";
            at += 2;
        }
    }
    else if (code >= 0x60 && code < 0x80 && (code & 4) != 0)
        key += $" {words[2]:x8}";
    return key;
}

// Kind and vertex positions of a GP0 command (offsets not applied); none for state commands.
static (Kind, (int X, int Y)[]) Decode(uint[] words, int gte)
{
    uint code = words[0] >> 24;
    static (int, int) Xy(uint w) => ((int)(w << 21) >> 21, (int)((w >> 16) << 21) >> 21);
    if (code >= 0x20 && code < 0x40)
    {
        bool gouraud = (code & 0x10) != 0, quad = (code & 8) != 0, textured = (code & 4) != 0;
        int count = quad ? 4 : 3, at = 1;
        var points = new (int, int)[count];
        for (int v = 0; v < count; ++v)
        {
            if (gouraud && v > 0) ++at;
            points[v] = Xy(words[at++]);
            if (textured) ++at;
        }
        return (gte > 0 ? Kind.poly3d : Kind.poly2d, points);
    }
    if (code >= 0x40 && code < 0x60)
    {
        bool gouraud = (code & 0x10) != 0;
        var points = new List<(int, int)>();
        for (int at = 1; at < words.Length; ++at)
        {
            if (gouraud && points.Count > 0) ++at;
            if (at >= words.Length || (words[at] & 0xF000F000) == 0x50005000) break;
            points.Add(Xy(words[at]));
        }
        return (Kind.line, points.ToArray());
    }
    if (code >= 0x60 && code < 0x80)
        return (Kind.rect, [Xy(words[1])]);
    if (code == 0x02)
        return (Kind.fill, [Xy(words[1])]);
    return (Kind.none, []);
}

enum Kind { poly3d, poly2d, rect, line, fill, none }

record Prim(long Key, long PacketKey, uint Code, Kind Kind, (int X, int Y)[] Points, uint Packet, string TexKey)
{
    public (double X, double Y, double Z)[]? Camera;
    public (double X, double Y, double Z)[]? World;

    // world = R^T (camera - t) with R in 4.12; the view is the one logged at the frame's end, before its lists.
    public void ToWorld(double[]? view)
    {
        if (view == null || Camera == null || Camera.Any(c => c.Z == 0))
            return;
        World = Camera.Select(c =>
        {
            double x = c.X - view[9], y = c.Y - view[10], z = c.Z - view[11];
            return ((view[0] * x + view[3] * y + view[6] * z) / 4096, (view[1] * x + view[4] * y + view[7] * z) / 4096,
                (view[2] * x + view[5] * y + view[8] * z) / 4096);
        }).ToArray();
    }
}

class Stats
{
    public int Outside;
    public int Count, Paired, Still, Near, Far, Retextured;
    public Dictionary<int, int> Moves = new();
    public int MinX = int.MaxValue, MaxX = int.MinValue, MinY = int.MaxValue, MaxY = int.MinValue;
    public override string ToString() => $"{Count}/{Paired}/{Still}/{Near}/{Far}";
}
