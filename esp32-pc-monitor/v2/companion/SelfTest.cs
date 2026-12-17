using System.Drawing;
using System.Drawing.Imaging;

namespace P4Deck;

/// P4Deck.exe --selftest <dir> : resolve launchers, render their icons to PNG (decoded back from
/// the exact bytes sent to the board), and list mixer sessions. For debugging without the board.
static class SelfTest
{
    public static int Run(string dir)
    {
        // Core Audio session interfaces only work on an MTA thread (the companion's worker is MTA).
        var t = new Thread(() => Body(dir));
        t.SetApartmentState(ApartmentState.MTA);
        t.Start();
        t.Join();
        return 0;
    }

    static void Body(string dir)
    {
        Directory.CreateDirectory(dir);
        var report = new List<string>();
        var launchers = Config.Load();
        var items = launchers.Take(8).Select(l => (l.Id, Config.IconSource(l)))
            .Concat(Config.ShortcutIcons.Select((s, i) => ($"shortcut{i}", Config.Resolve(s))));
        foreach (var (id, src) in items)
        {
            var px = src == null ? null : Icons.Rgb565A8(src);
            report.Add($"{id,-12} {(px == null ? "NO ICON" : "ok")}  {src}");
            if (px != null) Decode(px).Save(Path.Combine(dir, id + ".png"), ImageFormat.Png);
        }
        report.Add("");
        foreach (var a in Mixer.Apps()) report.Add($"mixer pid={a.Pid} '{a.Name}' vol={a.Volume} muted={a.Muted} active={a.Active}");
        foreach (var d in CoreAudio.Outputs(out int cur)) report.Add($"output '{d.Name}'");
        File.WriteAllLines(Path.Combine(dir, "report.txt"), report);
    }

    static Bitmap Decode(byte[] px)
    {
        int n = Icons.Size;
        var b = new Bitmap(n, n, PixelFormat.Format32bppArgb);
        for (int i = 0; i < n * n; i++)
        {
            int c = px[i * 2] | (px[i * 2 + 1] << 8), a = px[n * n * 2 + i];
            b.SetPixel(i % n, i / n, Color.FromArgb(a, (c >> 11) << 3, ((c >> 5) & 63) << 2, (c & 31) << 3));
        }
        return b;
    }
}
