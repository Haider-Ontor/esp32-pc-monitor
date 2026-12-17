using System.Collections.Concurrent;
using System.Text;
using System.Text.Json;
using HidSharp;

namespace P4Deck;

/// Finds the board on USB (vendor HID interface, no COM port), streams stats once a second
/// and executes the board's commands. Reconnects by itself on unplug/replug.
sealed class DeckService
{
    public const int Vid = 0x303A, Pid = 0x4D44;
    const int ReportLen = 65;            // report id byte + 64
    const int Payload = 63;

    public event Action<bool>? ConnectionChanged;
    public bool Connected { get; private set; }

    readonly BlockingCollection<string> _cmds = new();
    readonly CancellationTokenSource _cts = new();
    HidStream? _stream;
    readonly object _wlock = new();

    public void Start()
    {
        var t = new Thread(Worker) { IsBackground = true, Name = "deck" };
        t.SetApartmentState(ApartmentState.MTA);
        t.Start();
        DeviceList.Local.Changed += (_, _) => _cmds.Add("#rescan");
    }

    public void Stop() => _cts.Cancel();
    public void ReloadConfig() => _cmds.Add("#reload");

    /// Screenshots of every page, taken by the board itself, saved as PNG in ShotDir.
    /// Also triggered by creating the file "screenshots.request" in the config folder.
    public static string ShotDir => Path.Combine(Config.Dir, "screenshots");
    static string ShotRequest => Path.Combine(Config.Dir, "screenshots.request");
    static readonly string[] PageNames = { "system", "control", "audio", "claude" };
    readonly AutoResetEvent _shotDone = new(false);
    int _shotBusy;

    public void RequestScreenshots()
    {
        if (Interlocked.Exchange(ref _shotBusy, 1) == 1) return;
        new Thread(() =>
        {
            try
            {
                Directory.CreateDirectory(ShotDir);
                for (int p = 0; p < PageNames.Length; p++)
                {
                    _shotDone.Reset();
                    Send(Encoding.ASCII.GetBytes($"SHOT:{p}"));
                    if (!_shotDone.WaitOne(TimeSpan.FromSeconds(60))) { Log.Write($"screenshot {PageNames[p]}: timed out"); break; }
                }
                Send(Encoding.ASCII.GetBytes("SHOT:99"));     // back to the first page
                Log.Write($"screenshots saved to {ShotDir}");
            }
            catch (Exception e) { Log.Write($"screenshots: {e.Message}"); }
            finally { _shotBusy = 0; }
        }) { IsBackground = true, Name = "shots" }.Start();
    }

    void SaveShot(byte[] m)
    {
        int page = m[3], w = m[4] | (m[5] << 8);
        if (w == 0 || page >= PageNames.Length) return;
        int h = (m.Length - 6) / (w * 2);
        using var bmp = new System.Drawing.Bitmap(w, h, System.Drawing.Imaging.PixelFormat.Format24bppRgb);
        var bd = bmp.LockBits(new System.Drawing.Rectangle(0, 0, w, h), System.Drawing.Imaging.ImageLockMode.WriteOnly, bmp.PixelFormat);
        var row = new byte[bd.Stride];
        for (int y = 0; y < h; y++)
        {
            for (int x = 0; x < w; x++)
            {
                int i = 6 + (y * w + x) * 2;
                int c = m[i] | (m[i + 1] << 8);
                int r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
                row[x * 3] = (byte)((b << 3) | (b >> 2));
                row[x * 3 + 1] = (byte)((g << 2) | (g >> 4));
                row[x * 3 + 2] = (byte)((r << 3) | (r >> 2));
            }
            System.Runtime.InteropServices.Marshal.Copy(row, 0, bd.Scan0 + y * bd.Stride, row.Length);
        }
        bmp.UnlockBits(bd);
        bmp.Save(Path.Combine(ShotDir, PageNames[page] + ".png"), System.Drawing.Imaging.ImageFormat.Png);
        _shotDone.Set();
    }

    void SetConnected(bool c)
    {
        if (c == Connected) return;
        Connected = c;
        Log.Write(c ? "board connected" : "board disconnected");
        ConnectionChanged?.Invoke(c);
    }

    HidDevice? Find() =>
        DeviceList.Local.GetHidDevices(Vid, Pid)
            .FirstOrDefault(d => { try { return d.GetMaxOutputReportLength() == ReportLen && d.GetMaxInputReportLength() == ReportLen; } catch { return false; } });

    void Worker()
    {
        Sensors? sensors = null;
        try { sensors = new Sensors(); } catch (Exception e) { Log.Write($"sensors: {e.Message}"); }

        var launchers = Config.Load();
        var claude = new ClaudeUsage();
        List<CoreAudio.Device> audio = new();
        string audioSig = "";
        bool sendFull = true;
        var next = DateTime.UtcNow;

        while (!_cts.IsCancellationRequested)
        {
            if (_stream == null)
            {
                var dev = Find();
                if (dev != null && dev.TryOpen(out HidStream s))
                {
                    s.ReadTimeout = Timeout.Infinite;
                    _stream = s;
                    sendFull = true;
                    SetConnected(true);
                    var r = new Thread(() => Reader(s)) { IsBackground = true, Name = "deck-rx" };
                    r.Start();
                }
            }

            var wait = next - DateTime.UtcNow;
            if (wait > TimeSpan.Zero && _cmds.TryTake(out var cmd, wait))
            {
                try { Handle(cmd, ref launchers, audio, ref sendFull); }
                catch (Exception e) { Log.Write($"cmd {cmd}: {e.Message}"); }
                continue;
            }
            next = DateTime.UtcNow.AddSeconds(1);
            if (_stream == null) continue;
            if (File.Exists(ShotRequest)) { try { File.Delete(ShotRequest); } catch { } RequestScreenshots(); }

            try
            {
                var msg = sensors?.Read() ?? new Dictionary<string, object?>();
                msg["ok"] = true;
                var vol = CoreAudio.GetVolume();
                msg["vol"] = new Dictionary<string, object?> { ["p"] = vol?.level, ["m"] = vol?.muted };
                var now = DateTime.Now;
                msg["clk"] = now.ToString("HH:mm:ss");
                msg["dat"] = now.ToString("ddd dd MMM").ToUpperInvariant();

                msg["mix"] = Mixer.Apps().Select(a => new object[] { a.Pid, a.Name, a.Volume, a.Muted }).ToArray();
                claude.Tick();
                if (claude.Latest != null) msg["cl"] = claude.Latest;

                audio = CoreAudio.Outputs(out int cur);
                var sig = cur + "|" + string.Join("|", audio.Select(a => a.Id));
                if (sendFull || sig != audioSig)
                {
                    msg["aud"] = new Dictionary<string, object?> { ["c"] = cur, ["l"] = audio.Select(a => a.Name).ToArray() };
                    audioSig = sig;
                }
                bool icons = sendFull;
                if (sendFull)
                    msg["btn"] = launchers.Take(8).Select(l => new[] { l.Id, l.Label }).ToArray();
                sendFull = false;

                Send(Encoding.UTF8.GetBytes(JsonSerializer.Serialize(msg)));
                if (icons) SendIcons(launchers);
            }
            catch (Exception e)
            {
                Log.Write($"tick: {e.Message}");
                Drop();
            }
        }
        sensors?.Dispose();
    }

    void Handle(string cmd, ref List<Launcher> launchers, List<CoreAudio.Device> audio, ref bool sendFull)
    {
        if (cmd == "#rescan") return;                 // loop retries Find() on its own
        if (cmd == "#reload") { launchers = Config.Load(); Config.ForgetApps(); sendFull = true; return; }
        if (cmd.StartsWith("MIXVOL:"))
        {
            var p = cmd[7..].Split(':');
            if (p.Length == 2 && uint.TryParse(p[0], out uint pid) && int.TryParse(p[1], out int mv)) Mixer.SetVolume(pid, mv);
            return;
        }
        if (cmd.StartsWith("MIXMUTE:") && uint.TryParse(cmd[8..], out uint mpid)) { Mixer.ToggleMute(mpid); return; }
        if (cmd == "HELLO") { sendFull = true; return; }
        if (cmd.StartsWith("SETVOL:") && int.TryParse(cmd[7..], out int v)) { CoreAudio.SetVolume(v); return; }
        if (cmd.StartsWith("AUDIO:") && int.TryParse(cmd[6..], out int i))
        {
            var list = CoreAudio.Outputs(out _);
            if (i >= 0 && i < list.Count) { CoreAudio.SetDefault(list[i].Id); Log.Write($"output -> {list[i].Name}"); }
            return;
        }
        if (cmd.StartsWith("ACTION:"))
        {
            var id = cmd[7..].Trim();
            var l = launchers.FirstOrDefault(x => x.Id == id);
            if (l != null) Config.Run(l); else Log.Write($"unknown action '{id}'");
        }
    }

    void Reader(HidStream s)
    {
        var buf = new byte[ReportLen];
        var msg = new List<byte>();
        try
        {
            while (!_cts.IsCancellationRequested)
            {
                int n = s.Read(buf, 0, buf.Length);
                if (n < 2) continue;
                int len = Math.Min(buf[1] & 0x3F, n - 2);
                msg.AddRange(buf.AsSpan(2, len).ToArray());
                if ((buf[1] & 0x80) == 0)
                {
                    if (msg.Count > 6 && msg[0] == 'I' && msg[1] == 'M' && msg[2] == 'G')
                    {
                        try { SaveShot(msg.ToArray()); } catch (Exception e) { Log.Write($"screenshot: {e.Message}"); }
                        msg.Clear();
                        continue;
                    }
                    var text = Encoding.UTF8.GetString(msg.ToArray()).Trim();
                    msg.Clear();
                    if (text.Length > 0) _cmds.Add(text);
                }
            }
        }
        catch (Exception) { }
        if (_stream == s) Drop();
    }

    /// Icons go as binary messages: "ICN" slot w h + RGB565A8 pixels (slots 0-7 launchers, 8-12 shortcuts).
    void SendIcons(List<Launcher> launchers)
    {
        var sources = new List<(int slot, string? src)>();
        for (int i = 0; i < Math.Min(8, launchers.Count); i++) sources.Add((i, Config.IconSource(launchers[i])));
        for (int i = 0; i < Config.ShortcutIcons.Length; i++) sources.Add((8 + i, Config.Resolve(Config.ShortcutIcons[i])));
        sources.Add((13, Config.Resolve("app:Claude")));       // logo on the CLAUDE page
        foreach (var (slot, src) in sources)
        {
            if (src == null || _stream == null) continue;
            var px = Icons.Rgb565A8(src);
            if (px == null) { Log.Write($"no icon for slot {slot} ({src})"); continue; }
            var msg = new byte[6 + px.Length];
            msg[0] = (byte)'I'; msg[1] = (byte)'C'; msg[2] = (byte)'N';
            msg[3] = (byte)slot; msg[4] = Icons.Size; msg[5] = Icons.Size;
            px.CopyTo(msg, 6);
            Send(msg);
        }
    }

    void Send(byte[] data)
    {
        var s = _stream ?? throw new IOException("not connected");
        lock (_wlock)
        {
            int off = 0;
            do
            {
                var frame = new byte[ReportLen];
                int n = Math.Min(Payload, data.Length - off);
                frame[1] = (byte)(n | (off + n < data.Length ? 0x80 : 0));
                Array.Copy(data, off, frame, 2, n);
                s.Write(frame);
                off += n;
            } while (off < data.Length);
        }
    }

    void Drop()
    {
        var s = _stream;
        _stream = null;
        try { s?.Dispose(); } catch { }
        SetConnected(false);
    }
}
