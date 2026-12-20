using System.Text.Json;
using LocalStockManager.Core;
using LocalStockManager.Core.Recognition;
using Xunit;
using SharedRow = LocalStockManager.Core.Recognition.RecognizedRow;
using SharedResult = LocalStockManager.Core.Recognition.RecognitionResult;

namespace LocalStockManager.Tests;

public sealed class Stage3Tests : IDisposable
{
    private readonly string root = Path.Combine(Path.GetTempPath(), "stock-test-" + Guid.NewGuid().ToString("N"));
    public void Dispose() { try { Directory.Delete(root, true); } catch { } }
    private static SharedRow Row(string name = "小车", string spec = "A1", string qty = "2",
        IReadOnlyList<QuantityCandidate>? candidates = null, IReadOnlyList<string>? issues = null) =>
        new("1", name, name, "", spec, "", RecognitionProductType.Vehicle, "", qty, "辆", "", issues ?? [])
        { QuantityCandidates = candidates ?? [] };
    private static SharedResult Result(params SharedRow[] rows) =>
        new(rows, new Dictionary<RecognitionProductType, long?>(), [], true);

    [Fact] public void ImageDecisionCapsLongEdgeAndReencodesBigFiles()
    {
        var big = RecognitionPolicy.DecideImage(4000, 3000, 5_000_000);
        Assert.Equal(2560, big.Width); Assert.Equal(1920, big.Height); Assert.True(big.Reencode);
        var small = RecognitionPolicy.DecideImage(1600, 1200, 800_000);
        Assert.Equal((1600, 1200), (small.Width, small.Height)); Assert.False(small.Reencode);
        Assert.True(RecognitionPolicy.DecideImage(1600, 1200, 3_000_000).Reencode); // 尺寸小但文件大也要压
        Assert.Throws<RecognitionException>(() => RecognitionPolicy.DecideImage(0, 100, 1));
    }

    [Fact] public void SegmentsOnlyForLongImagesAndCappedAtFour()
    {
        Assert.Empty(RecognitionPolicy.PlanSegments(1600, 1200));       // 普通货单不分段
        Assert.Empty(RecognitionPolicy.PlanSegments(1000, 1700));       // 高宽比不够
        Assert.Empty(RecognitionPolicy.PlanSegments(800, 1500));        // 长但太短
        var plan = RecognitionPolicy.PlanSegments(1000, 6000);
        Assert.Equal(4, plan.Count);                                    // 收紧上限 4（原 8）
        Assert.Equal(0, plan[0].Y);
        Assert.Equal(6000, plan[^1].Y + plan[^1].Height);               // 覆盖到底
        Assert.True(plan[1].Y < plan[0].Y + plan[0].Height);            // 交界重叠
    }

    [Fact] public void CacheKeyDependsOnImageProviderAndModelAndClears()
    {
        var cache = new RecognitionCache(Path.Combine(root, "cache"));
        var bytes = new byte[] { 1, 2, 3 };
        Assert.Null(cache.TryGet(bytes, RecognitionProviderKind.Qwen, "qwen3.5-ocr"));
        cache.Put(bytes, RecognitionProviderKind.Qwen, "qwen3.5-ocr", Result(Row()));
        Assert.Single(cache.TryGet(bytes, RecognitionProviderKind.Qwen, "qwen3.5-ocr")!.Rows);
        Assert.Null(cache.TryGet(bytes, RecognitionProviderKind.DeepSeek, "deepseek-flash")); // 换服务不命中
        Assert.Null(cache.TryGet([9], RecognitionProviderKind.Qwen, "qwen3.5-ocr"));          // 换图不命中
        Assert.Equal(1, cache.Count);
        cache.Clear(); Assert.Equal(0, cache.Count);
        Assert.Null(cache.TryGet(bytes, RecognitionProviderKind.Qwen, "qwen3.5-ocr"));
    }

    [Fact] public async Task OrchestratorCachesAndNeverRetriesOrSwitches()
    {
        var cache = new RecognitionCache(Path.Combine(root, "c2"));
        var calls = 0;
        Task<SharedResult> Call(bool supplement, CancellationToken token)
        { calls++; return Task.FromResult(Result(Row())); }
        var orch = new RecognitionOrchestrator(cache, new RecognitionOptions());
        var first = await orch.RunAsync(RecognitionProviderKind.Qwen, "qwen3.5-ocr", [1], Call, false);
        var second = await orch.RunAsync(RecognitionProviderKind.Qwen, "qwen3.5-ocr", [1], Call, false);
        Assert.False(first.FromCache); Assert.True(second.FromCache); Assert.Equal(1, calls); // 命中不付费
        var failing = new RecognitionOrchestrator(null, new RecognitionOptions());
        var failCalls = 0;
        await Assert.ThrowsAsync<RecognitionException>(() => failing.RunAsync(
            RecognitionProviderKind.Qwen, "qwen3.5-ocr", [2],
            (s, t) => { failCalls++; throw new RecognitionException("失败"); }, false));
        Assert.Equal(1, failCalls); // 不自动重试
    }

    [Fact] public async Task SupplementDefaultOffAndOnlyWhenEnabledMissingAndExamples()
    {
        var calls = new List<bool>();
        Task<SharedResult> Call(bool supplement, CancellationToken token)
        { calls.Add(supplement); return Task.FromResult(Result(Row(qty: supplement ? "2" : ""))); }
        // 默认关：缺字段+有参考也不补充
        await new RecognitionOrchestrator(null, new RecognitionOptions())
            .RunAsync(RecognitionProviderKind.Qwen, "m", [1], Call, true);
        Assert.Equal([false], calls);
        // 开了但没参考：不补充
        calls.Clear();
        await new RecognitionOrchestrator(null, new RecognitionOptions(true))
            .RunAsync(RecognitionProviderKind.Qwen, "m", [1], Call, false);
        Assert.Equal([false], calls);
        // 开了+缺字段+有参考：补充一次；数量变了属不一致，保留首轮
        calls.Clear();
        var kept = await new RecognitionOrchestrator(null, new RecognitionOptions(true))
            .RunAsync(RecognitionProviderKind.Qwen, "m", [1], Call, true);
        Assert.Equal([false, true], calls); Assert.False(kept.Supplemented);
        Assert.Equal("", kept.Result.Rows[0].RawQuantity);
    }

    [Fact] public void QuantityWarningsFlagContradictionWithoutInventing()
    {
        var row = Row(qty: "3", candidates: [new("计划", "10"), new("实发", "3"), new("欠发", "5")]);
        var warnings = RecognitionPolicy.QuantityWarnings(row, true);
        Assert.Contains(warnings, w => w.Contains("对不上"));
        var ok = Row(qty: "5", candidates: [new("计划", "10"), new("实发", "5"), new("欠发", "5")]);
        Assert.Empty(RecognitionPolicy.QuantityWarnings(ok, true));
        Assert.Contains(RecognitionPolicy.QuantityWarnings(Row(qty: ""), true), w => w.Contains("没认出来"));
        Assert.Contains(RecognitionPolicy.QuantityWarnings(Row(), false), w => w.Contains("没确认实发列"));
    }

    [Fact] public void UpgradeReasonsAndCostEstimate()
    {
        Assert.Empty(RecognitionPolicy.UpgradeReasons(Result(Row())));
        var bad = new SharedResult([Row(qty: "", issues: ["不清楚"])],
            new Dictionary<RecognitionProductType, long?>(), [], false);
        var reasons = RecognitionPolicy.UpgradeReasons(bad);
        Assert.Contains(reasons, r => r.Contains("实发"));
        Assert.Contains(reasons, r => r.Contains("数量没认出来"));
        Assert.True(RecognitionPolicy.EstimateCostYuan(RecognitionProviderKind.DeepSeek, 4)
                  > RecognitionPolicy.EstimateCostYuan(RecognitionProviderKind.Qwen));
        Assert.Contains("估算", RecognitionPolicy.CostText(RecognitionProviderKind.DeepSeek));
    }

    [Fact] public void AccessoryWithOnlyModelMatchesAndCreates()
    {
        var service = new StockService(Path.Combine(root, "Data"), new TestClock());
        var id = service.CreateAccessory("刹车片-X9", "前轮", key: Guid.NewGuid().ToString("N"));
        // 配件只有型号（规格位）、没名字：唯一匹配直接选定，不要求资料完整
        var row = new LocalStockManager.Core.RecognizedRow("1", "刹车片-X9", "", "", "刹车片-X9", "",
            ProductType.Accessory, "", "4", "件", "", []);
        var match = service.MatchRecognition(row, "style");
        Assert.Equal(id, match.Selected?.Id);
    }

    [Fact] public void SampleBaselineReplayParsesAllRowsAndTotals()
    {
        // 用人工基准构造完美回放，验证共享解析层不丢行、不错量（真实识别准确率待真实调用实测）。
        var dir = new DirectoryInfo(AppContext.BaseDirectory);
        while (dir != null && !File.Exists(Path.Combine(dir.FullName, "docs", "样单人工基准.json"))) dir = dir.Parent;
        Assert.NotNull(dir);
        var samples = SampleBaseline.Load(Path.Combine(dir!.FullName, "docs", "样单人工基准.json"));
        Assert.Equal(21, samples.Sum(x => x.RowCount));
        foreach (var sample in samples)
        {
            string Field(Dictionary<string, JsonElement> row, string name) =>
                row.TryGetValue(name, out var v) && v.ValueKind == JsonValueKind.String ? v.GetString()! : "";
            var model = new
            {
                actualQuantityColumn = true,
                rows = sample.Rows.Select(row => new
                {
                    originalOrder = Field(row, "originalOrder"), rawName = Field(row, "name"),
                    name = Field(row, "name"), materialCode = Field(row, "materialCode"),
                    spec = Field(row, "spec"), color = Field(row, "color"), type = Field(row, "type"),
                    sectionEvidence = "", rawQuantity = Field(row, "rawQuantity"),
                    quantityColumn = "实发",
                    quantityCandidates = new[] { new { header = "实发", value = Field(row, "rawQuantity") } },
                    rawUnit = Field(row, "rawUnit"), marker = Field(row, "marker"),
                    issues = Array.Empty<string>()
                }).ToArray(),
                sectionTotals = sample.SectionTotals.ToDictionary(t => t.Key.ToString(), t => (long?)t.Value),
                warnings = Array.Empty<string>()
            };
            var text = JsonSerializer.Serialize(model);
            var report = SampleEvaluator.Evaluate(sample, LocalStockManager.Core.Recognition.RecognitionParser.Parse(text), text);
            Assert.True(report.CriticalFieldsAllCorrect, report.Summary);
            Assert.True(report.CalculatedTotalsMatch, report.Summary);
            Assert.Equal(sample.RowCount, report.ActualRows);
        }
    }

    [Fact] public void NumericQuantityCandidatesParticipateInSelectionAndContradictionCheck()
    {
        var json = """
            {"actualQuantityColumn":true,"rows":[{"originalOrder":"1","rawName":"铅酸电池(210192740)","name":"铅酸电池","materialCode":"210192740","spec":"5×12V/22Ah","color":"","type":"Battery","sectionEvidence":"电池","rawQuantity":0,"quantityColumn":"实发","quantityCandidates":[{"header":"计划","value":15},{"header":"实发","value":0},{"header":"欠发","value":10}],"rawUnit":"PAA","marker":"A","issues":[]}],"sectionTotals":{"Vehicle":null,"Battery":0,"Charger":null,"Accessory":null},"warnings":[]}
            """;
        var parsed = LocalStockManager.Core.Recognition.RecognitionParser.Parse(json);
        var row = parsed.Rows.Single();
        Assert.Equal(3, row.QuantityCandidates.Count);
        Assert.Equal("0", row.RawQuantity);
        Assert.Contains(row.Issues, i => i.Contains("对不上"));
    }

    [Theory]
    [InlineData("Vehicle", "成车", "辆", true)]
    [InlineData("Battery", "电池", "组", true)]
    [InlineData("Charger", "充电器", "个", true)]
    [InlineData("Accessory", "附件", "件", true)]
    [InlineData("Vehicle", "成车", "PAA", false)]
    [InlineData("Battery", "电池", "PC", false)]
    public void ChineseUnitsAcceptedForMatchingTypesAndConflictsStillFlagged(string type, string evidence, string unit, bool shouldAccept)
    {
        var json = $$"""
            {"actualQuantityColumn":true,"rows":[{"originalOrder":"1","rawName":"货品","name":"货品","materialCode":"","spec":"S1","color":"","type":"{{type}}","sectionEvidence":"{{evidence}}","rawQuantity":"2","rawUnit":"{{unit}}","marker":"","issues":[]}],"sectionTotals":{"Vehicle":null,"Battery":null,"Charger":null,"Accessory":null},"warnings":[]}
            """;
        var row = LocalStockManager.Core.Recognition.RecognitionParser.Parse(json).Rows.Single();
        if (shouldAccept) Assert.DoesNotContain(row.Issues, i => i.Contains("类型与原单位冲突"));
        else Assert.Contains(row.Issues, i => i.Contains("类型与原单位冲突"));
    }

    [Fact] public void MultilineProductNameCollapsesNewlinesWhileKeepingSpecIntact()
    {
        var json = """
            {"actualQuantityColumn":true,"rows":[{"originalOrder":"3","rawName":"外贸定制\nLXM2(200036397)","name":"外贸定制\nLXM2","materialCode":"200036397","spec":"60V3A\n2+2/千五","color":"极光蓝灰","type":"Vehicle","sectionEvidence":"成车","rawQuantity":"8","rawUnit":"PC","marker":"A","issues":[]}],"sectionTotals":{"Vehicle":8,"Battery":null,"Charger":null,"Accessory":null},"warnings":[]}
            """;
        var row = LocalStockManager.Core.Recognition.RecognitionParser.Parse(json).Rows.Single();
        Assert.Equal("外贸定制 LXM2", row.Name);
        Assert.Equal("200036397", row.MaterialCode);
        Assert.Contains("\n", row.Spec);
        Assert.Contains("\n", row.RawName);
    }
}
