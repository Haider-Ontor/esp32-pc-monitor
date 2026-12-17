using System.Net.Http.Headers;
using System.Text.Json;

namespace P4Deck;

/// Claude plan limits (5-hour session and 7-day weekly), as Claude Code's /usage shows them.
/// Uses the OAuth login Claude Code keeps on this PC (~/.claude/.credentials.json); the token is
/// only ever sent to api.anthropic.com. Polled once a minute in the background.
sealed class ClaudeUsage
{
    static readonly HttpClient Http = new() { Timeout = TimeSpan.FromSeconds(10) };
    readonly object _l = new();
    Dictionary<string, object?>? _last;
    DateTime _next = DateTime.MinValue;
    bool _busy;

    /// Latest result for the board ("cl" object), or null if never fetched.
    public Dictionary<string, object?>? Latest { get { lock (_l) return _last; } }

    public void Tick()
    {
        if (_busy || DateTime.UtcNow < _next) return;
        _busy = true;
        _next = DateTime.UtcNow.AddSeconds(60);
        Task.Run(async () =>
        {
            Dictionary<string, object?> r;
            try { r = await Fetch(); }
            catch (Exception e) { r = Err("offline"); Log.Write($"claude usage: {e.Message}"); }
            lock (_l) _last = r;
            _busy = false;
        });
    }

    static Dictionary<string, object?> Err(string e) => new() { ["e"] = e };

    static string CredPath()
    {
        var dir = Environment.GetEnvironmentVariable("CLAUDE_CONFIG_DIR");
        if (string.IsNullOrEmpty(dir)) dir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), ".claude");
        return Path.Combine(dir, ".credentials.json");
    }

    static async Task<Dictionary<string, object?>> Fetch()
    {
        var path = CredPath();
        if (!File.Exists(path)) return Err("no login");
        using var cred = JsonDocument.Parse(await File.ReadAllTextAsync(path));
        if (!cred.RootElement.TryGetProperty("claudeAiOauth", out var o) || !o.TryGetProperty("accessToken", out var tok)) return Err("no login");
        if (o.TryGetProperty("expiresAt", out var exp) && exp.TryGetInt64(out long ms) && DateTimeOffset.FromUnixTimeMilliseconds(ms) < DateTimeOffset.UtcNow)
            return Err("open Claude");          // Claude Code refreshes the token next time it runs

        using var req = new HttpRequestMessage(HttpMethod.Get, "https://api.anthropic.com/api/oauth/usage");
        req.Headers.Authorization = new AuthenticationHeaderValue("Bearer", tok.GetString());
        req.Headers.Add("anthropic-beta", "oauth-2025-04-20");
        req.Headers.UserAgent.ParseAdd("p4deck/2.0");
        using var resp = await Http.SendAsync(req);
        if ((int)resp.StatusCode == 401) return Err("open Claude");
        if (!resp.IsSuccessStatusCode) { Log.Write($"claude usage: HTTP {(int)resp.StatusCode}"); return Err($"HTTP {(int)resp.StatusCode}"); }

        using var doc = JsonDocument.Parse(await resp.Content.ReadAsStringAsync());
        var r = new Dictionary<string, object?>();
        Window(doc.RootElement, "five_hour", "s", r, weekly: false);
        Window(doc.RootElement, "seven_day", "w", r, weekly: true);
        return r;
    }

    static void Window(JsonElement root, string key, string k, Dictionary<string, object?> r, bool weekly)
    {
        if (!root.TryGetProperty(key, out var w) || w.ValueKind != JsonValueKind.Object) return;
        if (w.TryGetProperty("utilization", out var u) && u.ValueKind == JsonValueKind.Number)
            r[k] = Math.Round(u.GetDouble(), 0);
        if (w.TryGetProperty("resets_at", out var ra) && ra.ValueKind == JsonValueKind.String && DateTimeOffset.TryParse(ra.GetString(), out var t))
        {
            var left = t - DateTimeOffset.UtcNow;
            r[k + "r"] = weekly
                ? t.LocalDateTime.ToString("ddd HH:mm")
                : left.TotalMinutes <= 0 ? "now" : left.TotalHours >= 1 ? $"{(int)left.TotalHours}h{left.Minutes:00}m" : $"{left.Minutes}m";
        }
    }
}
