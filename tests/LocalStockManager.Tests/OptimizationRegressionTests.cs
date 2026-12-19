using System.IO.Compression;
using System.Text.Json.Nodes;
using Microsoft.Data.Sqlite;
using LocalStockManager.Core;
using Xunit;

namespace LocalStockManager.Tests;

public sealed class OptimizationRegressionTests : IDisposable
{
    private readonly string root = Path.Combine(Path.GetTempPath(), "stock-opt-" + Guid.NewGuid().ToString("N"));
    private readonly TestClock clock = new();
    private readonly StockService service;
    private static string Key() => Guid.NewGuid().ToString("N");

    public OptimizationRegressionTests()
    {
        service = new(Path.Combine(root, "Data"), clock);
    }

    public void Dispose()
    {
        try { if (Directory.Exists(root)) Directory.Delete(root, true); } catch { }
    }

    [Fact]
    public void NegativeAccessoryStockSurvivesReopenMaintainBackupAndRestore()
    {
        var acc = service.CreateAccessory("刹车片", "前轮", warehouse: 0, key: Key());
        var sale = service.SellOne(acc, Key());
        Assert.Equal(-1, service.GetProduct(acc).Warehouse);
        Assert.NotNull(sale.Warning);

        // 配件合法负库存：完整性校验、重启打开、维护清理、备份、恢复都必须通过
        service.ValidateIntegrity();
        var reopened = new StockService(service.DataDirectory, clock);
        Assert.Equal(-1, reopened.GetProduct(acc).Warehouse);

        reopened.Maintain();
        var backup = Path.Combine(root, "neg-acc.stockbackup");
        reopened.Backup(backup);

        var restored = new StockService(Path.Combine(root, "Restored"), clock);
        restored.Restore(backup);
        Assert.Equal(-1, restored.GetProduct(acc).Warehouse);
        restored.ValidateIntegrity();
    }

    [Fact]
    public void NegativeNonAccessoryStockStillRejectedByIntegrityCheck()
    {
        var car = service.CreateProduct(ProductType.Vehicle, "小车", "A1", "红色", "C1", 0, 0, Key());
        using (var cn = new SqliteConnection($"Data Source={service.DatabasePath};Pooling=False"))
        {
            cn.Open();
            using var cmd = cn.CreateCommand();
            cmd.CommandText = "UPDATE StockBalance SET Warehouse=-1 WHERE ProductId=$id; UPDATE CarryForward SET Warehouse=-1 WHERE ProductId=$id;";
            cmd.Parameters.AddWithValue("$id", car);
            cmd.ExecuteNonQuery();
        }
        Assert.Throws<BusinessException>(() => service.ValidateIntegrity());
    }

    [Fact]
    public void MaintainPreservesProductPhotoAndBackupRestoreRoundTripsIt()
    {
        var acc = service.CreateAccessory("后视镜", "左边", warehouse: 2, key: Key());
        var photo = Path.Combine(root, "part.png");
        var pngBytes = Convert.FromBase64String("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+/r3sAAAAASUVORK5CYII=");
        File.WriteAllBytes(photo, pngBytes);

        service.SetProductPhoto(acc, photo);
        var relative = service.GetProduct(acc).PhotoPath;
        Assert.NotNull(relative);
        Assert.True(File.Exists(service.AttachmentPath(relative!)));

        // 启动例行 Maintain 不得误删货品参考照片
        service.Maintain();
        Assert.True(File.Exists(service.AttachmentPath(relative!)));

        // 备份与恢复必须完整保留货品参考照片
        var backup = Path.Combine(root, "with-product-photo.stockbackup");
        service.Backup(backup);
        var restored = new StockService(Path.Combine(root, "RestoredPhoto"), clock);
        restored.Restore(backup);
        var restoredPath = restored.GetProduct(acc).PhotoPath;
        Assert.Equal(relative, restoredPath);
        Assert.Equal(pngBytes, File.ReadAllBytes(restored.AttachmentPath(restoredPath!)));

        // 备份中若缺失货品参考照片，恢复必须拒绝
        var staging = Path.Combine(root, "missing-product-photo");
        ZipFile.ExtractToDirectory(backup, staging);
        File.Delete(Path.Combine(staging, relative!));
        var manifestFile = Path.Combine(staging, "manifest.json");
        var manifest = JsonNode.Parse(File.ReadAllText(manifestFile))!;
        ((JsonObject)manifest["Files"]!).Remove(relative!);
        File.WriteAllText(manifestFile, manifest.ToJsonString());
        var broken = Path.Combine(root, "broken-product-photo.stockbackup");
        ZipFile.CreateFromDirectory(staging, broken);
        Assert.Throws<BusinessException>(() => restored.Restore(broken));
    }

    [Fact]
    public void AdjustStockRecordsStoreOnlyAndCombinedQuantities()
    {
        var id = service.CreateProduct("螺丝", "M8", "件", 10, 3, Key());

        var storeOnly = service.AdjustStock(id, 10, 5, "店面盘点多2件", Key());
        var line1 = Assert.Single(service.GetDocument(storeOnly).Lines);
        Assert.Equal(2, line1.Quantity);
        Assert.Equal(0, line1.WarehouseDelta);
        Assert.Equal(2, line1.StoreDelta);

        var both = service.AdjustStock(id, 8, 6, "仓库少2店面多1", Key());
        var line2 = Assert.Single(service.GetDocument(both).Lines);
        Assert.Equal(3, line2.Quantity);
        Assert.Equal(-2, line2.WarehouseDelta);
        Assert.Equal(1, line2.StoreDelta);
        service.ValidateIntegrity();
    }

    [Fact]
    public void SearchByColorAndTrimmedWhitespaceWorksAcrossQueries()
    {
        var red = service.CreateProduct(ProductType.Vehicle, "闪电车", "X1", "红色", "R01", 2, 0, Key());
        var blue = service.CreateProduct(ProductType.Vehicle, "闪电车", "X1", "蓝色", "B01", 2, 0, Key());
        service.Commit(DocumentKind.Purchase, "厂家", [new(red, 3)], Key());
        service.Commit(DocumentKind.Purchase, "厂家", [new(blue, 4)], Key());

        Assert.Equal(red, Assert.Single(service.Products(" 红色 ")).Id);
        Assert.Equal(red, Assert.Single(service.ProductPage(search: " 红色 ").Items).Id);
        var docs = service.QueryPage(new QueryFilter(clock.Today, clock.Today, Search: " 红色 "));
        Assert.Equal(1, docs.Count);
        Assert.Equal(red, Assert.Single(Assert.Single(docs.Items).Lines).ProductId);
    }

    [Fact]
    public void PhotoReviewRulesEnforceManualVerificationGate()
    {
        Assert.False(PhotoReviewRules.Validate([]).Ok);

        // 带识别提醒的行未勾选已核对：必须拦截并定位到该行
        var withWarning = PhotoReviewRules.Validate([
            new(1, ProductType.Vehicle, "小车", "A1", "红", "2", FromRecognition: true, IsChecked: true, HasWarning: false),
            new(2, ProductType.Vehicle, "小车", "A2", "蓝", "1", FromRecognition: true, IsChecked: false, HasWarning: true),
        ]);
        Assert.False(withWarning.Ok);
        Assert.Equal(1, withWarning.FocusRowIndex);
        Assert.Contains("已核对", withWarning.Message);

        // 无提醒但来自识别的行未勾选已核对：必须拦截
        var uncheckedClean = PhotoReviewRules.Validate([
            new(1, ProductType.Vehicle, "小车", "A1", "红", "2", FromRecognition: true, IsChecked: false, HasWarning: false),
        ]);
        Assert.False(uncheckedClean.Ok);
        Assert.Equal(0, uncheckedClean.FocusRowIndex);
        Assert.Contains("已核对", uncheckedClean.Message);

        // 全部数量为 0：必须拦截
        var allZero = PhotoReviewRules.Validate([
            new(1, ProductType.Vehicle, "小车", "A1", "红", "0", FromRecognition: true, IsChecked: true, HasWarning: false),
        ]);
        Assert.False(allZero.Ok);

        // 电池/充电器带颜色且未绑定已有货品：必须拦截
        var batteryWithColor = PhotoReviewRules.Validate([
            new(null, ProductType.Battery, "天能电池", "48V20Ah", "黑色", "5", FromRecognition: false, IsChecked: false, HasWarning: false),
        ]);
        Assert.False(batteryWithColor.Ok);
        Assert.Contains("颜色", batteryWithColor.Message);

        // 所有识别行都已勾选已核对且数量大于 0：放行
        var verified = PhotoReviewRules.Validate([
            new(1, ProductType.Vehicle, "小车", "A1", "红", "2", FromRecognition: true, IsChecked: true, HasWarning: true),
            new(null, ProductType.Accessory, "", "前刹车片", "", "3", FromRecognition: false, IsChecked: false, HasWarning: false),
        ]);
        Assert.True(verified.Ok);
    }
}
