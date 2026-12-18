using System.Diagnostics;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace P4Deck;

/// Keeps the Claude plan limits current, including usage from the Claude desktop app and claude.ai
/// (which never run Claude Code's status line).
///
/// It runs the official Claude Code CLI headless with a one-word prompt on Haiku, every extension
/// switched off, and reads the "rate_limit_event" Claude Code prints in stream-json mode: the same
/// 5-hour and 7-day utilization /usage shows. Claude Code does its own sign-in as always; P4 Deck
/// never reads, stores or sends a login or token. One check costs about 900 tokens of Haiku.
///
/// When: once at start, within 5 minutes of any Claude Code activity (a session transcript under
/// ~/.claude/projects changed), and every `claudeCheckMinutes` (config.json, default 30, 0 = off).
static class ClaudeCheck
{
    const int ActiveGapMinutes = 5;
    static readonly string Projects = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), ".claude", "projects");
    static readonly string WorkDir = Path.Combine(Config.Dir, "claude-check");
    static DateTime _lastRun = DateTime.MinValue, _activity = DateTime.MinValue;
    static readonly AutoResetEvent _now = new(false);
    static FileSystemWatcher? _watch;

    public static void Start()
    {
        try
        {
            if (Directory.Exists(Projects))
            {
                _watch = new FileSystemWatcher(Projects, "*.jsonl") { IncludeSubdirectories = true, NotifyFilter = NotifyFilters.LastWrite | NotifyFilters.FileName };
                _watch.Changed += (_, _) => _activity = DateTime.UtcNow;
                _watch.Created += (_, _) => _activity = DateTime.UtcNow;
                _watch.EnableRaisingEvents = true;
            }
        }
        catch (Exception e) { Log.Write($"claude check: can't watch Claude Code activity: {e.Message}"); }
        new Thread(Loop) { IsBackground = true, Name = "claude-check" }.Start();
    }

    /// Check now (tray menu).
    public static void RequestNow() => _now.Set();

    static int IntervalMinutes()
    {
        try
        {
            using var d = JsonDocument.Parse(File.ReadAllText(Config.FilePath));
            if (d.RootElement.TryGetProperty("claudeCheckMinutes", out var v) && v.TryGetInt32(out int m)) return Math.Max(0, m);
        }
        catch { }
        return 30;
    }

    static void Loop()
    {
        Thread.Sleep(5000);
        bool forced = true;
        for (;;)
        {
            int every = IntervalMinutes();
            var now = DateTime.UtcNow;
            bool due = forced
                || (every > 0 && (now - _lastRun).TotalMinutes >= every)
                || (every > 0 && _activity > _lastRun && (now - _lastRun).TotalMinutes >= ActiveGapMinutes);
            if (due)
            {
                _lastRun = now;
                try { Log.Write(Run()); }
                catch (Exception e) { Log.Write($"claude check failed: {e.Message}"); }
            }
            forced = _now.WaitOne(TimeSpan.FromSeconds(20));
        }
    }

    static string? FindCli()
    {
        string home = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
        string local = Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
        var c = new List<string> { Path.Combine(home, ".local", "bin", "claude.exe") };
        try
        {
            var winget = Path.Combine(local, "Microsoft", "WinGet", "Packages");
            if (Directory.Exists(winget))
                c.AddRange(Directory.GetDirectories(winget, "Anthropic.ClaudeCode*").Select(d => Path.Combine(d, "claude.exe")));
        }
        catch { }
        foreach (var dir in (Environment.GetEnvironmentVariable("PATH") ?? "").Split(';', StringSplitOptions.RemoveEmptyEntries))
            c.Add(Path.Combine(dir.Trim(), "claude.exe"));
        return c.FirstOrDefault(File.Exists);
    }

    static string Run()
    {
        var cli = FindCli();
        if (cli == null) return "claude check: Claude Code CLI not found (install it with: winget install Anthropic.ClaudeCode)";
        Directory.CreateDirectory(WorkDir);
        var psi = new ProcessStartInfo(cli)
        {
            WorkingDirectory = WorkDir,
            UseShellExecute = false,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            RedirectStandardInput = true,
            CreateNoWindow = true,
        };
        foreach (var a in new[] { "-p", "ok", "--model", "haiku", "--max-turns", "1", "--output-format", "stream-json", "--verbose",
                                  "--safe-mode", "--tools", "", "--strict-mcp-config", "--disable-slash-commands",
                                  "--no-session-persistence", "--system-prompt", "Reply ok." })
            psi.ArgumentList.Add(a);
        psi.Environment["ENABLE_CLAUDEAI_MCP_SERVERS"] = "false";

        using var p = Process.Start(psi)!;
        p.StandardInput.Close();
        var err = p.StandardError.ReadToEndAsync();
        JsonElement? info = null;
        string? error = null;
        string? line;
        var until = DateTime.UtcNow.AddSeconds(90);
        while ((line = p.StandardOutput.ReadLine()) != null && DateTime.UtcNow < until)
        {
            if (!line.StartsWith("{")) continue;
            try
            {
                using var d = JsonDocument.Parse(line);
                var t = d.RootElement.TryGetProperty("type", out var ty) ? ty.GetString() : null;
                if (t == "rate_limit_event" && d.RootElement.TryGetProperty("rate_limit_info", out var ri)) info = ri.Clone();
                if (t == "result" && d.RootElement.TryGetProperty("is_error", out var ie) && ie.GetBoolean())
                    error = d.RootElement.TryGetProperty("result", out var rs) ? rs.ToString() : "error";
            }
            catch { }
        }
        if (!p.WaitForExit(10000)) try { p.Kill(true); } catch { }

        if (info is not { } ri2 || !ri2.TryGetProperty("unifiedWindows", out var win))
        {
            var why = error ?? err.Result.Trim();
            if (why.Length > 160) why = why[..160];
            return $"claude check: no limits in the reply ({(why.Length > 0 ? why : "is Claude Code signed in? run claude once")})";
        }
        return Save(win);
    }

    static string Save(JsonElement win)
    {
        JsonObject o;
        try { o = JsonNode.Parse(File.ReadAllText(StatusLine.DataFile)) as JsonObject ?? new JsonObject(); }
        catch { o = new JsonObject(); }
        var parts = new List<string>();
        foreach (var (key, tag) in new[] { ("five_hour", "5h"), ("seven_day", "7d") })
        {
            if (!win.TryGetProperty(key, out var w) || !w.TryGetProperty("utilization", out var u) || u.ValueKind != JsonValueKind.Number) continue;
            var x = new JsonObject { ["p"] = Math.Round(u.GetDouble() * 100, 1) };
            if (w.TryGetProperty("resetsAt", out var r) && r.TryGetInt64(out long rs)) x["r"] = rs;
            o[key] = x;
            parts.Add($"{tag} {u.GetDouble() * 100:0}%");
        }
        long now = DateTimeOffset.UtcNow.ToUnixTimeSeconds();
        o["t"] = now;          // "sl" (the status line's last report) is kept as is
        o["lt"] = now;
        Directory.CreateDirectory(Config.Dir);
        var tmp = StatusLine.DataFile + ".check.tmp";
        File.WriteAllText(tmp, o.ToJsonString());
        File.Move(tmp, StatusLine.DataFile, true);
        return "claude check: " + string.Join(", ", parts);
    }
}
