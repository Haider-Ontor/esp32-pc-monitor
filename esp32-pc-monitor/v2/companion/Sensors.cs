using LibreHardwareMonitor.Hardware;

namespace P4Deck;

/// Reads hardware sensors in-process with LibreHardwareMonitorLib (no LHM app, no web server).
/// Sensor names follow the maps tuned in the original esp32-pc-monitor agent.
sealed class Sensors : IDisposable
{
    readonly Computer _pc = new()
    {
        IsCpuEnabled = true, IsGpuEnabled = true, IsMemoryEnabled = true,
        IsNetworkEnabled = true, IsStorageEnabled = true, IsBatteryEnabled = true,
    };
    readonly List<(IHardware hw, ISensor s)> _all = new();
    DateTime _lastRescan;

    public Sensors() { _pc.Open(); Rescan(); }
    public void Dispose() => _pc.Close();

    void Rescan()
    {
        _all.Clear();
        foreach (var hw in _pc.Hardware) Collect(hw);
        _lastRescan = DateTime.UtcNow;
    }

    void Collect(IHardware hw)
    {
        foreach (var s in hw.Sensors) _all.Add((hw, s));
        foreach (var sub in hw.SubHardware) Collect(sub);
    }

    static void UpdateAll(IHardware hw) { hw.Update(); foreach (var s in hw.SubHardware) UpdateAll(s); }

    float? Pick(Func<IHardware, bool> hwMatch, SensorType[] types, params string[] names)
    {
        foreach (var name in names)
            foreach (var (hw, s) in _all)
                if (hwMatch(hw) && types.Contains(s.SensorType) &&
                    string.Equals(s.Name, name, StringComparison.OrdinalIgnoreCase) && s.Value.HasValue)
                    return s.Value;
        return null;
    }
    float? Pick(Func<IHardware, bool> hw, SensorType t, params string[] names) => Pick(hw, new[] { t }, names);

    static float? R(float? v, int d = 1) => v.HasValue ? (float)Math.Round(v.Value, d) : null;

    public Dictionary<string, object?> Read()
    {
        foreach (var hw in _pc.Hardware) UpdateAll(hw);
        if ((DateTime.UtcNow - _lastRescan).TotalSeconds > 30) Rescan();   // GPUs/NICs can come and go

        bool Cpu(IHardware h) => h.HardwareType == HardwareType.Cpu;
        var gpus = _pc.Hardware.Where(h => h.HardwareType is HardwareType.GpuNvidia or HardwareType.GpuAmd or HardwareType.GpuIntel).ToList();
        var dgpu = gpus.FirstOrDefault(h => h.HardwareType == HardwareType.GpuNvidia);
        var igpu = gpus.FirstOrDefault(h => h != dgpu);
        if (igpu == null && dgpu != null) { igpu = dgpu; dgpu = null; }

        Dictionary<string, object?> Gpu(IHardware? g)
        {
            if (g == null) return new() { ["n"] = null, ["t"] = null, ["l"] = null, ["v"] = null };
            bool Me(IHardware h) => h == g;
            var t = Pick(Me, SensorType.Temperature, "GPU Core", "GPU Hot Spot", "GPU VR SoC");
            var l = Pick(Me, SensorType.Load, "GPU Core", "D3D 3D");
            var v = Pick(Me, new[] { SensorType.SmallData, SensorType.Data }, "GPU Memory Used", "D3D Dedicated Memory Used");
            string name = g.Name.Replace("NVIDIA ", "").Replace(" Laptop GPU", "").Replace(" Graphics", "").Trim();
            if (name.Length > 24) name = name[..24];
            // A sleeping dGPU reports nothing: tell the board it is absent so the card dims.
            if (t == null && l == null) name = "";
            return new() { ["n"] = name.Length > 0 ? name : null, ["t"] = R(t), ["l"] = R(l), ["v"] = R(v, 0) };
        }

        bool Mem(IHardware h) => h.HardwareType == HardwareType.Memory && !h.Name.Contains("Virtual", StringComparison.OrdinalIgnoreCase);
        var ramUsed = Pick(Mem, SensorType.Data, "Memory Used");
        var ramAvail = Pick(Mem, SensorType.Data, "Memory Available");
        var ramLoad = Pick(Mem, SensorType.Load, "Memory");

        bool Disk(IHardware h) => h.HardwareType == HardwareType.Storage;
        bool Bat(IHardware h) => h.HardwareType == HardwareType.Battery;
        var charge = Pick(Bat, SensorType.Power, "Charge Rate");
        var drain = Pick(Bat, SensorType.Power, "Discharge Rate");
        var both = Pick(Bat, SensorType.Power, "Charge/Discharge Rate");
        bool charging = (charge ?? 0) > 0 || (both ?? 0) > 0;

        float? up = null, down = null;
        string[] skip = { "bluetooth", "local area connection", "openvpn", "vethernet", "virtual", "loopback" };
        foreach (var (hw, s) in _all)
        {
            if (hw.HardwareType != HardwareType.Network || s.SensorType != SensorType.Throughput || !s.Value.HasValue) continue;
            if (skip.Any(k => hw.Name.Contains(k, StringComparison.OrdinalIgnoreCase))) continue;
            if (s.Name.Equals("Upload Speed", StringComparison.OrdinalIgnoreCase)) up = (up ?? 0) + s.Value.Value / 1024f;
            if (s.Name.Equals("Download Speed", StringComparison.OrdinalIgnoreCase)) down = (down ?? 0) + s.Value.Value / 1024f;
        }

        var cpuClock = Pick(Cpu, SensorType.Clock, "Cores (Average)", "Core #1", "CPU Core #1");
        if (cpuClock == null)
        {
            var cores = _all.Where(x => Cpu(x.hw) && x.s.SensorType == SensorType.Clock && x.s.Name.StartsWith("Core") && x.s.Value > 0).ToList();
            if (cores.Count > 0) cpuClock = cores.Average(x => x.s.Value!.Value);
        }

        return new()
        {
            ["cpu"] = new Dictionary<string, object?>
            {
                ["t"] = R(Pick(Cpu, SensorType.Temperature, "Core (Tctl/Tdie)", "CPU Package", "Core Average", "Core Max")),
                ["l"] = R(Pick(Cpu, SensorType.Load, "CPU Total")),
                ["c"] = R(cpuClock, 0),
            },
            ["gpu0"] = Gpu(igpu),
            ["gpu1"] = Gpu(dgpu),
            ["ram"] = new Dictionary<string, object?>
            {
                ["u"] = R(ramUsed), ["t"] = ramUsed.HasValue && ramAvail.HasValue ? R(ramUsed + ramAvail) : null, ["l"] = R(ramLoad),
            },
            ["net"] = new Dictionary<string, object?> { ["u"] = R(up), ["d"] = R(down) },
            ["bat"] = new Dictionary<string, object?>
            {
                ["p"] = R(Pick(Bat, SensorType.Level, "Charge Level")),
                ["c"] = charging,
                ["w"] = R(charging ? charge ?? both : drain ?? (both.HasValue ? Math.Abs(both.Value) : null)),
            },
            ["dsk"] = new Dictionary<string, object?>
            {
                ["t"] = R(Pick(Disk, SensorType.Temperature, "Composite Temperature", "Temperature")),
                ["l"] = R(Pick(Disk, SensorType.Load, "Total Activity")),
            },
        };
    }
}
