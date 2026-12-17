using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace P4Deck;

/// Claude usage without any login: Claude Code runs a "status line" command after each reply and
/// passes it JSON that includes the plan's rate limits (5-hour and 7-day used percentage and reset
/// time). P4 Deck registers itself as that command, saves the numbers to claude.json for the
/// companion, and hands the JSON on to any status line the user already had.
///
///   P4Deck.exe --statusline       print a short status line itself
///   P4Deck.exe --statusline-tee   echo the JSON to stdout, for "P4Deck --statusline-tee | <previous command>"
static class StatusLine
{
    public static string DataFile => Path.Combine(Config.Dir, "claude.json");
    static string SettingsFile => Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), ".claude", "settings.json");
    static string SavedPrevious => Path.Combine(Config.Dir, "statusline.previous.json");
    const string Marker = "P4Deck.exe' --statusline";

    public static int Run(bool tee)
    {
        string input;
        using (var stdin = Console.OpenStandardInput())
        using (var r = new StreamReader(stdin, new UTF8Encoding(false))) input = r.ReadToEnd();
        string line = "";
        try { line = Save(input); } catch { /* never break the user's status line */ }

        using var stdout = Console.OpenStandardOutput();
        var bytes = new UTF8Encoding(false).GetBytes(tee ? input : line);
        stdout.Write(bytes, 0, bytes.Length);
        return 0;
    }

    /// Store the useful parts of the status line JSON; returns a short text line.
    static string Save(string input)
    {
        using var doc = JsonDocument.Parse(input);
        var root = doc.RootElement;
        var o = new JsonObject { ["t"] = DateTimeOffset.UtcNow.ToUnixTimeSeconds() };
        var parts = new List<string>();
        if (root.TryGetProperty("rate_limits", out var rl) && rl.ValueKind == JsonValueKind.Object)
        {
            foreach (var (key, tag) in new[] { ("five_hour", "5h"), ("seven_day", "7d") })
            {
                if (!rl.TryGetProperty(key, out var w) || w.ValueKind != JsonValueKind.Object) continue;
                var x = new JsonObject();
                if (w.TryGetProperty("used_percentage", out var p) && p.ValueKind == JsonValueKind.Number) { x["p"] = p.GetDouble(); parts.Add($"{tag} {p.GetDouble():0}%"); }
                if (w.TryGetProperty("resets_at", out var ra) && ra.ValueKind == JsonValueKind.Number) x["r"] = ra.GetInt64();
                o[key] = x;
            }
        }
        if (root.TryGetProperty("model", out var m) && m.TryGetProperty("display_name", out var dn) && dn.ValueKind == JsonValueKind.String)
            o["model"] = dn.GetString();
        if (root.TryGetProperty("context_window", out var cw) && cw.ValueKind == JsonValueKind.Object
            && cw.TryGetProperty("used_percentage", out var cu) && cu.ValueKind == JsonValueKind.Number)
            o["ctx"] = cu.GetDouble();

        // Keep the last known limits when this update has none (they appear after the first reply).
        if (o["five_hour"] == null && o["seven_day"] == null && File.Exists(DataFile))
        {
            try
            {
                var old = JsonNode.Parse(File.ReadAllText(DataFile)) as JsonObject;
                foreach (var k in new[] { "five_hour", "seven_day", "lt" })
                    if (old?[k] != null) o[k] = old[k]!.DeepClone();
            }
            catch { }
        }
        else o["lt"] = o["t"]!.DeepClone();       // time the limits were last seen

        Directory.CreateDirectory(Config.Dir);
        var tmp = DataFile + ".tmp";
        File.WriteAllText(tmp, o.ToJsonString());
        File.Move(tmp, DataFile, true);
        return parts.Count > 0 ? "Claude " + string.Join(" · ", parts) : "";
    }

    // ------------------------------------------------------------------ install into Claude Code

    /// Register P4 Deck as Claude Code's status line, chaining any existing one after it.
    public static void Register()
    {
        try
        {
            var path = SettingsFile;
            Directory.CreateDirectory(Path.GetDirectoryName(path)!);
            var root = File.Exists(path) ? JsonNode.Parse(File.ReadAllText(path)) as JsonObject ?? new() : new JsonObject();
            var exe = Installer.InstalledExe.Replace('\\', '/');
            var sl = root["statusLine"] as JsonObject;
            string? prev = sl?["command"]?.GetValue<string>();
            if (prev != null && prev.Contains(Marker)) return;          // already registered

            if (File.Exists(path)) File.Copy(path, path + ".p4deck.bak", true);
            File.WriteAllText(SavedPrevious, sl?.ToJsonString() ?? "null");
            string cmd = string.IsNullOrWhiteSpace(prev)
                ? $"'{exe}' --statusline"
                : $"'{exe}' --statusline-tee | {prev}";
            var nsl = sl != null ? (JsonObject)sl.DeepClone() : new JsonObject { ["type"] = "command" };
            nsl["command"] = cmd;
            root["statusLine"] = nsl;
            File.WriteAllText(path, root.ToJsonString(new JsonSerializerOptions { WriteIndented = true }));
            Log.Write(prev == null ? "registered as Claude Code status line" : "registered as Claude Code status line (chained before the existing one)");
        }
        catch (Exception e) { Log.Write($"status line register: {e.Message}"); }
    }

    /// Put the user's previous status line back.
    public static void Unregister()
    {
        try
        {
            var path = SettingsFile;
            if (!File.Exists(path)) return;
            var root = JsonNode.Parse(File.ReadAllText(path)) as JsonObject;
            if (root?["statusLine"]?["command"]?.GetValue<string>() is not string cmd || !cmd.Contains(Marker)) return;
            var prev = File.Exists(SavedPrevious) ? JsonNode.Parse(File.ReadAllText(SavedPrevious)) : null;
            if (prev == null) root.Remove("statusLine");
            else root["statusLine"] = prev;
            File.WriteAllText(path, root.ToJsonString(new JsonSerializerOptions { WriteIndented = true }));
            Log.Write("Claude Code status line restored");
        }
        catch (Exception e) { Log.Write($"status line unregister: {e.Message}"); }
    }
}
