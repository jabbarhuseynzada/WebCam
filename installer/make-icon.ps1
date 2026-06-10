# Builds the app icons from the camera.png logo in assets/:
#   - windows/PhoneCam/app.ico (multi-size, embedded in the exe + installer)
#   - android mipmap-*/ic_launcher_foreground.png (adaptive launcher icon layers)
# Near-white background pixels become transparent; content is center-cropped square.
# Run with Windows PowerShell (powershell.exe) so System.Drawing is available.
param(
    [string]$Source = "$PSScriptRoot\..\assets\camera.png",
    [string]$Output = "$PSScriptRoot\..\windows\PhoneCam\app.ico",
    [string]$AndroidRes = "$PSScriptRoot\..\android\app\src\main\res"
)

Add-Type -AssemblyName System.Drawing
Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @"
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.IO;
using System.Runtime.InteropServices;

public static class IconMaker {
    // Loads the source, makes near-white transparent, returns it plus the square
    // content crop rectangle.
    static Bitmap Prepare(string srcPath, out Rectangle crop) {
        Bitmap src;
        using (var loaded = new Bitmap(srcPath)) {
            src = new Bitmap(loaded.Width, loaded.Height, PixelFormat.Format32bppArgb);
            using (var g = Graphics.FromImage(src))
                g.DrawImage(loaded, 0, 0, loaded.Width, loaded.Height);
        }
        int minX = src.Width, minY = src.Height, maxX = -1, maxY = -1;
        var rect = new Rectangle(0, 0, src.Width, src.Height);
        var d = src.LockBits(rect, ImageLockMode.ReadWrite, PixelFormat.Format32bppArgb);
        byte[] px = new byte[d.Stride * d.Height];
        Marshal.Copy(d.Scan0, px, 0, px.Length);
        for (int y = 0; y < src.Height; y++)
            for (int x = 0; x < src.Width; x++) {
                int i = y * d.Stride + x * 4;
                if (px[i] >= 243 && px[i + 1] >= 243 && px[i + 2] >= 243) {
                    px[i + 3] = 0;
                } else {
                    if (x < minX) minX = x;
                    if (x > maxX) maxX = x;
                    if (y < minY) minY = y;
                    if (y > maxY) maxY = y;
                }
            }
        Marshal.Copy(px, 0, d.Scan0, px.Length);
        src.UnlockBits(d);
        if (maxX < 0) { minX = 0; minY = 0; maxX = src.Width - 1; maxY = src.Height - 1; }

        int bw = maxX - minX + 1, bh = maxY - minY + 1;
        int side = Math.Min(Math.Max(bw, bh), Math.Min(src.Width, src.Height));
        int sx = Math.Max(0, Math.Min(minX - (side - bw) / 2, src.Width - side));
        int sy = Math.Max(0, Math.Min(minY - (side - bh) / 2, src.Height - side));
        crop = new Rectangle(sx, sy, side, side);
        return src;
    }

    static Bitmap Render(Bitmap src, Rectangle crop, int canvas, double contentFrac) {
        var bmp = new Bitmap(canvas, canvas, PixelFormat.Format32bppArgb);
        using (var g = Graphics.FromImage(bmp)) {
            g.InterpolationMode = InterpolationMode.HighQualityBicubic;
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.PixelOffsetMode = PixelOffsetMode.HighQuality;
            int content = (int)(canvas * contentFrac);
            int off = (canvas - content) / 2;
            g.DrawImage(src, new Rectangle(off, off, content, content), crop, GraphicsUnit.Pixel);
        }
        return bmp;
    }

    // Adaptive-icon foreground layers: content sits in the inner ~60% (the launcher
    // masks the outer region away).
    public static void MakeAndroid(string srcPath, string resDir) {
        Rectangle crop;
        using (var src = Prepare(srcPath, out crop)) {
            int[] sizes = { 108, 162, 216, 324, 432 };
            string[] dirs = { "mipmap-mdpi", "mipmap-hdpi", "mipmap-xhdpi",
                              "mipmap-xxhdpi", "mipmap-xxxhdpi" };
            for (int k = 0; k < sizes.Length; k++) {
                string dir = Path.Combine(resDir, dirs[k]);
                Directory.CreateDirectory(dir);
                using (var bmp = Render(src, crop, sizes[k], 0.60))
                    bmp.Save(Path.Combine(dir, "ic_launcher_foreground.png"), ImageFormat.Png);
            }
        }
    }

    public static void Make(string srcPath, string icoPath) {
        using (var loaded = new Bitmap(srcPath))
        using (var src = new Bitmap(loaded.Width, loaded.Height, PixelFormat.Format32bppArgb)) {
            using (var g = Graphics.FromImage(src))
                g.DrawImage(loaded, 0, 0, loaded.Width, loaded.Height);

            // Near-white -> transparent, and find the content bounding box.
            int minX = src.Width, minY = src.Height, maxX = -1, maxY = -1;
            var rect = new Rectangle(0, 0, src.Width, src.Height);
            var d = src.LockBits(rect, ImageLockMode.ReadWrite, PixelFormat.Format32bppArgb);
            byte[] px = new byte[d.Stride * d.Height];
            Marshal.Copy(d.Scan0, px, 0, px.Length);
            for (int y = 0; y < src.Height; y++)
                for (int x = 0; x < src.Width; x++) {
                    int i = y * d.Stride + x * 4;
                    if (px[i] >= 243 && px[i + 1] >= 243 && px[i + 2] >= 243) {
                        px[i + 3] = 0;
                    } else {
                        if (x < minX) minX = x;
                        if (x > maxX) maxX = x;
                        if (y < minY) minY = y;
                        if (y > maxY) maxY = y;
                    }
                }
            Marshal.Copy(px, 0, d.Scan0, px.Length);
            src.UnlockBits(d);
            if (maxX < 0) { minX = 0; minY = 0; maxX = src.Width - 1; maxY = src.Height - 1; }

            // Square crop centered on the content, clamped to the bitmap.
            int bw = maxX - minX + 1, bh = maxY - minY + 1;
            int side = Math.Min(Math.Max(bw, bh), Math.Min(src.Width, src.Height));
            int sx = Math.Max(0, Math.Min(minX - (side - bw) / 2, src.Width - side));
            int sy = Math.Max(0, Math.Min(minY - (side - bh) / 2, src.Height - side));

            int[] sizes = { 256, 128, 64, 48, 32, 24, 16 };
            var pngs = new List<byte[]>();
            foreach (int s in sizes) {
                using (var canvas = new Bitmap(s, s, PixelFormat.Format32bppArgb)) {
                    using (var g = Graphics.FromImage(canvas)) {
                        g.InterpolationMode = InterpolationMode.HighQualityBicubic;
                        g.SmoothingMode = SmoothingMode.AntiAlias;
                        g.PixelOffsetMode = PixelOffsetMode.HighQuality;
                        int pad = s / 16;
                        g.DrawImage(src, new Rectangle(pad, pad, s - 2 * pad, s - 2 * pad),
                                    new Rectangle(sx, sy, side, side), GraphicsUnit.Pixel);
                    }
                    using (var ms = new MemoryStream()) {
                        canvas.Save(ms, ImageFormat.Png);
                        pngs.Add(ms.ToArray());
                    }
                }
            }

            // ICO container with PNG-compressed entries (supported since Vista).
            using (var fs = new FileStream(icoPath, FileMode.Create))
            using (var w = new BinaryWriter(fs)) {
                w.Write((ushort)0); w.Write((ushort)1); w.Write((ushort)sizes.Length);
                int offset = 6 + 16 * sizes.Length;
                for (int k = 0; k < sizes.Length; k++) {
                    int s = sizes[k];
                    w.Write((byte)(s == 256 ? 0 : s));
                    w.Write((byte)(s == 256 ? 0 : s));
                    w.Write((byte)0); w.Write((byte)0);
                    w.Write((ushort)1); w.Write((ushort)32);
                    w.Write(pngs[k].Length); w.Write(offset);
                    offset += pngs[k].Length;
                }
                foreach (var p in pngs) w.Write(p);
            }
        }
    }
}
"@

[IconMaker]::Make((Resolve-Path $Source).Path, $Output)
Write-Host "Wrote $Output"
[IconMaker]::MakeAndroid((Resolve-Path $Source).Path, (Resolve-Path $AndroidRes).Path)
Write-Host "Wrote Android launcher foregrounds under $AndroidRes\mipmap-*"
