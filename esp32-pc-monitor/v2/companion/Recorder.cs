using System.Text;
using System.Text.Json;

namespace P4Deck;

/// Records the board's live screen stream (see firmware stream.c) for making videos.
///
/// A recording is a folder under C:\ProgramData\P4Deck\recordings\ with:
///   frames.bin    records of [u32 length][i64 PC time, ms since the Unix epoch][VID message]
///   events.jsonl  {"t": PC ms, "src": "board"|"pc", "text": ...}: the board's log lines (sent
///                 over the link) and the companion's own log lines
/// Frames are decoded here as they arrive, only to check them: a frame whose checksum doesn't
/// match (a lost report) makes the companion ask the board for a fresh keyframe.
sealed class Recorder
{
    public static Recorder? Active { get; private set; }
    public string Dir { get; }
    readonly FileStream _frames;
    readonly StreamWriter _events;
    readonly object _lock = new();
    ushort[]? _cur;
    bool _synced;
    public int Frames, Damaged;
    string _boardPartial = "";

    Recorder(string dir)
    {
        Dir = dir;
        Directory.CreateDirectory(dir);
        _frames = new FileStream(Path.Combine(dir, "frames.bin"), FileMode.Create, FileAccess.Write, FileShare.Read, 1 << 20);
        _events = new StreamWriter(Path.Combine(dir, "events.jsonl"), false, new UTF8Encoding(false)) { AutoFlush = true };
    }

    static long Now() => DateTimeOffset.UtcNow.ToUnixTimeMilliseconds();

    public static Recorder Start()
    {
        Active?.Stop();
        var r = new Recorder(Path.Combine(Config.Dir, "recordings", DateTime.Now.ToString("yyyyMMdd-HHmmss")));
        Active = r;
        return r;
    }

    public void Stop()
    {
        lock (_lock)
        {
            if (Active == this) Active = null;
            _frames.Flush();
            _frames.Dispose();
            _events.Dispose();
        }
    }

    public void Event(string src, string text)
    {
        lock (_lock)
        {
            if (Active != this) return;
            _events.WriteLine(JsonSerializer.Serialize(new { t = Now(), src, text }));
        }
    }

    public void BoardLog(byte[] m)
    {
        var text = _boardPartial + Encoding.UTF8.GetString(m, 3, m.Length - 3);
        var lines = text.Split('\n');
        _boardPartial = lines[^1];
        foreach (var l in lines[..^1])
        {
            var s = StripAnsi(l).TrimEnd('\r');
            if (s.Length > 0) Event("board", s);
        }
    }

    static string StripAnsi(string s) => System.Text.RegularExpressions.Regex.Replace(s, @"\x1b\[[0-9;]*m", "");

    /// Store a VID message; returns false when it doesn't decode to the frame the board sent.
    public bool Frame(byte[] m)
    {
        lock (_lock)
        {
            if (Active != this) return true;
            _frames.Write(BitConverter.GetBytes(m.Length));
            _frames.Write(BitConverter.GetBytes(Now()));
            _frames.Write(m);
            Frames++;
        }
        bool ok = Check(m);
        if (!ok) Damaged++;
        return ok;
    }

    bool Check(byte[] m)
    {
        if (m.Length < 17) return false;
        bool key = (m[3] & 1) != 0;
        int w = m[8] | m[9] << 8, h = m[10] | m[11] << 8;
        uint sum = BitConverter.ToUInt32(m, 12);
        int nt = m[16];
        int i = 17 + nt * 9;
        if (key || _cur == null || _cur.Length != w * h) { _cur = new ushort[w * h]; _synced = key; }
        if (!_synced) return true;                        // waiting for a keyframe; nothing to check
        var cur = _cur;
        int px = 0;
        uint s = 0;
        try
        {
            while (i + 1 < m.Length)
            {
                int tok = m[i] | m[i + 1] << 8; i += 2;
                int n = tok & 0x3FFF;
                switch (tok >> 14)
                {
                    case 0: for (int k = 0; k < n; k++) s += cur[px + k]; px += n; break;
                    case 1:
                        for (int k = 0; k < n; k++) { ushort v = (ushort)(m[i] | m[i + 1] << 8); i += 2; cur[px++] = v; s += v; }
                        break;
                    case 2:
                    {
                        ushort v = (ushort)(m[i] | m[i + 1] << 8); i += 2;
                        for (int k = 0; k < n; k++) cur[px++] = v;
                        s += (uint)(v * n);
                        break;
                    }
                    default: _synced = false; return false;
                }
            }
        }
        catch (IndexOutOfRangeException) { _synced = false; return false; }
        if (px != w * h || s != sum) { _synced = false; return false; }
        return true;
    }
}
