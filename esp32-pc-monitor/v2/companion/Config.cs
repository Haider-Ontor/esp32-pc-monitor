using System.Diagnostics;
using System.Text.Json;

namespace P4Deck;

/// target: "app:<Start menu name>", an exe/folder path, "shell:..." or a URI.
/// icon (optional): override the icon source (path, "shell:AppsFolder\<AppID>" or "file.dll,index").
public record Launcher(string Id, string Label, string Target, string? Args = null, string? Icon = null);

/// %ProgramData%\P4Deck\config.json - the launcher buttons shown on the board.
static class Config
{
    public static string Dir => Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.CommonApplicationData), "P4Deck");
    public static string FilePath => Path.Combine(Dir, "config.json");
    const int Version = 2;
    static readonly JsonSerializerOptions Opts = new()
    {
        WriteIndented = true, PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
        DefaultIgnoreCondition = System.Text.Json.Serialization.JsonIgnoreCondition.WhenWritingNull,
    };

    static readonly Launcher[] Defaults =
    {
        new("firefox", "Firefox", "app:Firefox"),
        new("whatsapp", "WhatsApp", "app:WhatsApp"),
        new("terminal", "Terminal", "app:Terminal"),
        new("calc", "Calculator", "app:Calculator"),
        new("downloads", "Downloads", "shell:Downloads"),
        new("settings", "Settings", "app:Settings"),
        new("claude", "Claude", "app:Claude"),
        new("explorer", "This PC", "shell:MyComputerFolder"),
    };

    /// The fixed shortcut row on the Control page (sent as keystrokes by the board itself);
    /// the companion only supplies their icons, in this order (icon slots 8..12).
    public static readonly string[] ShortcutIcons =
    {
        @"%windir%\System32\Taskmgr.exe",
        @"%windir%\explorer.exe",
        @"%windir%\System32\imageres.dll,105",   // desktop
        "app:Snipping Tool",
        @"%windir%\System32\imageres.dll,54",    // padlock
    };

    public static List<Launcher> Load()
    {
        try
        {
            Directory.CreateDirectory(Dir);
            if (File.Exists(FilePath))
            {
                using var doc = JsonDocument.Parse(File.ReadAllText(FilePath));
                var root = doc.RootElement;
                if (root.TryGetProperty("version", out var v) && v.GetInt32() >= Version)
                    return root.GetProperty("launchers").Deserialize<List<Launcher>>(Opts) ?? new();
                File.Copy(FilePath, FilePath + ".v1.bak", true);   // old format: keep a copy, write new defaults
            }
            File.WriteAllText(FilePath, JsonSerializer.Serialize(new { version = Version, launchers = Defaults }, Opts));
            return Defaults.ToList();
        }
        catch (Exception e)
        {
            Log.Write($"config: {e.Message}");
            return Defaults.ToList();
        }
    }

    // ---- Start-menu app lookup ("app:Name" -> shell:AppsFolder\<AppID>) ----
    static Dictionary<string, string>? _apps;

    static Dictionary<string, string> StartApps()
    {
        if (_apps != null) return _apps;
        var map = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        var t = new Thread(() =>
        {
            try
            {
                dynamic shell = Activator.CreateInstance(Type.GetTypeFromProgID("Shell.Application")!)!;
                dynamic folder = shell.NameSpace("shell:AppsFolder");
                foreach (dynamic item in folder.Items())
                {
                    string name = item.Name, path = item.Path;
                    map.TryAdd(name, path);
                }
            }
            catch (Exception e) { Log.Write($"start apps: {e.Message}"); }
        });
        t.SetApartmentState(ApartmentState.STA);
        t.Start();
        t.Join(10000);
        return _apps = map;
    }

    public static void ForgetApps() => _apps = null;

    /// Resolve "app:Name" to a shell parsing name; other targets pass through (env vars expanded).
    public static string? Resolve(string target)
    {
        if (target.StartsWith("app:", StringComparison.OrdinalIgnoreCase))
        {
            var name = target[4..].Trim();
            var apps = StartApps();
            if (apps.TryGetValue(name, out var id)) return @"shell:AppsFolder\" + id;
            var hit = apps.Keys.FirstOrDefault(k => k.StartsWith(name, StringComparison.OrdinalIgnoreCase));
            return hit != null ? @"shell:AppsFolder\" + apps[hit] : null;
        }
        return Environment.ExpandEnvironmentVariables(target);
    }

    public static string? IconSource(Launcher l) => l.Icon != null ? Resolve(l.Icon) : Resolve(l.Target);

    /// The companion runs elevated (needed for CPU temperatures). Launch through explorer.exe
    /// so apps start as a normal, non-elevated user process.
    public static void Run(Launcher l)
    {
        var target = Resolve(l.Target);
        if (target == null) { Log.Write($"launcher '{l.Id}': '{l.Target}' not found"); return; }
        if (string.IsNullOrEmpty(l.Args))
            Process.Start(new ProcessStartInfo("explorer.exe", $"\"{target}\"") { UseShellExecute = false });
        else
            Process.Start(new ProcessStartInfo(target, l.Args) { UseShellExecute = true });
    }
}

static class Log
{
    static readonly object L = new();
    public static void Write(string msg)
    {
        try
        {
            lock (L)
            {
                Directory.CreateDirectory(Config.Dir);
                var p = Path.Combine(Config.Dir, "p4deck.log");
                if (File.Exists(p) && new FileInfo(p).Length > 512 * 1024) File.Delete(p);
                File.AppendAllText(p, $"{DateTime.Now:yyyy-MM-dd HH:mm:ss} {msg}\r\n");
                Recorder.Active?.Event("pc", msg);
            }
        }
        catch { }
    }
}
