using System.Diagnostics;

namespace P4Deck;

static class Program
{
    [STAThread]
    static int Main(string[] args)
    {
        var a = args.FirstOrDefault()?.ToLowerInvariant();
        if (a == "--install") return Installer.Install();
        if (a == "--uninstall") return Installer.Uninstall();
        if (a == "--statusline") return StatusLine.Run(tee: false);
        if (a == "--statusline-tee") return StatusLine.Run(tee: true);
        if (a == "--selftest") return SelfTest.Run(args.Length > 1 ? args[1] : "selftest");

        ApplicationConfiguration.Initialize();

        // Double-clicked from Downloads etc.: offer the one-time install.
        if (a != "--run" && !Installer.RunningFromInstall)
        {
            var r = MessageBox.Show(
                "Install the P4 Deck companion?\n\nIt starts automatically (hidden, in the tray) every time you log in, " +
                "and talks to the P4 Deck over USB. You'll get one Windows admin prompt now, never again.",
                "P4 Deck", MessageBoxButtons.YesNo, MessageBoxIcon.Question);
            if (r != DialogResult.Yes) return 0;
            int rc = Installer.Install();
            MessageBox.Show(rc == 0 ? "Installed. Plug in the P4 Deck's USB OTG port and it connects by itself."
                                    : "Install failed or was cancelled.", "P4 Deck");
            return rc;
        }

        using var single = new Mutex(true, @"Local\P4DeckCompanion", out bool first);
        if (!first) return 0;

        var svc = new DeckService();
        using var tray = new NotifyIcon { Icon = SystemIcons.Application, Text = "P4 Deck: waiting for board", Visible = true };
        var status = new ToolStripMenuItem("Waiting for board...") { Enabled = false };
        var menu = new ContextMenuStrip();
        menu.Items.Add(status);
        menu.Items.Add(new ToolStripSeparator());
        menu.Items.Add("Edit launchers...", null, (_, _) => { Config.Load(); Process.Start(new ProcessStartInfo("notepad.exe", $"\"{Config.FilePath}\"")); });
        menu.Items.Add("Reload launchers", null, (_, _) => svc.ReloadConfig());
        menu.Items.Add("Save screenshots", null, (_, _) => svc.RequestScreenshots());
        menu.Items.Add("Refresh Claude usage", null, (_, _) => ClaudeCheck.RequestNow());
        var rec = new ToolStripMenuItem("Record video");
        rec.Click += (_, _) =>
        {
            if (svc.Recording) { svc.StopRecording(); rec.Text = "Record video"; }
            else { svc.StartRecording(); rec.Text = "Stop recording"; }
        };
        menu.Items.Add(rec);
        menu.Items.Add("Update firmware...", null, (_, _) =>
        {
            using var dlg = new OpenFileDialog { Title = "P4 Deck firmware (p4_deck.bin)", Filter = "Firmware (*.bin)|*.bin" };
            if (dlg.ShowDialog() != DialogResult.OK) return;
            var why = DeckService.CheckImage(File.ReadAllBytes(dlg.FileName));
            if (why != null) { MessageBox.Show($"This file can't be used: {why}.", "P4 Deck"); return; }
            if (!svc.Connected) { MessageBox.Show("Connect the board first (USB or Bluetooth).", "P4 Deck"); return; }
            svc.UpdateFirmware(dlg.FileName);
            tray.ShowBalloonTip(3000, "P4 Deck", "Updating the board's firmware. Keep it connected.", ToolTipIcon.Info);
        });
        menu.Items.Add("Open log", null, (_, _) => Process.Start(new ProcessStartInfo("notepad.exe", $"\"{Path.Combine(Config.Dir, "p4deck.log")}\"")));
        menu.Items.Add(new ToolStripSeparator());
        menu.Items.Add("Exit", null, (_, _) => { svc.Stop(); Application.Exit(); });
        tray.ContextMenuStrip = menu;

        var ui = SynchronizationContext.Current ?? new WindowsFormsSynchronizationContext();
        svc.ConnectionChanged += c => ui.Post(_ =>
        {
            status.Text = c ? $"Board connected ({svc.Link})" : "Waiting for board...";
            tray.Text = c ? $"P4 Deck: connected over {svc.Link}" : "P4 Deck: waiting for board";
        }, null);

        svc.FirmwareStatus += msg => ui.Post(_ => tray.ShowBalloonTip(5000, "P4 Deck", msg, msg.StartsWith("Board updated") ? ToolTipIcon.Info : ToolTipIcon.Warning), null);
        Log.Write("companion started");
        svc.Start();
        ClaudeCheck.Start();
        Application.Run();
        return 0;
    }
}
