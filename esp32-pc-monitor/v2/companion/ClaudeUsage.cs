using System.Text.Json;

namespace P4Deck;

/// Claude plan limits for the board: the 5-hour and 7-day usage that Claude Code passes to its
/// status line (see StatusLine.cs). No login, token or network request is involved; the numbers
/// update whenever a Claude Code session replies, and stay valid until their reset time.
sealed class ClaudeUsage
{
    DateTime _stamp;
    Dictionary<string, object?>? _last;
    string _lastState = "";

    public Dictionary<string, object?>? Latest => _last;

    public void Tick()
    {
        // Re-read when the file changes, and at least every 30 s so reset countdowns stay current.
        var f = new FileInfo(StatusLine.DataFile);
        var stamp = f.Exists ? f.LastWriteTimeUtc : DateTime.MinValue;
        if (_last != null && stamp == _stamp && DateTime.UtcNow.Second % 30 != 0) return;
        _stamp = stamp;

        string state;
        try { (_last, state) = Read(f); }
        catch (Exception e) { (_last, state) = (Err("no data"), $"claude.json unreadable: {e.Message}"); }
        if (state != _lastState) { Log.Write($"claude usage: {state}"); _lastState = state; }
    }

    static Dictionary<string, object?> Err(string e) => new() { ["e"] = e };

    static (Dictionary<string, object?>, string) Read(FileInfo f)
    {
        if (!f.Exists) return (Err("no data"), "waiting for Claude Code's first status line update");
        using var doc = JsonDocument.Parse(File.ReadAllText(f.FullName));
        var root = doc.RootElement;
        var now = DateTimeOffset.UtcNow;
        var r = new Dictionary<string, object?>();
        Window(root, "five_hour", "s", r, now, weekly: false);
        Window(root, "seven_day", "w", r, now, weekly: true);
        if (!r.ContainsKey("s") && !r.ContainsKey("w"))
            return (Err("no data"), "Claude Code hasn't reported plan limits yet (they appear after the first reply)");

        // "Current session" panel: model and context window use of the latest Claude Code session.
        if (root.TryGetProperty("model", out var m) && m.ValueKind == JsonValueKind.String) r["mn"] = Short(m.GetString()!);
        if (root.TryGetProperty("ctx", out var c) && c.ValueKind == JsonValueKind.Number) r["m"] = Math.Round(c.GetDouble());

        long seen = root.TryGetProperty("lt", out var lt) && lt.TryGetInt64(out long l) ? l
                  : root.TryGetProperty("t", out var t) && t.TryGetInt64(out long tt) ? tt : 0;
        if (seen > 0)
        {
            var when = DateTimeOffset.FromUnixTimeSeconds(seen).ToLocalTime();
            r["u"] = when.Date == DateTime.Today ? when.ToString("HH:mm") : when.ToString("ddd HH:mm");
        }
        return (r, "ok");
    }

    static string Short(string model) => model.Length <= 11 ? model : model.Replace("Claude ", "")[..Math.Min(11, model.Replace("Claude ", "").Length)];

    static void Window(JsonElement root, string key, string k, Dictionary<string, object?> r, DateTimeOffset now, bool weekly)
    {
        if (!root.TryGetProperty(key, out var w) || w.ValueKind != JsonValueKind.Object) return;
        double? pct = w.TryGetProperty("p", out var p) && p.ValueKind == JsonValueKind.Number ? p.GetDouble() : null;
        DateTimeOffset? reset = w.TryGetProperty("r", out var ra) && ra.TryGetInt64(out long s) ? DateTimeOffset.FromUnixTimeSeconds(s) : null;
        if (reset is { } rt && rt <= now)
        {
            r[k] = 0.0;                     // window has reset since Claude Code last reported it
            return;
        }
        if (pct is { } v) r[k] = Math.Round(v);
        if (reset is { } t)
        {
            var left = t - now;
            r[k + "r"] = weekly
                ? t.ToLocalTime().ToString("ddd HH:mm")
                : left.TotalHours >= 1 ? $"{(int)left.TotalHours}h {left.Minutes:00}m" : $"{Math.Max(1, left.Minutes)}m";
        }
    }
}
