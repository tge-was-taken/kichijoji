// Compares two 44100 Hz 16-bit stereo WAV files: Redux's -wavdump and kichijoji's --dump-audio.
//
//     audiodiff profile WAV [FROM]
//         Prints the RMS and peak level per half second, and the first sample at or after FROM seconds whose level
//         reaches 1/64 of full scale (the onset).
//     audiodiff compare REFERENCE PORT REF_FROM PORT_FROM SECONDS [MAX_PERCENT]
//         Finds the onset at or after REF_FROM in REFERENCE and PORT_FROM in PORT, aligns the two by the
//         cross-correlation peak within 2048 samples of the onsets, and compares SECONDS from the reference onset:
//         the RMS of the difference relative to the RMS of the reference (percent and dB), the peak difference and the
//         correlation, per second and in total. Exits 1 when the total relative error exceeds MAX_PERCENT.
using System.Buffers.Binary;

const int rate = 44100;
const int onsetLevel = 32768 / 64;
const int searchSamples = 2048;

if (args.Length >= 2 && args[0] == "profile")
{
    var wav = ReadWav(args[1]);
    double from = args.Length > 2 ? double.Parse(args[2]) : 0;
    int half = rate / 2;
    for (int i = 0; i < wav.Length / 2; i += half)
    {
        var (rms, peak) = Measure(wav, i, Math.Min(half, wav.Length / 2 - i));
        Console.Write($"{i / (double)rate,7:F1} {rms,7:F0} {peak,6}" + ((i / half) % 4 == 3 ? "\n" : " | "));
    }
    Console.WriteLine();
    int onset = FindOnset(wav, (int)(from * rate));
    Console.WriteLine(onset < 0 ? "no onset" : $"onset {onset} ({onset / (double)rate:F4} s)");
    return 0;
}
if (args.Length is 6 or 7 && args[0] == "compare")
{
    var reference = ReadWav(args[1]);
    var port = ReadWav(args[2]);
    int refOnset = FindOnset(reference, (int)(double.Parse(args[3]) * rate));
    int portOnset = FindOnset(port, (int)(double.Parse(args[4]) * rate));
    int length = (int)(double.Parse(args[5]) * rate);
    double maxPercent = args.Length == 7 ? double.Parse(args[6]) : double.MaxValue;
    if (refOnset < 0 || portOnset < 0)
    {
        Console.Error.WriteLine($"no onset: reference {refOnset}, port {portOnset}");
        return 1;
    }
    // Lag of the port against the reference: port sample refOnset + k + lag lines up with reference sample refOnset + k.
    int window = Math.Min(length, rate);
    int bestLag = 0;
    double best = double.MinValue;
    for (int lag = portOnset - refOnset - searchSamples; lag <= portOnset - refOnset + searchSamples; lag++)
    {
        double sum = 0;
        for (int k = 0; k < window; k++)
        {
            int p = refOnset + k + lag;
            if (p < 0 || p >= port.Length / 2)
                continue;
            sum += (double)reference[(refOnset + k) * 2] * port[p * 2] + (double)reference[(refOnset + k) * 2 + 1] * port[p * 2 + 1];
        }
        if (sum > best)
        {
            best = sum;
            bestLag = lag;
        }
    }
    Console.WriteLine($"onsets: reference {refOnset} ({refOnset / (double)rate:F4} s), port {portOnset} ({portOnset / (double)rate:F4} s); " +
        $"aligned lag {bestLag} (onset difference {portOnset - refOnset})");
    double totalDiff = 0, totalRef = 0, totalPort = 0, totalCross = 0;
    int totalPeak = 0;
    for (int second = 0; second * rate < length; second++)
    {
        double diff = 0, energy = 0, portEnergy = 0, cross = 0;
        int peak = 0;
        int end = Math.Min(length, (second + 1) * rate);
        for (int k = second * rate; k < end; k++)
            for (int c = 0; c < 2; c++)
            {
                int r = reference[(refOnset + k) * 2 + c];
                int pi = (refOnset + k + bestLag) * 2 + c;
                int p = pi >= 0 && pi < port.Length ? port[pi] : 0;
                diff += (double)(r - p) * (r - p);
                energy += (double)r * r;
                portEnergy += (double)p * p;
                cross += (double)r * p;
                peak = Math.Max(peak, Math.Abs(r - p));
            }
        Console.WriteLine($"second {second}: error {GetPercent(diff, energy),6:F2}% ({GetDecibels(diff, energy),6:F1} dB), peak {peak,5}, " +
            $"level ref {Math.Sqrt(energy / ((end - second * rate) * 2.0)),6:F0} port {Math.Sqrt(portEnergy / ((end - second * rate) * 2.0)),6:F0}, " +
            $"correlation {cross / Math.Sqrt(energy * portEnergy + 1e-9):F4}");
        totalDiff += diff;
        totalRef += energy;
        totalPort += portEnergy;
        totalCross += cross;
        totalPeak = Math.Max(totalPeak, peak);
    }
    double percent = GetPercent(totalDiff, totalRef);
    Console.WriteLine($"total: error {percent:F2}% ({GetDecibels(totalDiff, totalRef):F1} dB), peak {totalPeak}, " +
        $"correlation {totalCross / Math.Sqrt(totalRef * totalPort + 1e-9):F4}");
    return percent > maxPercent ? 1 : 0;
}
Console.Error.WriteLine("usage: audiodiff profile WAV [FROM] | compare REFERENCE PORT REF_FROM PORT_FROM SECONDS [MAX_PERCENT]");
return 2;

static double GetPercent(double diff, double energy) => 100 * Math.Sqrt(diff / Math.Max(energy, 1));
static double GetDecibels(double diff, double energy) => 10 * Math.Log10(Math.Max(diff, 1) / Math.Max(energy, 1));

static (double Rms, int Peak) Measure(short[] wav, int first, int count)
{
    double sum = 0;
    int peak = 0;
    for (int i = first * 2; i < (first + count) * 2; i++)
    {
        sum += (double)wav[i] * wav[i];
        peak = Math.Max(peak, Math.Abs((int)wav[i]));
    }
    return (Math.Sqrt(sum / Math.Max(count * 2, 1)), peak);
}

static int FindOnset(short[] wav, int from)
{
    for (int i = Math.Max(from, 0) * 2; i < wav.Length; i++)
        if (Math.Abs((int)wav[i]) >= onsetLevel)
            return i / 2;
    return -1;
}

// The samples of a 16-bit stereo WAV file, interleaved left and right.
static short[] ReadWav(string path)
{
    var bytes = File.ReadAllBytes(path);
    if (bytes.Length < 12 || BinaryPrimitives.ReadUInt32BigEndian(bytes) != 0x52494646 || BinaryPrimitives.ReadUInt32BigEndian(bytes.AsSpan(8)) != 0x57415645)
        throw new InvalidDataException($"{nameof(ReadWav)}: {path} is not a WAV file");
    int position = 12;
    while (position + 8 <= bytes.Length)
    {
        uint id = BinaryPrimitives.ReadUInt32BigEndian(bytes.AsSpan(position));
        int size = (int)Math.Min(BinaryPrimitives.ReadUInt32LittleEndian(bytes.AsSpan(position + 4)), (uint)(bytes.Length - position - 8));
        if (id == 0x666D7420)
        {
            var format = bytes.AsSpan(position + 8);
            if (BinaryPrimitives.ReadUInt16LittleEndian(format[2..]) != 2 || BinaryPrimitives.ReadUInt32LittleEndian(format[4..]) != rate ||
                BinaryPrimitives.ReadUInt16LittleEndian(format[14..]) != 16)
                throw new InvalidDataException($"{nameof(ReadWav)}: {path} is not 44100 Hz 16-bit stereo");
        }
        else if (id == 0x64617461)
        {
            var samples = new short[size / 2];
            for (int i = 0; i < samples.Length; i++)
                samples[i] = BinaryPrimitives.ReadInt16LittleEndian(bytes.AsSpan(position + 8 + i * 2));
            return samples;
        }
        position += 8 + size + (size & 1);
    }
    throw new InvalidDataException($"{nameof(ReadWav)}: {path} has no data chunk");
}
