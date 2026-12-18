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
        var t = _worker = new Thread(Worker) { IsBackground = true, Name = "deck" };
        t.SetApartmentState(ApartmentState.MTA);
        t.Start();
        DeviceList.Local.Changed += (_, _) => _cmds.Add("#rescan");
    }

    public void Stop() => _cts.Cancel();
    public void ReloadConfig() => _cmds.Add("#reload");

    // ---------------------------------------------------------------- video recording
    static string RecordRequest => Path.Combine(Config.Dir, "record.request");
    static string RecordStop => Path.Combine(Config.Dir, "record.stop");
    public bool Recording => Recorder.Active != null;

    public void StartRecording()
    {
        var r = Recorder.Start();
        Log.Write($"video: recording to {r.Dir}");
        _cmds.Add("#streamon");
    }

    public void StopRecording()
    {
        var r = Recorder.Active;
        if (r == null) return;
        _cmds.Add("#streamoff");
        Log.Write($"video: stopped, {r.Frames} frames ({r.Damaged} damaged and resent)");
        r.Stop();
    }
    public string? BoardVersion { get; private set; }

    // ---------------------------------------------------------------- firmware update
    // Sends an ESP-IDF app image (build/p4_deck.bin) over the data link: no UART cable or
    // flashing tool needed. The board writes it to its inactive slot, verifies it, reboots,
    // and falls back to the old firmware if the new one doesn't start.
    public static string FirmwareDrop => Path.Combine(Config.Dir, "firmware.bin");
    public event Action<string>? FirmwareStatus;
    readonly BlockingCollection<string> _ota = new();
    int _otaBusy;

    /// Null if the file is a P4 Deck app image, otherwise the reason it isn't.
    public static string? CheckImage(byte[] b)
    {
        if (b.Length < 0x100 || b[0] != 0xE9) return "not an ESP32 firmware image";
        if (BitConverter.ToUInt32(b, 0x20) != 0xABCD5432) return "not an app image (use build\\p4_deck.bin, not the merged release .bin)";
        var name = Encoding.ASCII.GetString(b, 0x50, 32).TrimEnd('\0');
        return name == "p4_deck" ? null : $"firmware is for \"{name}\", not p4_deck";
    }

    static uint Crc32(byte[] b, int off, int n)
    {
        // Same as esp_rom_crc32_le(0, ...): reflected, polynomial 0xEDB88320, init/xorout ~0.
        uint c = 0xFFFFFFFF;
        for (int i = off; i < off + n; i++)
        {
            c ^= b[i];
            for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (uint)-(int)(c & 1));
        }
        return ~c;
    }

    public static string ImageVersion(byte[] b) => Encoding.ASCII.GetString(b, 0x30, 32).TrimEnd('\0');

    public void UpdateFirmware(string path, bool deleteAfter = false)
    {
        if (Interlocked.Exchange(ref _otaBusy, 1) == 1) return;
        new Thread(() =>
        {
            string result;
            try { result = RunUpdate(File.ReadAllBytes(path)); }
            catch (Exception e) { result = $"Update failed: {e.Message}"; }
            finally { _otaBusy = 0; }
            if (deleteAfter) try { File.Delete(path); } catch { }
            Log.Write(result);
            FirmwareStatus?.Invoke(result);
        }) { IsBackground = true, Name = "ota" }.Start();
    }

    string RunUpdate(byte[] img)
    {
        if (CheckImage(img) is string bad) return $"Update refused: {bad}";
        if (_stream == null) return "Update failed: board not connected";
        string ver = ImageVersion(img), link = Link;
        Log.Write($"updating board to {ver} over {link} ({img.Length / 1024} KB)");
        while (_ota.TryTake(out _)) { }

        string Expect(string prefix, int seconds)
        {
            if (!_ota.TryTake(out var r, TimeSpan.FromSeconds(seconds))) throw new TimeoutException($"no reply (waiting for {prefix})");
            if (r.StartsWith("OTA:ERR")) throw new IOException("board: " + r[8..]);
            if (!r.StartsWith(prefix)) throw new IOException($"unexpected reply {r}");
            return r;
        }

        Send(Encoding.ASCII.GetBytes($"OTA:BEGIN:{img.Length}"));
        Expect("OTA:READY", 120);                         // erasing the slot takes a while
        const int Chunk = 4000;
        int lastPct = -10;
        // Firmware before 2.3.0 takes chunks without offset and CRC, and can't recover a lost one.
        bool legacy = Version.TryParse(BoardVersion, out var bv) && bv < new Version(2, 3, 0);
        if (legacy) Log.Write($"board runs {BoardVersion}: using the original update format");
        int off = 0, retries = 0;
        while (off < img.Length)
        {
            int n = Math.Min(Chunk, img.Length - off);
            int hdr = legacy ? 3 : 11;
            var m = new byte[hdr + n];
            m[0] = (byte)'O'; m[1] = (byte)'T'; m[2] = (byte)'D';
            if (!legacy)
            {
                BitConverter.GetBytes(off).CopyTo(m, 3);
                BitConverter.GetBytes(Crc32(img, off, n)).CopyTo(m, 7);
            }
            Array.Copy(img, off, m, hdr, n);
            Send(m);
            // The board answers ACK:<bytes it has> or NAK:<offset it needs>; either way, carry on
            // from there. No answer (a lost chunk or reply): send it again.
            string? r = null;
            if (_ota.TryTake(out var got, TimeSpan.FromSeconds(_ble ? 8 : 4))) r = got;
            if (r != null && r.StartsWith("OTA:ERR")) throw new IOException("board: " + r[8..]);
            if (r != null && (r.StartsWith("OTA:ACK:") || r.StartsWith("OTA:NAK:")) && int.TryParse(r[8..], out int have) && have <= img.Length)
            {
                if (r.StartsWith("OTA:NAK:")) { retries++; Log.Write($"firmware update: chunk at {off} lost on the way, resending"); }
                off = have;
            }
            else if (legacy) throw new TimeoutException("no reply (waiting for OTA:ACK:)");
            else { retries++; Log.Write($"firmware update: no answer for chunk at {off}, resending"); }
            if (retries > 40) throw new IOException("too many resends; the link is unreliable");
            int pct = (int)(off * 100L / img.Length);
            if (pct >= lastPct + 10) { Log.Write($"firmware update {pct}%"); lastPct = pct; }
        }
        Send(Encoding.ASCII.GetBytes("OTA:END"));
        Expect("OTA:OK", 60);
        return $"Board updated to {ver} over {(link == Link ? link : $"{link}, then {Link}")}; it is restarting.";
    }

    /// Screenshots of every page, taken by the board itself, saved as PNG in ShotDir.
    /// Also triggered by creating the file "screenshots.request" in the config folder.
    public static string ShotDir => Path.Combine(Config.Dir, "screenshots");
    static string ShotRequest => Path.Combine(Config.Dir, "screenshots.request");
    static readonly string[] PageNames = { "system", "control", "audio", "claude" };
    readonly AutoResetEvent _shotDone = new(false);
    int _shotBusy;

    volatile bool _shotOk;

    // Windows queues only 32 input reports per handle and drops the oldest when the reader
    // falls behind. USB has flow control so that never happens; Bluetooth notifications
    // don't, so give the handle a deep queue. HidSharp doesn't expose this, hence reflection.
    [System.Runtime.InteropServices.DllImport("hid.dll")]
    static extern bool HidD_SetNumInputBuffers(IntPtr device, uint buffers);

    static void DeepenInputQueue(HidStream s)
    {
        try
        {
            var f = s.GetType().GetField("_handle", System.Reflection.BindingFlags.NonPublic | System.Reflection.BindingFlags.Instance);
            if (f?.GetValue(s) is IntPtr h && h != IntPtr.Zero && !HidD_SetNumInputBuffers(h, 512))
                Log.Write("could not enlarge the HID input queue");
        }
        catch (Exception e) { Log.Write($"input queue: {e.Message}"); }
    }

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
                    bool ok = false;
                    for (int attempt = 0; attempt < 3 && !ok; attempt++)
                    {
                        _shotDone.Reset();
                        _shotOk = false;
                        Send(Encoding.ASCII.GetBytes($"SHOT:{p}"));
                        if (!_shotDone.WaitOne(TimeSpan.FromSeconds(90))) { Log.Write($"screenshot {PageNames[p]}: timed out"); break; }
                        ok = _shotOk;
                        if (!ok) Log.Write($"screenshot {PageNames[p]}: damaged in transfer, retrying");
                    }
                    if (!ok) break;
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
        // A lost or repeated report shifts every pixel after it: the size gives it away.
        if ((m.Length - 6) % (w * 2) != 0) { _shotDone.Set(); return; }
        int h = (m.Length - 6) / (w * 2);
        _shotOk = true;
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

    // ---------------------------------------------------------------- finding the board
    // Over USB the data channel is its own HID interface (no report ID). Over Bluetooth, Windows
    // exposes the HID-over-GATT service's vendor collection, which uses report ID 3. Both carry
    // the same VID/PID and 64-byte reports; USB is preferred when both are present.
    const string HogpService = "{00001812-0000-1000-8000-00805f9b34fb}";
    byte _rid;
    bool _ble;
    DateTime _bleRetryAfter;
    public string Link => _ble ? "Bluetooth" : "USB";

    static bool IsBle(HidDevice d) => d.DevicePath.Contains(HogpService, StringComparison.OrdinalIgnoreCase);

    // Windows doesn't pass VID/PID through for Bluetooth HID (it reports 0000:0000), so a
    // Bluetooth board is recognised by the name Windows paired it under, read from the
    // Bluetooth device's registry entry (Enum\BTHLE\Dev_<address>).
    readonly Dictionary<string, bool> _bleNames = new();

    bool IsDeckBle(HidDevice d)
    {
        var m = System.Text.RegularExpressions.Regex.Match(d.DevicePath, @"_([0-9a-f]{12})&", System.Text.RegularExpressions.RegexOptions.IgnoreCase);
        if (!m.Success) return false;
        var addr = m.Groups[1].Value.ToUpperInvariant();
        lock (_bleNames)
        {
            if (_bleNames.TryGetValue(addr, out bool hit)) return hit;
            hit = false;
            try
            {
                using var k = Microsoft.Win32.Registry.LocalMachine.OpenSubKey($@"SYSTEM\CurrentControlSet\Enum\BTHLE\Dev_{addr}");
                foreach (var inst in k?.GetSubKeyNames() ?? Array.Empty<string>())
                {
                    using var ik = k!.OpenSubKey(inst);
                    if ((ik?.GetValue("FriendlyName") as string) == "P4 Deck") hit = true;
                }
            }
            catch { }
            if (hit) _bleNames[addr] = hit;            // re-check others: pairing may finish later
            return hit;
        }
    }

    /// config.json "link": "auto" (default: USB when plugged in, else Bluetooth), "usb" or "bluetooth".
    static string LinkPref()
    {
        try
        {
            using var d = System.Text.Json.JsonDocument.Parse(File.ReadAllText(Config.FilePath));
            if (d.RootElement.TryGetProperty("link", out var v) && v.GetString() is string s) return s.ToLowerInvariant();
        }
        catch { }
        return "auto";
    }

    List<HidDevice> Candidates() =>
        DeviceList.Local.GetHidDevices()
            .Where(d => LinkPref() switch { "usb" => !IsBle(d), "bluetooth" => IsBle(d), _ => true })
            .Where(d => IsBle(d) ? IsDeckBle(d) : d.VendorID == Vid && d.ProductID == Pid)
            .Where(d => { try { return d.GetMaxOutputReportLength() == ReportLen && d.GetMaxInputReportLength() == ReportLen; } catch { return false; } })
            .OrderBy(IsBle).ToList();

    HidDevice? Find() =>
        Candidates().FirstOrDefault(d => !IsBle(d) || DateTime.UtcNow >= _bleRetryAfter);

    DateTime _audioArrived;
    Thread? _worker;
    List<CoreAudio.Device> _audioShown = new();   // the output list as the board has it

    // Taps that only act on the PC and send nothing back: output device, volume, mixer. They
    // have their own queue and also run between the chunks of an update, so a slow Bluetooth
    // send never holds them up. Worker thread only.
    readonly System.Collections.Concurrent.ConcurrentQueue<string> _quick = new();
    static bool IsQuick(string c) => c.StartsWith("AUDIO:") || c.StartsWith("SETVOL:") || c.StartsWith("MIXVOL:") || c.StartsWith("MIXMUTE:");

    void RunQuick()
    {
        var batch = new List<string>();
        while (_quick.TryDequeue(out var c)) batch.Add(c);
        for (int k = 0; k < batch.Count; k++)
        {
            var c = batch[k];
            // Slider drags arrive as a stream of steps: if a newer step for the same slider is
            // already waiting, skip this one.
            string key = c.StartsWith("MIXVOL:") ? c[..(c.LastIndexOf(':') + 1)] : c.StartsWith("SETVOL:") ? "SETVOL:" : "";
            if (key != "" && batch.Skip(k + 1).Any(x => x.StartsWith(key))) continue;
            try { HandleQuick(c); } catch (Exception e) { Log.Write($"cmd {c}: {e.Message}"); }
        }
    }

    void HandleQuick(string cmd)
    {
        if (cmd.StartsWith("MIXVOL:"))
        {
            var p = cmd[7..].Split(':');
            if (p.Length == 2 && uint.TryParse(p[0], out uint pid) && int.TryParse(p[1], out int mv)) Mixer.SetVolume(pid, mv);
        }
        else if (cmd.StartsWith("MIXMUTE:") && uint.TryParse(cmd[8..], out uint mpid)) Mixer.ToggleMute(mpid);
        else if (cmd.StartsWith("SETVOL:") && int.TryParse(cmd[7..], out int v)) CoreAudio.SetVolume(v);
        else if (cmd.StartsWith("AUDIO:") && int.TryParse(cmd[6..], out int i))
        {
            // The index is into the list the board was last sent: use that list, not a fresh one.
            var list = _audioShown;
            if (i >= 0 && i < list.Count)
            {
                var waited = DateTime.UtcNow - _audioArrived;
                var sw = System.Diagnostics.Stopwatch.StartNew();
                CoreAudio.SetDefault(list[i].Id);
                Log.Write($"output -> {list[i].Name} (started {waited.TotalMilliseconds:0} ms after the tap arrived, took {sw.ElapsedMilliseconds} ms)");
            }
        }
    }

    void Worker()
    {
        Sensors? sensors = null;
        try { sensors = new Sensors(); } catch (Exception e) { Log.Write($"sensors: {e.Message}"); }

        // Reading the sensors takes about a second: do it on its own thread so the worker is
        // always free for taps, and send the latest reading.
        Dictionary<string, object?>? latestSensors = null;
        if (sensors != null)
            new Thread(() =>
            {
                while (!_cts.IsCancellationRequested)
                {
                    var t0 = DateTime.UtcNow;
                    try { Volatile.Write(ref latestSensors, sensors.Read()); }
                    catch (Exception e) { Log.Write($"sensors: {e.Message}"); Thread.Sleep(5000); }
                    var rest = TimeSpan.FromSeconds(1) - (DateTime.UtcNow - t0);
                    if (rest > TimeSpan.Zero) Thread.Sleep(rest);
                }
            }) { IsBackground = true, Name = "deck-sensors" }.Start();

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
                    _ble = IsBle(dev);
                    _rid = (byte)(_ble ? 3 : 0);
                    s.ReadTimeout = Timeout.Infinite;
                    DeepenInputQueue(s);
                    s.WriteTimeout = _ble ? 5000 : 2000;
                    _stream = s;
                    sendFull = true;
                    SetConnected(true);
                    var r = new Thread(() => Reader(s)) { IsBackground = true, Name = "deck-rx" };
                    r.Start();
                    Log.Write($"linked over {Link}");
                    try { Send(Encoding.ASCII.GetBytes("VER")); } catch { }
                    if (Recorder.Active != null) _cmds.Add("#streamon");
                }
            }

            // Commands from the board come first. Take them even when the update is overdue: over a
            // busy Bluetooth link an update can take longer than its 1 s period, and waiting for
            // spare time then left taps queued for half a minute.
            var wait = next - DateTime.UtcNow;
            if (_cmds.TryTake(out var cmd, wait > TimeSpan.Zero ? wait : TimeSpan.Zero))
            {
                if (cmd == "#quick") { RunQuick(); continue; }
                try { Handle(cmd, ref launchers, audio, ref sendFull); }
                catch (Exception e) { Log.Write($"cmd {cmd}: {e.Message}"); }
                continue;
            }
            next = DateTime.UtcNow.AddSeconds(1);
            var tickStart = DateTime.UtcNow;
            if (_stream == null) continue;
            if (_otaBusy == 1) continue;                  // the update owns the link
            var pref = LinkPref();
            if ((pref == "usb" && _ble) || (pref == "bluetooth" && !_ble)) { Log.Write($"link set to {pref} in config.json, switching"); Drop(); continue; }
            if (File.Exists(FirmwareDrop)) UpdateFirmware(FirmwareDrop, deleteAfter: true);
            if (File.Exists(RecordRequest)) { try { File.Delete(RecordRequest); } catch { } StartRecording(); }
            if (File.Exists(RecordStop)) { try { File.Delete(RecordStop); } catch { } StopRecording(); }
            if (File.Exists(ShotRequest)) { try { File.Delete(ShotRequest); } catch { } RequestScreenshots(); }

            try
            {
                var msg = Volatile.Read(ref latestSensors) is { } snap
                    ? new Dictionary<string, object?>(snap) : new Dictionary<string, object?>();
                msg["ok"] = true;
                var vol = CoreAudio.GetVolume();
                msg["vol"] = new Dictionary<string, object?> { ["p"] = vol?.level, ["m"] = vol?.muted };
                var now = DateTime.Now;
                msg["clk"] = now.ToString("HH:mm:ss");
                msg["dat"] = now.ToString("ddd dd MMM").ToUpperInvariant();

                msg["mix"] = Mixer.Apps().Select(a => new object[] { a.Pid, a.Name, a.Volume, a.Muted }).ToArray();
                RunQuick();
                claude.Tick();
                if (claude.Latest != null) msg["cl"] = claude.Latest;

                audio = CoreAudio.Outputs(out int cur);
                var sig = cur + "|" + string.Join("|", audio.Select(a => a.Id));
                if (sendFull || sig != audioSig)
                {
                    msg["aud"] = new Dictionary<string, object?> { ["c"] = cur, ["l"] = audio.Select(a => a.Name).ToArray() };
                    _audioShown = audio;
                    audioSig = sig;
                }
                bool icons = sendFull;
                if (sendFull)
                    msg["btn"] = launchers.Take(8).Select(l => new[] { l.Id, l.Label }).ToArray();
                sendFull = false;

                var body = Encoding.UTF8.GetBytes(JsonSerializer.Serialize(msg));
                var sendStart = DateTime.UtcNow;
                Send(body);
                if (icons) SendIcons(launchers);
                var took = DateTime.UtcNow - tickStart;
                if (took > TimeSpan.FromSeconds(2))
                    Log.Write($"update took {took.TotalSeconds:0.0} s over {Link} (gathering {(sendStart - tickStart).TotalSeconds:0.0} s, sending {body.Length} bytes {(DateTime.UtcNow - sendStart).TotalSeconds:0.0} s)");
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
        if (cmd == "#rescan")
        {
            // Switch from Bluetooth to USB as soon as the cable is plugged in.
            if (_ble && _stream != null && LinkPref() == "auto" && Candidates().Any(d => !IsBle(d))) { Log.Write("USB plugged in, switching from Bluetooth"); Drop(); }
            return;
        }
        if (cmd == "#keyframe" || cmd == "#streamon") { Send(Encoding.ASCII.GetBytes("STREAM:1")); return; }
        if (cmd == "#streamoff") { Send(Encoding.ASCII.GetBytes("STREAM:0")); return; }
        if (cmd.StartsWith("VER:")) { Log.Write($"board firmware {cmd[4..]} ({Link})"); BoardVersion = cmd[4..]; return; }
        if (cmd == "#reload") { launchers = Config.Load(); Config.ForgetApps(); sendFull = true; return; }
        if (cmd == "HELLO") { sendFull = true; return; }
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
        var msg = new MemoryStream();
        try
        {
            while (!_cts.IsCancellationRequested)
            {
                int n = s.Read(buf, 0, buf.Length);
                if (n < 2) continue;
                int len = Math.Min(buf[1] & 0x3F, n - 2);
                msg.Write(buf, 2, len);
                if ((buf[1] & 0x80) == 0)
                {
                    var b = msg.ToArray();
                    msg.SetLength(0);
                    if (b.Length > 6 && b[0] == 'I' && b[1] == 'M' && b[2] == 'G')
                    {
                        try { SaveShot(b); } catch (Exception e) { Log.Write($"screenshot: {e.Message}"); }
                        continue;
                    }
                    if (b.Length > 16 && b[0] == 'V' && b[1] == 'I' && b[2] == 'D')
                    {
                        var rec = Recorder.Active;
                        if (rec == null) { _cmds.Add("#streamoff"); continue; }
                        if (!rec.Frame(b)) { Log.Write("video: frame damaged in transfer, asking for a keyframe"); _cmds.Add("#keyframe"); }
                        continue;
                    }
                    if (b.Length > 3 && b[0] == 'L' && b[1] == 'O' && b[2] == 'G')
                    {
                        Recorder.Active?.BoardLog(b);
                        continue;
                    }
                    var text = Encoding.UTF8.GetString(b).Trim();
                    if (text.StartsWith("OTA:")) _ota.Add(text);
                    else if (text.Length > 0)
                    {
                        if (text.StartsWith("AUDIO:")) _audioArrived = DateTime.UtcNow;
                        if (IsQuick(text)) { _quick.Enqueue(text); _cmds.Add("#quick"); }
                        else _cmds.Add(text);
                    }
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
                frame[0] = _rid;
                int n = Math.Min(Payload, data.Length - off);
                frame[1] = (byte)(n | (off + n < data.Length ? 0x80 : 0));
                Array.Copy(data, off, frame, 2, n);
                s.Write(frame);
                off += n;
                if (!_quick.IsEmpty && Thread.CurrentThread == _worker) RunQuick();   // audio APIs stay on the worker
            } while (off < data.Length);
        }
    }

    void Drop()
    {
        if (_ble) _bleRetryAfter = DateTime.UtcNow.AddSeconds(10);   // a paired board that is off or away
        var s = _stream;
        _stream = null;
        try { s?.Dispose(); } catch { }
        SetConnected(false);
    }
}
