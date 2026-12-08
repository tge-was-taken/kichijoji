// Per pixel comparison of two VRAM dumps (1024x512 little-endian 16-bit pixels: Redux's vram-NN.bin, kichijoji's
// --dump-frame vram-N.bin).
//
//     framediff REFERENCE PORT X,Y,W,H OUT [MAX [SKIP]]
//         Counts the pixels of rectangle X,Y,W,H (the display) and of all of VRAM whose 15-bit color differs (the
//         mask bit is ignored) and writes OUT/reference.png, OUT/port.png and OUT/diff.png for the rectangle; diff.png
//         shows equal pixels as dark gray reference and different ones in red. Prints the 16x16 blocks with the most
//         differences. Exits 1 when more than MAX pixels of VRAM differ. SKIP lists VRAM rectangles X,Y,W,H separated
//         by '/' whose pixels are not compared.
using System.Buffers.Binary;
using System.IO.Compression;

if (args.Length is < 4 or > 6)
{
    Console.Error.WriteLine("usage: framediff REFERENCE PORT X,Y,W,H OUT [MAX [SKIP]] (see tools/framediff.cs)");
    return 2;
}
const int vramWidth = 1024, vramHeight = 512;
var reference = ReadVram(args[0]);
var port = ReadVram(args[1]);
var parts = args[2].Split(',').Select(int.Parse).ToArray();
int rx = parts[0], ry = parts[1], rw = parts[2], rh = parts[3];
string outDir = args[3];
int maxDiff = args.Length >= 5 ? int.Parse(args[4]) : int.MaxValue;
var skip = new bool[vramWidth * vramHeight];
foreach (var rect in args.Length == 6 ? args[5].Split('/', StringSplitOptions.RemoveEmptyEntries) : [])
{
    var r = rect.Split(',').Select(int.Parse).ToArray();
    for (int y = r[1]; y < r[1] + r[3]; y++)
        for (int x = r[0]; x < r[0] + r[2]; x++)
            skip[(y & (vramHeight - 1)) * vramWidth + (x & (vramWidth - 1))] = true;
}
Directory.CreateDirectory(outDir);

int vramDiff = 0;
for (int i = 0; i < reference.Length; i++)
    if (!skip[i] && ((reference[i] ^ port[i]) & 0x7FFF) != 0)
        vramDiff++;

int rectDiff = 0;
var blocks = new Dictionary<(int, int), int>();
var refRgb = new byte[rw * rh * 3];
var portRgb = new byte[rw * rh * 3];
var diffRgb = new byte[rw * rh * 3];
for (int y = 0; y < rh; y++)
{
    for (int x = 0; x < rw; x++)
    {
        int vx = (rx + x) & (vramWidth - 1), vy = (ry + y) & (vramHeight - 1);
        ushort a = reference[vy * vramWidth + vx], b = port[vy * vramWidth + vx];
        int o = (y * rw + x) * 3;
        PutRgb(refRgb, o, a);
        PutRgb(portRgb, o, b);
        if (!skip[vy * vramWidth + vx] && ((a ^ b) & 0x7FFF) != 0)
        {
            rectDiff++;
            blocks[(x / 16, y / 16)] = blocks.GetValueOrDefault((x / 16, y / 16)) + 1;
            diffRgb[o] = 255;
        }
        else
        {
            byte gray = (byte)((refRgb[o] + refRgb[o + 1] + refRgb[o + 2]) / 12);
            diffRgb[o] = diffRgb[o + 1] = diffRgb[o + 2] = gray;
        }
    }
}
WritePng(Path.Combine(outDir, "reference.png"), rw, rh, refRgb);
WritePng(Path.Combine(outDir, "port.png"), rw, rh, portRgb);
WritePng(Path.Combine(outDir, "diff.png"), rw, rh, diffRgb);
Console.WriteLine($"display {rx},{ry} {rw}x{rh}: {rectDiff} of {rw * rh} pixels differ ({100.0 * rectDiff / (rw * rh):F3}%)");
Console.WriteLine($"vram: {vramDiff} of {vramWidth * vramHeight} pixels differ ({100.0 * vramDiff / (vramWidth * vramHeight):F3}%)");
foreach (var ((bx, by), count) in blocks.OrderByDescending(pair => pair.Value).Take(12))
    Console.WriteLine($"block {bx * 16},{by * 16}: {count}");
return vramDiff > maxDiff ? 1 : 0;

static ushort[] ReadVram(string path)
{
    var bytes = File.ReadAllBytes(path);
    if (bytes.Length != vramWidth * vramHeight * 2)
        throw new InvalidDataException($"{nameof(ReadVram)}: {path} is {bytes.Length} bytes, not {vramWidth * vramHeight * 2}");
    var pixels = new ushort[vramWidth * vramHeight];
    for (int i = 0; i < pixels.Length; i++)
        pixels[i] = BinaryPrimitives.ReadUInt16LittleEndian(bytes.AsSpan(i * 2));
    return pixels;
}

static void PutRgb(byte[] rgb, int offset, ushort pixel)
{
    rgb[offset] = (byte)((pixel & 31) << 3);
    rgb[offset + 1] = (byte)(((pixel >> 5) & 31) << 3);
    rgb[offset + 2] = (byte)(((pixel >> 10) & 31) << 3);
}

static void WritePng(string path, int width, int height, byte[] rgb)
{
    var raw = new MemoryStream();
    using (var zlib = new ZLibStream(raw, CompressionLevel.Optimal, leaveOpen: true))
    {
        for (int y = 0; y < height; y++)
        {
            zlib.WriteByte(0);
            zlib.Write(rgb, y * width * 3, width * 3);
        }
    }
    var header = new byte[13];
    BinaryPrimitives.WriteInt32BigEndian(header, width);
    BinaryPrimitives.WriteInt32BigEndian(header.AsSpan(4), height);
    header[8] = 8;
    header[9] = 2;
    using var file = File.Create(path);
    file.Write([0x89, (byte)'P', (byte)'N', (byte)'G', 13, 10, 26, 10]);
    WriteChunk(file, "IHDR", header);
    WriteChunk(file, "IDAT", raw.ToArray());
    WriteChunk(file, "IEND", []);
}

static void WriteChunk(Stream stream, string type, byte[] data)
{
    var buffer = new byte[4];
    BinaryPrimitives.WriteInt32BigEndian(buffer, data.Length);
    stream.Write(buffer);
    var typed = new byte[4 + data.Length];
    for (int i = 0; i < 4; i++)
        typed[i] = (byte)type[i];
    data.CopyTo(typed, 4);
    stream.Write(typed);
    BinaryPrimitives.WriteUInt32BigEndian(buffer, ComputeCrc32(typed));
    stream.Write(buffer);
}

static uint ComputeCrc32(byte[] data)
{
    uint crc = 0xFFFFFFFF;
    foreach (byte value in data)
    {
        crc ^= value;
        for (int k = 0; k < 8; k++)
            crc = (crc & 1) != 0 ? (crc >> 1) ^ 0xEDB88320 : crc >> 1;
    }
    return ~crc;
}
