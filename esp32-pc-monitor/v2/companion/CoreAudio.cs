using System.Runtime.InteropServices;
using NAudio.CoreAudioApi;

namespace P4Deck;

/// Output devices, master volume/mute (NAudio Core Audio wrapper), and switching the default
/// output device (IPolicyConfig, the same API the Windows sound panel uses).
/// Call only from the DeckService worker (MTA).
static class CoreAudio
{
    public record Device(string Id, string Name);

    static readonly MMDeviceEnumerator Enum = new();

    public static List<Device> Outputs(out int current)
    {
        current = -1;
        string? defId = null;
        try { using var d = Enum.GetDefaultAudioEndpoint(DataFlow.Render, Role.Multimedia); defId = d.ID; } catch { }
        var list = new List<Device>();
        foreach (var d in Enum.EnumerateAudioEndPoints(DataFlow.Render, DeviceState.Active))
        {
            list.Add(new Device(d.ID, d.FriendlyName));
            if (d.ID == defId) current = list.Count - 1;
            d.Dispose();
        }
        return list;
    }

    public static void SetDefault(string id)
    {
        var pc = (IPolicyConfig)new CPolicyConfigClient();
        pc.SetDefaultEndpoint(id, 0);   // console
        pc.SetDefaultEndpoint(id, 1);   // multimedia
        pc.SetDefaultEndpoint(id, 2);   // communications
        Marshal.ReleaseComObject(pc);
    }

    public static (int level, bool muted)? GetVolume()
    {
        try
        {
            using var d = Enum.GetDefaultAudioEndpoint(DataFlow.Render, Role.Multimedia);
            var v = d.AudioEndpointVolume;
            return ((int)Math.Round(v.MasterVolumeLevelScalar * 100), v.Mute);
        }
        catch { return null; }
    }

    public static void SetVolume(int pct)
    {
        using var d = Enum.GetDefaultAudioEndpoint(DataFlow.Render, Role.Multimedia);
        d.AudioEndpointVolume.MasterVolumeLevelScalar = Math.Clamp(pct, 0, 100) / 100f;
        if (pct > 0) d.AudioEndpointVolume.Mute = false;
    }

    [ComImport, Guid("870af99c-171d-4f9e-af0d-e63df40c2bc9")] class CPolicyConfigClient { }

    [ComImport, Guid("f8679f50-850a-41cf-9c72-430f290290c8"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IPolicyConfig
    {
        [PreserveSig] int GetMixFormat(string id, IntPtr f);
        [PreserveSig] int GetDeviceFormat(string id, bool d, IntPtr f);
        [PreserveSig] int ResetDeviceFormat(string id);
        [PreserveSig] int SetDeviceFormat(string id, IntPtr a, IntPtr b);
        [PreserveSig] int GetProcessingPeriod(string id, bool d, IntPtr a, IntPtr b);
        [PreserveSig] int SetProcessingPeriod(string id, IntPtr p);
        [PreserveSig] int GetShareMode(string id, IntPtr m);
        [PreserveSig] int SetShareMode(string id, IntPtr m);
        [PreserveSig] int GetPropertyValue(string id, IntPtr k, IntPtr v);
        [PreserveSig] int SetPropertyValue(string id, IntPtr k, IntPtr v);
        [PreserveSig] int SetDefaultEndpoint([MarshalAs(UnmanagedType.LPWStr)] string id, int role);
        [PreserveSig] int SetEndpointVisibility(string id, bool v);
    }
}
