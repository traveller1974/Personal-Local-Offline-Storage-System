using System.IO;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using LocalStockManager.Core;
using LocalStockManager.Core.Recognition;

namespace LocalStockManager.Platform;

/// <summary>照片预处理（平台层，待 Windows 验收）：压缩到策略尺寸、长图分段、框选与手工四角校正。
/// 不用 OpenCvSharp：自动找表格降级为手工框选/四角，父母对着照片拖就行。</summary>
public static class ImagePrep
{
    public static BitmapSource Load(string path, int? decodePixelWidth = null)
    {
        var full = Path.GetFullPath(path);
        // 一次性读入内存并立即关掉文件句柄，避免图片文件被软件长期占用导致换图、清理或备份失败。
        var bytes = ProductPhotoInfo.ReadAllBytesNonLocking(full);
        if (bytes.Length == 0) throw new InvalidDataException("图片文件为空。");
        var angle = ReadExifRotation(bytes);

        using var ms = new MemoryStream(bytes, writable: false);
        var image = new BitmapImage();
        image.BeginInit();
        image.StreamSource = ms;
        image.CacheOption = BitmapCacheOption.OnLoad;
        image.CreateOptions = BitmapCreateOptions.IgnoreImageCache;
        if (decodePixelWidth is > 0) image.DecodePixelWidth = decodePixelWidth.Value;
        image.EndInit();
        image.Freeze();

        // 手机拍的照片常带 EXIF 旋转标记，按标记转正免得父母每次手动转。
        if (angle == 0) return image;
        var rotated = new TransformedBitmap(image, new RotateTransform(angle));
        rotated.Freeze();
        return rotated;
    }

    private static int ReadExifRotation(byte[] bytes)
    {
        try
        {
            using var stream = new MemoryStream(bytes, writable: false);
            var decoder = BitmapDecoder.Create(stream, BitmapCreateOptions.DelayCreation, BitmapCacheOption.None);
            if (decoder.Frames.Count > 0 && decoder.Frames[0].Metadata is BitmapMetadata meta &&
                meta.ContainsQuery("/app1/ifd/{ushort=274}") &&
                meta.GetQuery("/app1/ifd/{ushort=274}") is ushort orientation)
            {
                return orientation switch { 3 => 180, 6 => 90, 8 => 270, _ => 0 };
            }
        }
        catch { /* 读不到方向信息就按原图显示 */ }
        return 0;
    }

    public static void SaveJpeg(BitmapSource source, string path, int quality = RecognitionPolicy.JpegQuality)
    {
        var encoder = new JpegBitmapEncoder { QualityLevel = quality };
        encoder.Frames.Add(BitmapFrame.Create(source));
        using var stream = File.Create(path); encoder.Save(stream);
    }

    public sealed record Prepared(string Path, byte[] Bytes, BitmapSource Bitmap, RecognitionPolicy.ImageDecision Decision);
    /// <summary>确认截图后才调用：按策略压尺寸/重编码，产出真正上传的那张图。</summary>
    public static Prepared PrepareForUpload(BitmapSource source, string workDirectory)
    {
        Directory.CreateDirectory(workDirectory);
        var decision = RecognitionPolicy.DecideImage(source.PixelWidth, source.PixelHeight, long.MaxValue);
        BitmapSource bitmap = source;
        if (decision.Width != source.PixelWidth || decision.Height != source.PixelHeight)
            bitmap = new TransformedBitmap(source, new ScaleTransform(
                (double)decision.Width / source.PixelWidth, (double)decision.Height / source.PixelHeight));
        var path = Path.Combine(workDirectory, $"upload-{Guid.NewGuid():N}.jpg");
        SaveJpeg(bitmap, path);
        return new(path, File.ReadAllBytes(path), bitmap, decision);
    }

    /// <summary>长图分段图（整图之外最多 4 张，交界重叠）；普通货单返回空。</summary>
    public static IReadOnlyList<string> Segments(BitmapSource source, string workDirectory)
    {
        var plan = RecognitionPolicy.PlanSegments(source.PixelWidth, source.PixelHeight);
        var paths = new List<string>();
        foreach (var segment in plan)
        {
            var crop = new CroppedBitmap(source, new Int32Rect(0, segment.Y, source.PixelWidth, segment.Height));
            var path = Path.Combine(workDirectory, $"segment-{paths.Count}-{Guid.NewGuid():N}.jpg");
            SaveJpeg(crop, path); paths.Add(path);
        }
        return paths;
    }

    public static BitmapSource CropBox(BitmapSource source, Rect normalized)
    {
        var x = Math.Clamp((int)(normalized.X * source.PixelWidth), 0, source.PixelWidth - 1);
        var y = Math.Clamp((int)(normalized.Y * source.PixelHeight), 0, source.PixelHeight - 1);
        var w = Math.Clamp((int)(normalized.Width * source.PixelWidth), 1, source.PixelWidth - x);
        var h = Math.Clamp((int)(normalized.Height * source.PixelHeight), 1, source.PixelHeight - y);
        return new CroppedBitmap(source, new Int32Rect(x, y, w, h));
    }

    public static BitmapSource Rotate90(BitmapSource source) =>
        new TransformedBitmap(source, new RotateTransform(90));

    /// <summary>手工四角校正：左上→右上→右下→左下，双线性映射拉正（替代 OpenCvSharp 透视变换）。</summary>
    public static BitmapSource WarpQuad(BitmapSource source, IReadOnlyList<Point> normalizedCorners)
    {
        if (normalizedCorners.Count != 4) throw new BusinessException("请依次点表格的四个角：左上、右上、右下、左下。");
        var corners = normalizedCorners.Select(p => new Point(p.X * source.PixelWidth, p.Y * source.PixelHeight)).ToArray();
        double Edge(Point a, Point b) => Math.Sqrt(Math.Pow(a.X - b.X, 2) + Math.Pow(a.Y - b.Y, 2));
        var width = Math.Clamp((int)((Edge(corners[0], corners[1]) + Edge(corners[3], corners[2])) / 2), 1, RecognitionPolicy.MaxLongEdge);
        var height = Math.Clamp((int)((Edge(corners[0], corners[3]) + Edge(corners[1], corners[2])) / 2), 1, RecognitionPolicy.MaxLongEdge);
        if (width < 20 || height < 20) throw new BusinessException("四个角点得太近了，请重新点表格外围的四个角。");
        var bgra = new FormatConvertedBitmap(source, PixelFormats.Bgra32, null, 0);
        var stride = bgra.PixelWidth * 4; var pixels = new byte[stride * bgra.PixelHeight];
        bgra.CopyPixels(pixels, stride, 0);
        var output = new byte[width * height * 4];
        for (var y = 0; y < height; y++)
        for (var x = 0; x < width; x++)
        {
            var u = width == 1 ? 0 : (double)x / (width - 1);
            var v = height == 1 ? 0 : (double)y / (height - 1);
            var top = Lerp(corners[0], corners[1], u); var bottom = Lerp(corners[3], corners[2], u);
            var point = Lerp(top, bottom, v);
            var sx = Math.Clamp((int)Math.Round(point.X), 0, bgra.PixelWidth - 1);
            var sy = Math.Clamp((int)Math.Round(point.Y), 0, bgra.PixelHeight - 1);
            Array.Copy(pixels, sy * stride + sx * 4, output, (y * width + x) * 4, 4);
        }
        var result = BitmapSource.Create(width, height, 96, 96, PixelFormats.Bgra32, null, output, width * 4);
        result.Freeze(); return result;
    }
    private static Point Lerp(Point a, Point b, double t) => new(a.X + (b.X - a.X) * t, a.Y + (b.Y - a.Y) * t);
}
