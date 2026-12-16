using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace LocalStockManager.Core.Recognition;

/// <summary>识别省钱策略：压缩、分段、缓存、补充请求、分级升级。全部纯决策，Linux 可测，不发请求。</summary>
public static class RecognitionPolicy
{
    // 长边上限 2560：货单小字在 2000px 以上基本可读，再大只涨输入用量不涨准确率；JPEG 质量 85 保小字边缘。
    public const int MaxLongEdge = 2560;
    public const int JpegQuality = 85;
    public const long MaxUploadBytes = 2 * 1024 * 1024;
    public const int MaxSegments = 4; // 原最多 8 张分段图，收紧到 4：整图+4 段已覆盖长单，少付输入费
    public const int SegmentOverlap = 60;
    public static readonly TimeSpan TotalBudget = TimeSpan.FromSeconds(180);
    public static readonly TimeSpan RequestTimeout = TimeSpan.FromSeconds(90);

    public sealed record ImageDecision(int Width, int Height, bool Reencode, string Reason);
    public static ImageDecision DecideImage(int width, int height, long bytes)
    {
        if (width <= 0 || height <= 0) throw new RecognitionException("这张照片读不出来，请换一张清楚的照片。");
        var scale = Math.Min(1.0, (double)MaxLongEdge / Math.Max(width, height));
        var w = Math.Max(1, (int)Math.Round(width * scale));
        var h = Math.Max(1, (int)Math.Round(height * scale));
        var reencode = scale < 1 || bytes > MaxUploadBytes;
        return new(w, h, reencode, reencode
            ? $"照片太大，上传前压到 {w}×{h}，小字还能看清，少花识别费。"
            : "照片大小合适，直接识别。");
    }

    public sealed record Segment(int Y, int Height);
    /// <summary>分段只在长图触发：高宽比≥1.8 且高≥1800。普通货单只发整图一张。</summary>
    public static IReadOnlyList<Segment> PlanSegments(int width, int height)
    {
        if (width <= 0 || height < 1800 || height < width * 1.8) return [];
        var count = Math.Min(MaxSegments, Math.Max(2, (int)Math.Ceiling(height / (width * 1.4))));
        var slice = (int)Math.Ceiling((double)height / count);
        return Enumerable.Range(0, count).Select(i =>
        {
            var y = Math.Max(0, i * slice - (i == 0 ? 0 : SegmentOverlap));
            return new Segment(y, Math.Min(height - y, slice + (i == 0 ? 0 : SegmentOverlap)));
        }).ToArray();
    }

    /// <summary>置信不足判断：缺数量/名称、实发列未确认、有提示，都建议（不自动）升级。</summary>
    public static IReadOnlyList<string> UpgradeReasons(RecognitionResult result)
    {
        var reasons = new List<string>();
        if (result.Rows.Count == 0) reasons.Add("没有认出货品行");
        if (!result.ActualQuantityColumn) reasons.Add("没确认哪一列是实发数量");
        var missingQty = result.Rows.Count(r => !RecognitionParser.Quantity(r.RawQuantity, out _));
        if (missingQty > 0) reasons.Add($"有 {missingQty} 行数量没认出来");
        var missingName = result.Rows.Count(r => r.Name.Length == 0 && r.Spec.Length == 0);
        if (missingName > 0) reasons.Add($"有 {missingName} 行货品没认出来");
        var issues = result.Rows.Count(r => r.Issues.Count > 0);
        if (issues > 0) reasons.Add($"有 {issues} 行标了不清楚");
        return reasons;
    }

    /// <summary>单次预估费用（元，估算）：按用户实测 DeepSeek 一次约 0.01 元、千问更便宜定锚，分段图每张加一点。</summary>
    public static decimal EstimateCostYuan(RecognitionProviderKind provider, int segmentCount = 0) =>
        provider == RecognitionProviderKind.DeepSeek ? 0.010m + 0.002m * Math.Min(segmentCount, MaxSegments)
                                                     : 0.003m;
    public static string CostText(RecognitionProviderKind provider, int segmentCount = 0) =>
        $"预估约 {EstimateCostYuan(provider, segmentCount):0.000} 元（估算，实际按服务商账单）";

    /// <summary>数量校验（双路径与离线共用）：实发优先由解析器保证；这里只提示矛盾，绝不凑数。</summary>
    public static IReadOnlyList<string> QuantityWarnings(RecognizedRow row, bool actualColumnConfirmed)
    {
        var warnings = new List<string>();
        if (!actualColumnConfirmed) warnings.Add("没确认实发列，数量请对照照片填");
        if (row.RawQuantity.Length == 0) warnings.Add("数量没认出来，请对照照片填");
        else if (!RecognitionParser.Quantity(row.RawQuantity, out _)) warnings.Add($"数量“{row.RawQuantity}”看不清，请对照照片改");
        long? Candidate(string header) => row.QuantityCandidates
            .Where(c => c.Header.Contains(header, StringComparison.Ordinal))
            .Select(c => RecognitionParser.Quantity(c.Value, out var v) ? v : (long?)null)
            .FirstOrDefault(v => v != null);
        var plan = Candidate("计划"); var actual = Candidate("实发"); var shortage = Candidate("欠发");
        if (plan != null && actual != null && shortage != null && plan != actual + shortage)
            warnings.Add("计划、实发、欠发三列对不上，请对照照片核对（软件不替你凑数）");
        return warnings;
    }

    public static bool HasMissingFields(RecognitionResult result) =>
        result.Rows.Any(r => r.Name.Length == 0 && r.Spec.Length == 0
            || !RecognitionParser.Quantity(r.RawQuantity, out _));
}

/// <summary>同图缓存：确认截图 SHA-256 + 服务商/模型为键，命中不付费；设置里可一键清除。</summary>
public sealed class RecognitionCache(string directory)
{
    public string DirectoryPath { get; } = directory;
    public static string KeyFor(byte[] imageBytes, RecognitionProviderKind provider, string model) =>
        $"{Convert.ToHexString(SHA256.HashData(imageBytes))}-{provider}-{model}";
    private string PathFor(string key) => Path.Combine(DirectoryPath,
        string.Concat(key.Select(c => char.IsAsciiLetterOrDigit(c) || c == '-' ? c : '_')) + ".json");
    public RecognitionResult? TryGet(byte[] imageBytes, RecognitionProviderKind provider, string model)
    {
        try
        {
            var path = PathFor(KeyFor(imageBytes, provider, model));
            return File.Exists(path)
                ? JsonSerializer.Deserialize<RecognitionResult>(File.ReadAllText(path), RecognitionJson.Options)
                : null;
        }
        catch { return null; } // 缓存坏了就当没有，重新识别，不挡正事
    }
    public void Put(byte[] imageBytes, RecognitionProviderKind provider, string model, RecognitionResult result)
    {
        try
        {
            Directory.CreateDirectory(DirectoryPath);
            File.WriteAllText(PathFor(KeyFor(imageBytes, provider, model)),
                JsonSerializer.Serialize(result, RecognitionJson.Options), Encoding.UTF8);
        }
        catch { /* 缓存写不进不影响识别结果 */ }
    }
    public int Count => Directory.Exists(DirectoryPath) ? Directory.GetFiles(DirectoryPath, "*.json").Length : 0;
    public void Clear()
    {
        if (!Directory.Exists(DirectoryPath)) return;
        foreach (var file in Directory.GetFiles(DirectoryPath, "*.json")) File.Delete(file);
    }
}

public sealed record RecognitionOptions(bool SupplementEnabled = false); // 补充请求默认关，设置里可开

public sealed record OrchestratedResult(RecognitionResult Result, bool FromCache, bool Supplemented);

/// <summary>一次识别的纪律：先查缓存、180 秒总预算、可取消、不自动重试、不静默切换；
/// 补充请求仅在设置打开+缺字段+有纠错参考时最多一次，结果对不上保留首轮。</summary>
public sealed class RecognitionOrchestrator(RecognitionCache? cache, RecognitionOptions options)
{
    public async Task<OrchestratedResult> RunAsync(RecognitionProviderKind provider, string model, byte[] imageBytes,
        Func<bool, CancellationToken, Task<RecognitionResult>> call, bool hasCorrectionExamples,
        CancellationToken cancellationToken = default)
    {
        if (cache?.TryGet(imageBytes, provider, model) is { } cached)
            return new(cached, true, false);
        using var budget = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
        budget.CancelAfter(RecognitionPolicy.TotalBudget);
        RecognitionResult result;
        try { result = await call(false, budget.Token); }
        catch (OperationCanceledException) when (!cancellationToken.IsCancellationRequested)
        { throw new RecognitionException("识别等太久了（超过3分钟），已停下。照片和填写都还在，可以再点一次。"); }
        var supplemented = false;
        if (options.SupplementEnabled && hasCorrectionExamples && RecognitionPolicy.HasMissingFields(result))
        {
            try
            {
                var second = await call(true, budget.Token);
                if (Consistent(result, second)) { result = second; supplemented = true; }
            }
            catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested) { throw; }
            catch { /* 补充失败保留首轮，不重试 */ }
        }
        cache?.Put(imageBytes, provider, model, result);
        return new(result, false, supplemented);
    }
    private static bool Consistent(RecognitionResult a, RecognitionResult b) =>
        a.Rows.Count == b.Rows.Count && a.Rows.Zip(b.Rows).All(p =>
            p.First.OriginalOrder == p.Second.OriginalOrder && p.First.RawName == p.Second.RawName
            && p.First.RawQuantity == p.Second.RawQuantity);
}
