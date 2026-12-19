using System.IO;
using System.Windows.Media.Imaging;
using LocalStockManager.Core;

namespace LocalStockManager.Platform;

public sealed record ProductPhotoDisplay(
    ProductPhotoStatus Status,
    BitmapSource? Image,
    string ShortLabel,
    string DetailMessage)
{
    public bool HasImage => Status == ProductPhotoStatus.Ready && Image != null;
    public bool IsNone => Status == ProductPhotoStatus.None;
    public bool IsProblem => Status is ProductPhotoStatus.Missing or ProductPhotoStatus.InvalidPath or ProductPhotoStatus.Corrupted;
    public bool IsMissing => Status == ProductPhotoStatus.Missing;
    public bool IsCorrupted => Status is ProductPhotoStatus.InvalidPath or ProductPhotoStatus.Corrupted;

    public static ProductPhotoDisplay Empty { get; } =
        new(ProductPhotoStatus.None, null, ProductPhotoInfo.NoneShortLabel, ProductPhotoInfo.NoneDetail);
}

/// <summary>货品缩略图/预览图按需解码与有界 LRU 缓存。
/// 1) 键绑定具体文件路径 + 尺寸 + 文件长度 + 修改时间，不同颜色/不同货品绝不串图；
/// 2) 列表只解码缩略图宽度（默认 200px），避免把整张原图塞进列表导致滚动卡顿；
/// 3) 全程内存流解码，读完即释放文件句柄，不锁磁盘文件。</summary>
public static class ProductPhotoLoader
{
    public const int ListThumbnailWidth = 300;
    public const int PreviewWidth = 440;
    public const int ViewerWidth = 1400;
    private const int MaxCacheEntries = 256;

    private readonly record struct CacheKey(string FullPath, int DecodeWidth, long LastWriteUtcTicks, long FileLength);
    private sealed class CacheEntry(CacheKey key, BitmapSource bitmap)
    {
        public CacheKey Key { get; } = key;
        public BitmapSource Bitmap { get; } = bitmap;
    }

    private static readonly object Gate = new();
    private static readonly Dictionary<CacheKey, LinkedListNode<CacheEntry>> Map = new();
    private static readonly LinkedList<CacheEntry> Lru = new();

    public static ProductPhotoDisplay Load(StockService service, string? relativePhotoPath, int decodeWidth = ListThumbnailWidth)
    {
        var check = ProductPhotoInfo.Inspect(service, relativePhotoPath);
        if (!check.IsReady || check.FullPath == null)
            return new(check.Status, null, check.ShortLabel, check.DetailMessage);

        var key = new CacheKey(check.FullPath, decodeWidth, check.LastWriteUtcTicks, check.FileLength);
        lock (Gate)
        {
            if (Map.TryGetValue(key, out var node))
            {
                Lru.Remove(node);
                Lru.AddFirst(node);
                return new(ProductPhotoStatus.Ready, node.Value.Bitmap, "", "");
            }
        }

        try
        {
            var bitmap = ImagePrep.Load(check.FullPath, decodeWidth);
            lock (Gate)
            {
                if (!Map.ContainsKey(key))
                {
                    var node = new LinkedListNode<CacheEntry>(new CacheEntry(key, bitmap));
                    Lru.AddFirst(node);
                    Map[key] = node;
                    while (Map.Count > MaxCacheEntries && Lru.Last is { } oldest)
                    {
                        Lru.RemoveLast();
                        Map.Remove(oldest.Value.Key);
                    }
                }
            }
            return new(ProductPhotoStatus.Ready, bitmap, "", "");
        }
        catch
        {
            return new(ProductPhotoStatus.Corrupted, null, ProductPhotoInfo.CorruptedShortLabel, ProductPhotoInfo.CorruptedDetail);
        }
    }

    /// <summary>预览刚在电脑里选中的本地照片文件（尚未保存进库存库时使用），同样不锁原文件。</summary>
    public static ProductPhotoDisplay LoadLocalPreview(string? fullPath, int decodeWidth = PreviewWidth)
    {
        if (string.IsNullOrWhiteSpace(fullPath))
            return ProductPhotoDisplay.Empty;
        if (!File.Exists(fullPath))
            return new(ProductPhotoStatus.Missing, null, ProductPhotoInfo.MissingShortLabel, "选中的照片文件不见了，请重新选一张。");

        try
        {
            var bitmap = ImagePrep.Load(fullPath, decodeWidth);
            return new(ProductPhotoStatus.Ready, bitmap, "", "");
        }
        catch
        {
            return new(ProductPhotoStatus.Corrupted, null, ProductPhotoInfo.CorruptedShortLabel, "这张照片打不开，换一张正常的 JPG 或 PNG 照片试试。");
        }
    }

    public static void ClearCache()
    {
        lock (Gate)
        {
            Map.Clear();
            Lru.Clear();
        }
    }
}
