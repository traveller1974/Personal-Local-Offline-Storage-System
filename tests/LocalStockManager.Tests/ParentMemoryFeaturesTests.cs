using System.IO.Compression;
using System.Security.Cryptography;
using System.Text.Json;
using LocalStockManager.Core;
using Microsoft.Data.Sqlite;
using Xunit;

namespace LocalStockManager.Tests;

public sealed class ParentMemoryFeaturesTests : IDisposable
{
    private readonly string root = Path.Combine(Path.GetTempPath(), "lsm-parent-mem-" + Guid.NewGuid().ToString("N"));
    private readonly TestClock clock = new() { Today = new DateOnly(2026, 12, 19) };

    public ParentMemoryFeaturesTests() => Directory.CreateDirectory(root);

    public void Dispose()
    {
        try { Directory.Delete(root, true); } catch { }
    }

    private static string Key() => Guid.NewGuid().ToString("N");

    [Fact]
    public void SearchMatchesNicknameInNoteFitModelsAndLocationWithoutChangingOrderOrLimit()
    {
        var service = new StockService(Path.Combine(root, "data"), clock);
        var a = service.CreateProduct(ProductType.Vehicle, "雅迪冠能", "60V20Ah", "白色", "A01", 10, 0, Key());
        var b = service.CreateProduct(ProductType.Vehicle, "爱玛指挥官", "72V20Ah", "黑色", "B02", 10, 0, Key());
        var c = service.CreateAccessory("后视镜", "带防眩目蓝镜", "小龟王、雅迪冠能", 5, 0, key: Key());

        service.UpdateProductExtras(a, "圆大灯那个、带尾箱的", "", "靠墙第二排");
        service.UpdateProductExtras(b, "方灯大座桶", "", "后院棚子");
        service.UpdateProductExtras(c, "带防眩目蓝镜", "小龟王、雅迪冠能", "店门口货架");

        // 1. 搜备注里的俗称能找到（首页 QuickProducts、Products、ProductPage、Inventory 都能搜到）
        Assert.Single(service.QuickProducts("圆大灯"));
        Assert.Equal(a, service.QuickProducts("圆大灯")[0].Id);
        Assert.Equal(a, service.Products("带尾箱")[0].Id);
        Assert.Equal(a, service.ProductPage(search: "圆大灯").Items[0].Id);
        Assert.Equal(a, service.Inventory(search: "圆大灯").Single().Id);

        // 2. 搜适配车型能找到
        var fitMatches = service.QuickProducts("小龟王");
        Assert.Single(fitMatches);
        Assert.Equal(c, fitMatches[0].Id);
        Assert.Equal(c, service.Products("小龟王")[0].Id);

        // 3. 搜「放在哪」位置能找到
        Assert.Equal(a, service.QuickProducts("靠墙第二排")[0].Id);
        Assert.Equal(b, service.QuickProducts("后院")[0].Id);
        Assert.Equal(c, service.QuickProducts("店门口")[0].Id);

        // 4. 保持现有排序（卖得多的置顶）与数量上限规则
        service.SellOne(b, Key());
        service.SellOne(b, Key());
        var top1 = service.QuickProducts(limit: 1);
        Assert.Single(top1);
        Assert.Equal(b, top1[0].Id);

        // 5. 只更新备注/适配车型而不传 location 时，不覆盖已有位置
        service.UpdateProductExtras(a, "圆大灯那个、带大尾箱", "通用");
        Assert.Equal("靠墙第二排", service.GetProduct(a).Location);
    }

    [Fact]
    public void LegacyV3DatabaseUpgradesToV4WithEmptyLocationAndOldV3BackupRestoresCleanly()
    {
        // 先构造一个纯 v3 数据库（无 Location 列），模拟老用户升级前状态
        var v3Dir = Path.Combine(root, "v3data");
        Directory.CreateDirectory(Path.Combine(v3Dir, "photos"));
        var dbPath = Path.Combine(v3Dir, "stock.db");

        // 用 v1.sql 建表再手工升级到 v3（不带 Location 列）
        using (var cn = new SqliteConnection($"Data Source={dbPath};Pooling=False"))
        {
            cn.Open();
            using var cmd = cn.CreateCommand();
            cmd.CommandText = File.ReadAllText(Path.Combine(AppContext.BaseDirectory, "Fixtures", "v1.sql"));
            cmd.ExecuteNonQuery();
            cmd.CommandText = """
                CREATE TABLE ProductV2(Id INTEGER PRIMARY KEY AUTOINCREMENT, Name TEXT NOT NULL, Spec TEXT NOT NULL, Unit TEXT NOT NULL,
                  NameKey TEXT NOT NULL, SpecKey TEXT NOT NULL, Active INTEGER NOT NULL CHECK(Active IN(0,1)),
                  Type TEXT NOT NULL DEFAULT 'Unknown', Color TEXT, MaterialCode TEXT, Complete INTEGER NOT NULL DEFAULT 0 CHECK(Complete IN(0,1)),
                  ColorKey TEXT NOT NULL DEFAULT '', CodeKey TEXT NOT NULL DEFAULT '', LastUsed TEXT NOT NULL,
                  Note TEXT NOT NULL DEFAULT '', PhotoPath TEXT, MissingCount INTEGER NOT NULL DEFAULT 0,
                  MissingNote TEXT NOT NULL DEFAULT '', FitModels TEXT NOT NULL DEFAULT '');
                DROP TABLE Product;
                ALTER TABLE ProductV2 RENAME TO Product;
                CREATE UNIQUE INDEX UX_Product_Identity ON Product(Type,NameKey,SpecKey,ColorKey,CodeKey) WHERE Complete=1;
                CREATE UNIQUE INDEX UX_Product_Legacy ON Product(NameKey,SpecKey) WHERE Complete=0;
                ALTER TABLE DocumentLine ADD COLUMN LineOrder INTEGER NOT NULL DEFAULT 1;
                ALTER TABLE DocumentLine ADD COLUMN PhotoOrder INTEGER NOT NULL DEFAULT 0;
                ALTER TABLE DocumentLine ADD COLUMN OriginalOrder TEXT NOT NULL DEFAULT '';
                ALTER TABLE DocumentLine ADD COLUMN Type TEXT NOT NULL DEFAULT 'Unknown';
                ALTER TABLE DocumentLine ADD COLUMN Color TEXT;
                ALTER TABLE DocumentLine ADD COLUMN MaterialCode TEXT;
                ALTER TABLE DocumentLine ADD COLUMN Marker TEXT NOT NULL DEFAULT '';
                ALTER TABLE DocumentLine ADD COLUMN RawUnit TEXT NOT NULL DEFAULT '';
                ALTER TABLE DocumentLine ADD COLUMN RawName TEXT NOT NULL DEFAULT '';
                ALTER TABLE DocumentLine ADD COLUMN ReviewNote TEXT NOT NULL DEFAULT '';
                ALTER TABLE Attachment ADD COLUMN Metadata TEXT NOT NULL DEFAULT '';
                CREATE UNIQUE INDEX UX_Line_Order ON DocumentLine(DocumentId,LineOrder);
                INSERT INTO Product(Id,Name,Spec,Unit,NameKey,SpecKey,Active,Type,Color,MaterialCode,Complete,ColorKey,CodeKey,LastUsed,Note,FitModels)
                  VALUES(7,'老款电车','48V20Ah','辆','老款电车','48V20Ah',1,'Vehicle','红色','M7',1,'红色','M7','2026-12-01','老备注','');
                INSERT INTO StockBalance VALUES(7,6,2);
                INSERT INTO CarryForward VALUES(7,0,0);
                INSERT INTO Document(Id,Number,Kind,Channel,Status,BusinessDate,OccurredAt,SubmissionKey)
                  VALUES('op1','N0','Opening','期初','Valid','2026-12-01','2026-12-01T09:00:00+08:00','k-op1');
                INSERT INTO DocumentLine(Id,DocumentId,ProductId,Name,Spec,Unit,Quantity,WarehouseDelta,StoreDelta,LineOrder,Type,Color,MaterialCode)
                  VALUES(1,'op1',7,'老款电车','48V20Ah','辆',8,6,2,1,'Vehicle','红色','M7');
                PRAGMA user_version=3;
                """;
            cmd.ExecuteNonQuery();
        }

        // 同时打包一份 v3 格式旧备份，供后面测试旧备份恢复
        var v3BackupZip = Path.Combine(root, "legacy-v3.stockbackup");
        var zipStage = Path.Combine(root, "v3stage");
        Directory.CreateDirectory(zipStage);
        File.Copy(dbPath, Path.Combine(zipStage, "stock.db"));
        var dbHash = Convert.ToHexString(SHA256.HashData(File.ReadAllBytes(Path.Combine(zipStage, "stock.db"))));
        File.WriteAllText(Path.Combine(zipStage, "manifest.json"),
            JsonSerializer.Serialize(new { SchemaVersion = 3, Files = new Dictionary<string, string> { ["stock.db"] = dbHash } }));
        ZipFile.CreateFromDirectory(zipStage, v3BackupZip);

        // 1. 直接打开 v3 数据库应自动升级到 v4，位置默认空串、不报错、库存和备注完整保留
        var upgraded = new StockService(v3Dir, clock);
        var p = upgraded.GetProduct(7);
        Assert.Equal("", p.Location);
        Assert.Equal("老备注", p.Note);
        Assert.Equal((6L, 2L), (p.Warehouse, p.Store));
        upgraded.ValidateIntegrity();

        // 写入新位置并做 v4 备份恢复，确认位置不丢
        upgraded.UpdateProductExtras(7, "老备注", "", "仓库西北角");
        var v4BackupZip = Path.Combine(root, "v4.stockbackup");
        upgraded.Backup(v4BackupZip);

        var restoredV4 = new StockService(Path.Combine(root, "restored-v4"), clock);
        restoredV4.Restore(v4BackupZip);
        Assert.Equal("仓库西北角", restoredV4.GetProduct(7).Location);
        Assert.Equal((6L, 2L), (restoredV4.GetProduct(7).Warehouse, restoredV4.GetProduct(7).Store));

        // 2. 用当前 v4 程序恢复旧的 v3 备份，同样自动升级不丢数据
        var restoredV3 = new StockService(Path.Combine(root, "restored-v3"), clock);
        restoredV3.Restore(v3BackupZip);
        var pFromV3 = restoredV3.GetProduct(7);
        Assert.Equal("", pFromV3.Location);
        Assert.Equal("老备注", pFromV3.Note);
        Assert.Equal((6L, 2L), (pFromV3.Warehouse, pFromV3.Store));
    }

    [Fact]
    public void RecentActivityIgnoresOpeningTransferAdjustAndVoidedDocumentsAndSumsSameDocLines()
    {
        var service = new StockService(Path.Combine(root, "data"), clock);
        var id = service.CreateProduct(ProductType.Vehicle, "小牛", "48V24Ah", "灰色", "", 5, 2, Key());

        // 1. 刚建档只有期初（Opening），还没记过进货和卖出
        var initial = service.GetProductRecentActivity(id);
        Assert.Null(initial.LastPurchase);
        Assert.Null(initial.LastSale);
        Assert.Equal("还没记过进货；还没记过卖出。", initial.FormatHumanText(clock.Today, "辆"));

        // 2. 做调拨和盘点调整，不能冒充进货或卖出
        service.Transfer(id, 1, warehouseToStore: true, Key());
        service.AdjustStock(id, 6, 3, "数过了", Key());
        var afterNonTrade = service.GetProductRecentActivity(id);
        Assert.Null(afterNonTrade.LastPurchase);
        Assert.Null(afterNonTrade.LastSale);

        // 3. 12 月 10 日记一笔进货单（同单两行：2 + 3 = 5 辆）
        clock.Today = new DateOnly(2026, 12, 10);
        service.Commit(DocumentKind.Purchase, "厂家", [new(id, 2), new(id, 3)], Key());

        // 4. 12 月 15 日记一笔进货但随后作废 -> 必须忽略作废单，仍显示 12 月 10 日那笔 5 辆
        clock.Today = new DateOnly(2026, 12, 15);
        var voidedPurchaseId = service.Commit(DocumentKind.Purchase, "厂家", [new(id, 9)], Key());
        service.Void(voidedPurchaseId, "录错了", Key());

        // 5. 昨天（12 月 18 日）卖了 1 辆；今天（12 月 19 日）卖了 2 辆但撤销了 -> 最近卖出仍应是昨天 1 辆
        clock.Today = new DateOnly(2026, 12, 18);
        service.SellOne(id, Key());

        clock.Today = new DateOnly(2026, 12, 19);
        var voidedSale = service.SellOne(id, Key());
        service.UndoDocument(voidedSale.DocumentId, Key());

        var activity = service.GetProductRecentActivity(id);
        Assert.NotNull(activity.LastPurchase);
        Assert.Equal(new DateOnly(2026, 12, 10), activity.LastPurchase!.Date);
        Assert.Equal(5, activity.LastPurchase.Quantity);
        Assert.NotNull(activity.LastSale);
        Assert.Equal(new DateOnly(2026, 12, 18), activity.LastSale!.Date);
        Assert.Equal(1, activity.LastSale.Quantity);
        Assert.Equal("上次进货 12 月 10 日，进了 5 辆；最近卖出是昨天，卖了 1 辆。", activity.FormatHumanText(clock.Today, "辆"));
    }
}
