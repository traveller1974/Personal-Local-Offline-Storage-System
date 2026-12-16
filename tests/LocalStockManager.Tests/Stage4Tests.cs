using System.IO.Compression;
using LocalStockManager.Core;
using Xunit;

namespace LocalStockManager.Tests;

public sealed class Stage4Tests : IDisposable
{
    private readonly string root = Path.Combine(Path.GetTempPath(), "stock-test-" + Guid.NewGuid().ToString("N"));
    public void Dispose() { try { Directory.Delete(root, true); } catch { } }
    private StockService New(string name = "Data") => new(Path.Combine(root, name));
    private static string Key() => Guid.NewGuid().ToString("N");

    [Fact] public void AutoBackupOncePerDayAndPrunesOld()
    {
        var service = New();
        service.CreateProduct("螺丝", "M8", "件", 10, 0, Key());
        var folder = Path.Combine(root, "AutoBackups"); Directory.CreateDirectory(folder);
        for (var i = 1; i <= 20; i++) File.WriteAllText(Path.Combine(folder, $"auto-202601{i:00}.stockbackup"), "old");
        var made = service.AutoBackupIfDue(keep: 14);
        Assert.NotNull(made); Assert.True(File.Exists(made));
        Assert.Null(service.AutoBackupIfDue(keep: 14)); // 今天已有不重复
        Assert.Equal(14, Directory.GetFiles(folder, "auto-*.stockbackup").Length);
        var restored = New("Restored"); restored.Restore(made!);
        Assert.Equal(10, restored.Products().Single().Warehouse);
    }

    [Fact] public void DiagnosticPackageHasNoKeysOrStockDetail()
    {
        var service = New();
        service.CreateProduct("秘密型号车", "X9", "辆", 3, 1, Key());
        var dest = Path.Combine(root, "诊断包.zip");
        service.ExportDiagnosticPackage(dest, new Dictionary<string, string>
        {
            ["默认识别"] = "千问", ["QwenKey"] = "sk-should-not-appear", ["补充请求"] = "关",
        });
        using var zip = ZipFile.OpenRead(dest);
        var text = string.Join('\n', zip.Entries.Select(e =>
        { using var r = new StreamReader(e.Open()); return r.ReadToEnd(); }));
        Assert.Contains("完整性", text); Assert.Contains("千问", text);
        Assert.DoesNotContain("sk-should-not-appear", text);
        Assert.DoesNotContain("秘密型号车", text); // 不含库存明细
    }

    [Fact] public void SampleDataSeedsOnceAndClearsCleanly()
    {
        var service = New();
        Assert.Equal(5, service.SeedSampleData());
        Assert.Equal(0, service.SeedSampleData()); // 幂等
        Assert.Equal(5, service.Products().Count(p => p.Note.StartsWith("示例数据")));
        var sample = service.Products().First(p => p.Note.StartsWith("示例数据") && p.Warehouse > 0);
        service.SellOne(sample.Id, Key()); // 练手卖出一笔
        Assert.Equal(5, service.ClearSampleData());
        Assert.Empty(service.Products());
        service.ValidateIntegrity();
    }

    [Fact] public void ClearSampleRefusesWhenMixedWithRealDocument()
    {
        var service = New();
        service.SeedSampleData();
        var sample = service.Products().First(p => p.Note.StartsWith("示例数据"));
        var real = service.CreateProduct("真货", "R1", "件", 5, 0, Key());
        service.Commit(DocumentKind.Purchase, "厂家", [new(sample.Id, 1), new(real, 1)], Key());
        Assert.Throws<BusinessException>(() => service.ClearSampleData());
        Assert.NotEmpty(service.Products()); // 没删任何东西
    }

    [Fact] public void PreconfigParsesAndRejectsBadFiles()
    {
        var ok = Preconfig.Parse("""{"DefaultProvider":"DeepSeek","QwenEndpoint":"https://example.com/v1","Workspace":"ws","SupplementEnabled":true,"QwenKey":" q ","DeepSeekKey":"d"}""");
        Assert.Equal("DeepSeek", ok.DefaultProvider); Assert.Equal("q", ok.QwenKey); Assert.True(ok.SupplementEnabled);
        Assert.Throws<BusinessException>(() => Preconfig.Parse("not json"));
        Assert.Throws<BusinessException>(() => Preconfig.Parse("""{"DefaultProvider":"Other","QwenEndpoint":"https://x.com","Workspace":"","SupplementEnabled":false,"QwenKey":"","DeepSeekKey":""}"""));
        Assert.Throws<BusinessException>(() => Preconfig.Parse("""{"DefaultProvider":"Qwen","QwenEndpoint":"http://x.com","Workspace":"","SupplementEnabled":false,"QwenKey":"","DeepSeekKey":""}"""));
        Assert.Contains("在这里填", Preconfig.Template()); // 模板不含真实密钥
    }

    [Fact] public void BackupNeverContainsSettingsOrKeys()
    {
        var service = New();
        service.CreateProduct("螺丝", "M8", "件", 10, 0, Key());
        var settings = Path.Combine(root, "Settings"); Directory.CreateDirectory(settings);
        File.WriteAllText(Path.Combine(settings, "recognition.json"), "sk-secret");
        var backup = Path.Combine(root, "b.stockbackup"); service.Backup(backup);
        using var zip = ZipFile.OpenRead(backup);
        Assert.DoesNotContain(zip.Entries, e => e.FullName.Contains("recognition.json"));
        var text = string.Join('\n', zip.Entries.Where(e => e.FullName.EndsWith(".json"))
            .Select(e => { using var r = new StreamReader(e.Open()); return r.ReadToEnd(); }));
        Assert.DoesNotContain("sk-secret", text);
    }

    [Fact] public void ExportInventoryCoversAllFilteredRowsWithNotes()
    {
        var service = New();
        for (var i = 0; i < 150; i++) service.CreateProduct($"货{i}", "S", "件", 1, 0, Key());
        var dest = Path.Combine(root, "库存.xlsx");
        ExcelExporter.ExportInventory(service, null, "货1", dest);
        using var zip = ZipFile.OpenRead(dest);
        Assert.Contains(zip.Entries, e => e.FullName == "xl/worksheets/sheet1.xml");
        var sheet = ReadEntry(zip, "xl/worksheets/sheet1.xml");
        Assert.Contains("货149", sheet); // 全部筛选结果，不止当前页
        var notes = string.Join('\n', zip.Entries.Select(e => ReadEntry(zip, e.FullName)));
        Assert.Contains("筛选说明", notes); Assert.Contains("生成时间", notes);
    }

    [Fact] public void CorrectionMemoryExportWritesEntries()
    {
        var service = New();
        var dest = Path.Combine(root, "核对记录.json");
        service.ExportCorrectionMemory(dest);
        Assert.True(File.Exists(dest));
        Assert.Contains("[", File.ReadAllText(dest));
    }

    private static string ReadEntry(ZipArchive zip, string name)
    {
        var entry = zip.GetEntry(name); if (entry is null) return "";
        using var r = new StreamReader(entry.Open()); return r.ReadToEnd();
    }
}
