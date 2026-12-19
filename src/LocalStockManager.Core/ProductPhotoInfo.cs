namespace LocalStockManager.Core;

public enum ProductPhotoStatus
{
    None,
    Ready,
    Missing,
    InvalidPath,
    Corrupted
}

public sealed record ProductPhotoCheck(
    ProductPhotoStatus Status,
    string? FullPath,
    string ShortLabel,
    string DetailMessage,
    long FileLength = 0,
    long LastWriteUtcTicks = 0)
{
    public bool HasPhotoPath => Status != ProductPhotoStatus.None;
    public bool IsReady => Status == ProductPhotoStatus.Ready && !string.IsNullOrEmpty(FullPath);
    public bool IsProblem => Status is ProductPhotoStatus.Missing or ProductPhotoStatus.InvalidPath or ProductPhotoStatus.Corrupted;
}

/// <summary>货品照片路径与文件状态检查（纯核心逻辑，不锁文件、不依赖 WPF）。</summary>
public static class ProductPhotoInfo
{
    public const string NoneShortLabel = "暂无照片";
    public const string NoneDetail = "还没配照片，点「添加照片」选一张车图，找货时一眼就能认出外形和颜色。";
    public const string MissingShortLabel = "照片不见了";
    public const string MissingDetail = "原照片文件不见了，点「换一张照片」重新选一张就行，不影响库存账。";
    public const string InvalidPathShortLabel = "照片打不开";
    public const string InvalidPathDetail = "照片路径异常打不开，点「换一张照片」重新选一张就行，不影响库存账。";
    public const string CorruptedShortLabel = "照片打不开";
    public const string CorruptedDetail = "这张照片文件已损坏打不开，点「换一张照片」重新选一张就行，不影响库存账。";

    /// <summary>检查货品照片文件是否就绪；读取文件头使用共享模式并立即释放句柄，不占用文件。</summary>
    public static ProductPhotoCheck Inspect(StockService service, string? relativePhotoPath)
    {
        if (string.IsNullOrWhiteSpace(relativePhotoPath))
            return new(ProductPhotoStatus.None, null, NoneShortLabel, NoneDetail);

        string fullPath;
        try
        {
            fullPath = service.AttachmentPath(relativePhotoPath);
        }
        catch (BusinessException)
        {
            return new(ProductPhotoStatus.InvalidPath, null, InvalidPathShortLabel, InvalidPathDetail);
        }

        if (!File.Exists(fullPath))
            return new(ProductPhotoStatus.Missing, fullPath, MissingShortLabel, MissingDetail);

        try
        {
            var info = new FileInfo(fullPath);
            if (info.Length < 8)
                return new(ProductPhotoStatus.Corrupted, fullPath, CorruptedShortLabel, CorruptedDetail, info.Length, info.LastWriteTimeUtc.Ticks);

            Span<byte> header = stackalloc byte[8];
            using (var fs = new FileStream(fullPath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
            {
                var read = fs.Read(header);
                if (read < 8 || !LooksLikeSupportedImage(header))
                    return new(ProductPhotoStatus.Corrupted, fullPath, CorruptedShortLabel, CorruptedDetail, info.Length, info.LastWriteTimeUtc.Ticks);
            }

            return new(ProductPhotoStatus.Ready, fullPath, "", "", info.Length, info.LastWriteTimeUtc.Ticks);
        }
        catch (IOException)
        {
            return new(ProductPhotoStatus.Corrupted, fullPath, CorruptedShortLabel, CorruptedDetail);
        }
        catch (UnauthorizedAccessException)
        {
            return new(ProductPhotoStatus.Corrupted, fullPath, CorruptedShortLabel, CorruptedDetail);
        }
    }

    /// <summary>校验常见 JPG / PNG 文件头，提前拦截空文件或明显损坏文件。</summary>
    public static bool LooksLikeSupportedImage(ReadOnlySpan<byte> header)
    {
        if (header.Length < 8) return false;
        var isJpeg = header[0] == 0xFF && header[1] == 0xD8 && header[2] == 0xFF;
        var isPng = header[0] == 0x89 && header[1] == 0x50 && header[2] == 0x4E && header[3] == 0x47
                 && header[4] == 0x0D && header[5] == 0x0A && header[6] == 0x1A && header[7] == 0x0A;
        return isJpeg || isPng;
    }

    /// <summary>用共享读模式一次性读入字节并立即关闭文件句柄，避免图片被长期占用。</summary>
    public static byte[] ReadAllBytesNonLocking(string fullPath)
    {
        using var fs = new FileStream(fullPath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
        var length = fs.Length;
        if (length == 0) return [];
        var buffer = new byte[length];
        var offset = 0;
        while (offset < buffer.Length)
        {
            var read = fs.Read(buffer, offset, buffer.Length - offset);
            if (read == 0) break;
            offset += read;
        }
        return offset == buffer.Length ? buffer : buffer[..offset];
    }
}
