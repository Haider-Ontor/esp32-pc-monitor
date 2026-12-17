using System.Diagnostics;
using NAudio.CoreAudioApi;

namespace P4Deck;

/// Per-application volume (the Windows volume mixer) on the default output device.
/// Call only from the DeckService worker (MTA).
static class Mixer
{
    public record App(uint Pid, string Name, int Volume, bool Muted, bool Active);

    static readonly MMDeviceEnumerator Enum = new();

    static IEnumerable<AudioSessionControl> Sessions()
    {
        using var dev = Enum.GetDefaultAudioEndpoint(DataFlow.Render, Role.Multimedia);
        var mgr = dev.AudioSessionManager;
        mgr.RefreshSessions();
        var list = mgr.Sessions;
        for (int i = 0; i < list.Count; i++)
        {
            var s = list[i];
            if (s.State == NAudio.CoreAudioApi.Interfaces.AudioSessionState.AudioSessionStateExpired) continue;
            yield return s;
        }
    }

    public static List<App> Apps(int max = 8)
    {
        var byPid = new Dictionary<uint, App>();
        foreach (var s in Sessions())
        {
            uint pid = s.GetProcessID;
            if (byPid.ContainsKey(pid)) continue;
            var v = s.SimpleAudioVolume;
            string name = s.IsSystemSoundsSession ? "System sounds" : NameOf(pid, s.DisplayName);
            byPid[pid] = new App(pid, name, (int)Math.Round(v.Volume * 100), v.Mute,
                s.State == NAudio.CoreAudioApi.Interfaces.AudioSessionState.AudioSessionStateActive);
        }
        return byPid.Values.OrderByDescending(a => a.Active).ThenBy(a => a.Name).Take(max).ToList();
    }

    public static void SetVolume(uint pid, int pct)
    {
        foreach (var s in Sessions().Where(s => s.GetProcessID == pid))
        {
            s.SimpleAudioVolume.Volume = Math.Clamp(pct, 0, 100) / 100f;
            if (pct > 0) s.SimpleAudioVolume.Mute = false;
        }
    }

    public static void ToggleMute(uint pid)
    {
        var sessions = Sessions().Where(s => s.GetProcessID == pid).ToList();
        if (sessions.Count == 0) return;
        bool target = !sessions[0].SimpleAudioVolume.Mute;
        foreach (var s in sessions) s.SimpleAudioVolume.Mute = target;
    }

    static string NameOf(uint pid, string displayName)
    {
        if (!string.IsNullOrWhiteSpace(displayName) && !displayName.StartsWith("@")) return Trim(displayName);
        try
        {
            using var p = Process.GetProcessById((int)pid);
            string? desc = null;
            try { desc = p.MainModule?.FileVersionInfo.FileDescription; } catch { }
            return Trim(string.IsNullOrWhiteSpace(desc) ? p.ProcessName : desc!);
        }
        catch { return $"PID {pid}"; }
    }

    static string Trim(string s) => s.Length > 26 ? s[..26] : s;
}
