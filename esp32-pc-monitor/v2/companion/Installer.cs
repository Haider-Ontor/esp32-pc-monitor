using System.Diagnostics;
using System.Security.Principal;

namespace P4Deck;

/// One-time install: copy to %ProgramFiles%\P4Deck (config/log in %ProgramData%\P4Deck) and register a logon task that runs
/// elevated (so CPU temperatures work) with no window and no UAC prompt at each login.
static class Installer
{
    public const string TaskName = "P4Deck";
    public static string InstallDir => Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles), "P4Deck");
    public static string InstalledExe => Path.Combine(InstallDir, "P4Deck.exe");
    public static bool IsInstalled => File.Exists(InstalledExe) && RunHidden("schtasks.exe", $"/Query /TN {TaskName}") == 0;
    public static bool RunningFromInstall =>
        string.Equals(Path.GetFullPath(Environment.ProcessPath!), Path.GetFullPath(InstalledExe), StringComparison.OrdinalIgnoreCase);

    static bool IsAdmin => new WindowsPrincipal(WindowsIdentity.GetCurrent()).IsInRole(WindowsBuiltInRole.Administrator);

    /// Re-launch elevated with the given argument. Returns false if the user declined UAC.
    public static bool Elevate(string arg)
    {
        try
        {
            var p = Process.Start(new ProcessStartInfo(Environment.ProcessPath!, arg) { UseShellExecute = true, Verb = "runas" });
            p?.WaitForExit();
            return p?.ExitCode == 0;
        }
        catch { return false; }
    }

    public static int Install()
    {
        if (!IsAdmin) return Elevate("--install") ? 0 : 1;
        RunHidden("schtasks.exe", $"/End /TN {TaskName}");
        foreach (var p in Process.GetProcessesByName("P4Deck").Where(p => p.Id != Environment.ProcessId))
            try { p.Kill(); p.WaitForExit(3000); } catch { }

        Directory.CreateDirectory(InstallDir);
        Directory.CreateDirectory(Config.Dir);
        // Let the (non-elevated) user edit config.json from the tray menu.
        RunHidden("icacls.exe", $"\"{Config.Dir}\" /grant *S-1-5-32-545:(OI)(CI)M /T");
        var srcDir = Path.GetDirectoryName(Environment.ProcessPath!)!;
        if (!RunningFromInstall)
            foreach (var f in Directory.GetFiles(srcDir))
                File.Copy(f, Path.Combine(InstallDir, Path.GetFileName(f)), true);

        var user = WindowsIdentity.GetCurrent().Name;
        var xml = $"""
            <?xml version="1.0" encoding="UTF-16"?>
            <Task version="1.2" xmlns="http://schemas.microsoft.com/windows/2004/02/mit/task">
              <RegistrationInfo><Description>P4 Deck companion: streams PC stats to the P4 Deck and handles its buttons.</Description></RegistrationInfo>
              <Triggers><LogonTrigger><Enabled>true</Enabled><UserId>{user}</UserId></LogonTrigger></Triggers>
              <Principals><Principal id="Author"><UserId>{user}</UserId><LogonType>InteractiveToken</LogonType><RunLevel>HighestAvailable</RunLevel></Principal></Principals>
              <Settings>
                <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>
                <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>
                <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>
                <ExecutionTimeLimit>PT0S</ExecutionTimeLimit>
                <Priority>6</Priority>
              </Settings>
              <Actions Context="Author"><Exec><Command>{InstalledExe}</Command><Arguments>--run</Arguments></Exec></Actions>
            </Task>
            """;
        var tmp = Path.Combine(Path.GetTempPath(), "p4deck_task.xml");
        File.WriteAllText(tmp, xml, System.Text.Encoding.Unicode);
        int rc = RunHidden("schtasks.exe", $"/Create /F /TN {TaskName} /XML \"{tmp}\"");
        File.Delete(tmp);
        if (rc != 0) return rc;
        RunHidden("schtasks.exe", $"/Run /TN {TaskName}");
        StatusLine.Register();
        Log.Write("installed");
        return 0;
    }

    public static int Uninstall()
    {
        if (!IsAdmin) return Elevate("--uninstall") ? 0 : 1;
        RunHidden("schtasks.exe", $"/End /TN {TaskName}");
        RunHidden("schtasks.exe", $"/Delete /F /TN {TaskName}");
        foreach (var p in Process.GetProcessesByName("P4Deck").Where(p => p.Id != Environment.ProcessId))
            try { p.Kill(); } catch { }
        StatusLine.Unregister();
        Log.Write("uninstalled (config.json and log kept)");
        return 0;
    }

    static int RunHidden(string exe, string args)
    {
        var p = Process.Start(new ProcessStartInfo(exe, args) { CreateNoWindow = true, UseShellExecute = false, RedirectStandardOutput = true, RedirectStandardError = true })!;
        p.WaitForExit();
        return p.ExitCode;
    }
}
