using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.Runtime.InteropServices;
using System.Text.RegularExpressions;

namespace P4Deck;

/// Real Windows app icons for the board, rendered at 48x48 and packed as LVGL RGB565A8
/// (an RGB565 plane followed by an 8-bit alpha plane).
static class Icons
{
    public const int Size = 48;

    /// source: a shell parsing name (exe/lnk/folder path, "shell:Downloads",
    /// "shell:AppsFolder\<AppID>") or "file.dll,index".
    public static byte[]? Rgb565A8(string source)
    {
        byte[]? result = null;
        // Shell imaging wants an STA thread.
        var t = new Thread(() => { try { using var b = Load(source); if (b != null) result = Pack(b); } catch (Exception e) { Log.Write($"icon {source}: {e.Message}"); } });
        t.SetApartmentState(ApartmentState.STA);
        t.Start();
        t.Join(5000);
        return result;
    }

    static Bitmap? Load(string source)
    {
        var m = Regex.Match(source, @"^(.+\.(dll|exe|ico))\s*,\s*(-?\d+)$", RegexOptions.IgnoreCase);
        if (m.Success)
        {
            var large = new IntPtr[1];
            if (ExtractIconEx(Environment.ExpandEnvironmentVariables(m.Groups[1].Value), int.Parse(m.Groups[3].Value), large, null, 1) == 0 || large[0] == IntPtr.Zero) return null;
            try { using var ico = Icon.FromHandle(large[0]); return Scale(ico.ToBitmap()); }
            finally { DestroyIcon(large[0]); }
        }

        var iid = typeof(IShellItemImageFactory).GUID;
        SHCreateItemFromParsingName(Environment.ExpandEnvironmentVariables(source), IntPtr.Zero, ref iid, out var factory);
        factory.GetImage(new SIZE { cx = 96, cy = 96 }, 0x4 /*ICONONLY*/ | 0x1 /*BIGGERSIZEOK*/, out IntPtr hbm);
        try { return Scale(FromHBitmap(hbm)); }
        finally { DeleteObject(hbm); Marshal.ReleaseComObject(factory); }
    }

    /// HBITMAP from the shell is 32bpp premultiplied BGRA; Image.FromHbitmap would drop alpha.
    static Bitmap FromHBitmap(IntPtr hbm)
    {
        GetObject(hbm, Marshal.SizeOf<BITMAP>(), out BITMAP bm);
        int w = bm.bmWidth, h = bm.bmHeight;
        var bi = new BITMAPINFOHEADER { biSize = Marshal.SizeOf<BITMAPINFOHEADER>(), biWidth = w, biHeight = -h, biPlanes = 1, biBitCount = 32 };
        var px = new byte[w * h * 4];
        var dc = GetDC(IntPtr.Zero);
        GetDIBits(dc, hbm, 0, (uint)h, px, ref bi, 0);
        ReleaseDC(IntPtr.Zero, dc);
        var bmp = new Bitmap(w, h, PixelFormat.Format32bppPArgb);
        var data = bmp.LockBits(new Rectangle(0, 0, w, h), ImageLockMode.WriteOnly, PixelFormat.Format32bppPArgb);
        Marshal.Copy(px, 0, data.Scan0, px.Length);
        bmp.UnlockBits(data);
        return bmp;
    }

    static Bitmap Scale(Bitmap src)
    {
        var dst = new Bitmap(Size, Size, PixelFormat.Format32bppArgb);
        using (var g = Graphics.FromImage(dst))
        {
            g.InterpolationMode = InterpolationMode.HighQualityBicubic;
            g.PixelOffsetMode = PixelOffsetMode.HighQuality;
            g.CompositingMode = CompositingMode.SourceCopy;
            g.DrawImage(src, 0, 0, Size, Size);
        }
        src.Dispose();
        return dst;
    }

    static byte[] Pack(Bitmap b)
    {
        var data = b.LockBits(new Rectangle(0, 0, Size, Size), ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
        var px = new byte[Size * Size * 4];
        Marshal.Copy(data.Scan0, px, 0, px.Length);
        b.UnlockBits(data);
        var outp = new byte[Size * Size * 3];
        int a0 = Size * Size * 2;
        for (int i = 0; i < Size * Size; i++)
        {
            byte bl = px[i * 4], gr = px[i * 4 + 1], rd = px[i * 4 + 2], al = px[i * 4 + 3];
            ushort c = al == 0 ? (ushort)0 : (ushort)(((rd >> 3) << 11) | ((gr >> 2) << 5) | (bl >> 3));
            outp[i * 2] = (byte)c;
            outp[i * 2 + 1] = (byte)(c >> 8);
            outp[a0 + i] = al;
        }
        return outp;
    }

    [StructLayout(LayoutKind.Sequential)] struct SIZE { public int cx, cy; }
    [StructLayout(LayoutKind.Sequential)] struct BITMAP { public int bmType, bmWidth, bmHeight, bmWidthBytes; public ushort bmPlanes, bmBitsPixel; public IntPtr bmBits; }
    [StructLayout(LayoutKind.Sequential)] struct BITMAPINFOHEADER { public int biSize, biWidth, biHeight; public ushort biPlanes, biBitCount; public int biCompression, biSizeImage, biXPelsPerMeter, biYPelsPerMeter, biClrUsed, biClrImportant; }

    [ComImport, Guid("bcc18b79-ba16-442f-80c4-8a59c30c463b"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IShellItemImageFactory { void GetImage(SIZE size, int flags, out IntPtr phbm); }

    [DllImport("shell32.dll", CharSet = CharSet.Unicode, PreserveSig = false)]
    static extern void SHCreateItemFromParsingName(string path, IntPtr pbc, ref Guid riid, [MarshalAs(UnmanagedType.Interface)] out IShellItemImageFactory item);
    [DllImport("shell32.dll", CharSet = CharSet.Unicode)] static extern uint ExtractIconEx(string file, int index, IntPtr[] large, IntPtr[]? small, uint n);
    [DllImport("user32.dll")] static extern bool DestroyIcon(IntPtr h);
    [DllImport("gdi32.dll")] static extern bool DeleteObject(IntPtr h);
    [DllImport("gdi32.dll")] static extern int GetObject(IntPtr h, int size, out BITMAP bm);
    [DllImport("gdi32.dll")] static extern int GetDIBits(IntPtr dc, IntPtr hbm, uint start, uint lines, byte[] bits, ref BITMAPINFOHEADER bi, uint usage);
    [DllImport("user32.dll")] static extern IntPtr GetDC(IntPtr h);
    [DllImport("user32.dll")] static extern int ReleaseDC(IntPtr h, IntPtr dc);
}
