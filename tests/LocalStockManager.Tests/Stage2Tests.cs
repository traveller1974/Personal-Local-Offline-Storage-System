using Microsoft.Data.Sqlite;
using LocalStockManager.Core;
using Xunit;

namespace LocalStockManager.Tests;

public sealed class Stage2Tests : IDisposable
{
    private readonly string root = Path.Combine(Path.GetTempPath(), "stock-test-" + Guid.NewGuid().ToString("N"));
    private readonly TestClock clock = new();
    private readonly StockService service;
    public Stage2Tests() { service = new(Path.Combine(root, "Data"), clock); }
    public void Dispose() { try { Directory.Delete(root, true); } catch { } }
    private static string Key() => Guid.NewGuid().ToString("N");
    private Product P(long id) => service.GetProduct(id);

    [Fact] public void SchemaIsV3AndBackupRoundTrips()
    {
        var id = service.CreateProduct(ProductType.Vehicle, "小车", "A1", "红", "C1", 2, 1, Key());
        using (var cn = new SqliteConnection($"Data Source={service.DatabasePath};Pooling=False"))
        { cn.Open(); using var cmd = cn.CreateCommand(); cmd.CommandText = "PRAGMA user_version"; Assert.Equal(6L, (long)cmd.ExecuteScalar()!); }
        var backup = Path.Combine(root, "b.stockbackup"); service.Backup(backup);
        service.SellOne(id, Key()); Assert.Equal(1, P(id).Warehouse);
        service.Restore(backup); Assert.Equal(2, P(id).Warehouse);
    }
    [Fact] public void SellOneUndoAndFrequentFirst()
    {
        var a = service.CreateProduct(ProductType.Vehicle, "甲车", "A", "红", "1", 5, 0, Key());
        var b = service.CreateProduct(ProductType.Vehicle, "乙车", "B", "蓝", "2", 5, 0, Key());
        var sale = service.SellOne(b, Key()); Assert.Equal(4, P(b).Warehouse);
        Assert.Equal(b, service.QuickProducts()[0].Id);
        service.UndoDocument(sale.DocumentId, Key()); Assert.Equal(5, P(b).Warehouse);
        Assert.Equal(a, service.QuickProducts("甲")[0].Id);
    }
    [Fact] public void VehicleHardBlocksAccessoryWarns()
    {
        var car = service.CreateProduct(ProductType.Vehicle, "丙车", "C", "黑", "3", 0, 0, Key());
        Assert.Throws<BusinessException>(() => service.SellOne(car, Key()));
        var acc = service.CreateAccessory("刹车片", "前轮", warehouse: 0, key: Key());
        var result = service.SellOne(acc, Key());
        Assert.Equal(-1, P(acc).Warehouse); Assert.Contains("提醒", result.Warning);
    }
    [Fact] public void AdjustStockRecordsReason()
    {
        var id = service.CreateProduct("螺丝", "M8", "件", 10, 3, Key());
        var doc = service.AdjustStock(id, 8, 3, "数过了", Key());
        Assert.Equal(8, P(id).Warehouse);
        var record = service.GetDocument(doc);
        Assert.Equal(DocumentKind.Adjust, record.Kind); Assert.Equal("数过了", record.Reason);
        Assert.Throws<BusinessException>(() => service.AdjustStock(id, 8, 3, "", Key()));
    }
    [Fact] public void MissingMarkIsReferenceOnly()
    {
        var id = service.CreateProduct(ProductType.Vehicle, "丁车", "D", "白", "4", 3, 0, Key());
        service.SetMissingMark(id, 1, "缺充电器");
        Assert.Equal(1, P(id).MissingCount); Assert.Equal(3, P(id).Total);
        service.SellOne(id, Key()); Assert.Equal(2, P(id).Warehouse);
    }
    [Fact] public void AccessoryLooseAndFitModels()
    {
        var id = service.CreateAccessory("后视镜", "左边", warehouse: 2, key: Key());
        service.RememberFitModel(id, "小龟王"); service.RememberFitModel(id, "小龟王"); service.RememberFitModel(id, "迅鹰");
        Assert.Equal("小龟王、迅鹰", P(id).FitModels); Assert.Equal("左边", P(id).Note);
        Assert.Throws<BusinessException>(() => service.CreateAccessory("后视镜", key: Key()));
    }
    [Fact] public void TrailingSeparatorInDataDirectoryStillCreatesSiblingBackups()
    {
        var svc = new StockService(Path.Combine(root, "Data2") + Path.DirectorySeparatorChar, clock);
        svc.CreateProduct("螺丝", "M8", "件", 5, 0, Key());
        var auto = svc.AutoBackupIfDue();
        Assert.NotNull(auto);
        Assert.DoesNotContain(Path.Combine(root, "Data2"), auto!);
    }
    [Fact] public void PurchaseNewAndLowStock()
    {
        var id = service.PurchaseNewProduct(ProductType.Battery, "电池", "60V", "", "B1", 1, Key());
        Assert.Equal(1, P(id).Warehouse);
        Assert.Contains(service.LowStock(), p => p.Id == id);
        var terms = service.ProductTerms("Name", "", 50); Assert.True(terms.Count <= 50);
    }
    [Fact] public void LowStockThresholdIsFiveTotal()
    {
        // 一共（仓库+店面）剩 5 算快没货，剩 6 不算。
        var five = service.CreateProduct(ProductType.Vehicle, "五件车", "A", "红", "L5", 3, 2, Key());
        var six = service.CreateProduct(ProductType.Vehicle, "六件车", "A", "蓝", "L6", 3, 3, Key());
        Assert.True(P(five).IsLowStock());
        Assert.False(P(six).IsLowStock());
        var low = service.LowStock();
        Assert.Contains(low, p => p.Id == five);
        Assert.DoesNotContain(low, p => p.Id == six);
    }
}
