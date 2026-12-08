// Counts the pixels of one colour inside rectangles of PNG images (8-bit RGB or RGBA, as kichijoji's --dump-screen
// writes them).
//
//     pngcount RRGGBB|REFERENCE.png X,Y,W,H[/X,Y,W,H...] MAX IMAGE...
//         Prints each image with any such pixel and its count, then the total. A negative X counts from the right edge.
//         With a reference image, counts the pixels whose colour differs from the reference's. Exits 1 when an image
//         has more than MAX.
using System.Buffers.Binary;
using System.IO.Compression;

if (args.Length < 4)
{
    Console.Error.WriteLine("usage: pngcount RRGGBB|REFERENCE.png X,Y,W,H[/X,Y,W,H...] MAX IMAGE... (see tools/pngcount.cs)");
    return 2;
}
var reference = args[0].EndsWith(".png", StringComparison.OrdinalIgnoreCase) ? ReadPng(args[0]) : default;
int colour = reference.Pixels == null ? Convert.ToInt32(args[0], 16) : 0;
var rects = args[1].Split('/').Select(r => r.Split(',').Select(int.Parse).ToArray()).ToArray();
int max = int.Parse(args[2]);
long total = 0;
bool over = false;
foreach (var path in args.Skip(3))
{
    var (width, height, channels, pixels) = ReadPng(path);
    if (reference.Pixels != null && (reference.Width != width || reference.Height != height))
    {
        Console.WriteLine($"{Path.GetFileName(path)} {width}x{height}, reference {reference.Width}x{reference.Height}");
        over = true;
        continue;
    }
    int count = 0;
    foreach (var r in rects)
    {
        int left = r[0] < 0 ? width + r[0] : r[0];
        for (int y = Math.Max(r[1], 0); y < Math.Min(r[1] + r[3], height); y++)
            for (int x = Math.Max(left, 0); x < Math.Min(left + r[2], width); x++)
            {
                int i = (y * width + x) * channels;
                int rgb = pixels[i] << 16 | pixels[i + 1] << 8 | pixels[i + 2];
                if (reference.Pixels == null ? rgb == colour : rgb != GetRgb(reference, x, y))
                    count++;
            }
    }
    if (count > 0)
        Console.WriteLine($"{Path.GetFileName(path)} {count}");
    total += count;
    over |= count > max;
}
Console.WriteLine($"total {total} in {args.Length - 3} images");
return over ? 1 : 0;

static int GetRgb((int Width, int Height, int Channels, byte[] Pixels) image, int x, int y)
{
    int i = (y * image.Width + x) * image.Channels;
    return image.Pixels[i] << 16 | image.Pixels[i + 1] << 8 | image.Pixels[i + 2];
}

// The image's pixels after PNG's row filters, `channels` bytes each.
static (int Width, int Height, int Channels, byte[] Pixels) ReadPng(string path)
{
    var file = File.ReadAllBytes(path);
    int width = 0, height = 0, channels = 0;
    using var data = new MemoryStream();
    for (int at = 8; at + 8 <= file.Length;)
    {
        int length = BinaryPrimitives.ReadInt32BigEndian(file.AsSpan(at));
        string type = System.Text.Encoding.ASCII.GetString(file, at + 4, 4);
        var body = file.AsSpan(at + 8, length);
        if (type == "IHDR")
        {
            width = BinaryPrimitives.ReadInt32BigEndian(body);
            height = BinaryPrimitives.ReadInt32BigEndian(body[4..]);
            if (body[8] != 8 || body[9] is not (2 or 6) || body[12] != 0)
                throw new InvalidDataException($"{path}: not an 8-bit RGB or RGBA image without interlace");
            channels = body[9] == 2 ? 3 : 4;
        }
        else if (type == "IDAT")
            data.Write(body);
        at += 12 + length;
    }
    data.Position = 0;
    using var inflate = new ZLibStream(data, CompressionMode.Decompress);
    int stride = width * channels;
    var raw = new byte[(stride + 1) * height];
    inflate.ReadExactly(raw);
    var pixels = new byte[stride * height];
    for (int y = 0; y < height; y++)
    {
        byte filter = raw[y * (stride + 1)];
        for (int x = 0; x < stride; x++)
        {
            int a = x >= channels ? pixels[y * stride + x - channels] : 0;
            int b = y > 0 ? pixels[(y - 1) * stride + x] : 0;
            int c = x >= channels && y > 0 ? pixels[(y - 1) * stride + x - channels] : 0;
            int predict = filter switch
            {
                1 => a,
                2 => b,
                3 => (a + b) / 2,
                4 => Paeth(a, b, c),
                _ => 0,
            };
            pixels[y * stride + x] = (byte)(raw[y * (stride + 1) + 1 + x] + predict);
        }
    }
    return (width, height, channels, pixels);
}

static int Paeth(int a, int b, int c)
{
    int p = a + b - c, pa = Math.Abs(p - a), pb = Math.Abs(p - b), pc = Math.Abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}
