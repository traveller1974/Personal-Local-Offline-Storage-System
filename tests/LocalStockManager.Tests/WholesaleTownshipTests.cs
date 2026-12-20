using ClosedXML.Excel;
using LocalStockManager.Core;
using Microsoft.Data.Sqlite;
using Xunit;

namespace LocalStockManager.Tests;

public sealed class WholesaleTownshipTests : IDisposable
{
    private readonly string root = Path.Combine(Path.GetTempPath(), "stock-wholesale-" + Guid.NewGuid().ToString("N"));
    private readonly TestClock clock = new();
    private string Data => Path.Combine(root, "Data");
    private static string Key() => Guid.NewGuid().ToString("N");
    public void Dispose() { try { if (Directory.Exists(root)) Directory.Delete(root, true); } catch { } }

    [Fact]
    public void SchemaV6CreatesWholesaleTablesAndBackupRoundTrips()
    {
        var s = new StockService(Data, clock);
        var pid = s.CreatePartner("王集镇", "老李车行", "13800001111", "周三送货");
        var car = s.CreateProduct(ProductType.Vehicle, "路行M3", "2026", "红", "C01", 10, 0, Key());
        var docId = s.Commit(DocumentKind.Sale, "批发", [new(car, 2)], Key(), partnerId: pid, reason: "收据101");

        using (var cn = new SqliteConnection($"Data Source={s.DatabasePath};Pooling=False"))
        {
            cn.Open();
            using var cmd = cn.CreateCommand();
            cmd.CommandText = "PRAGMA user_version";
            Assert.Equal(6L, (long)cmd.ExecuteScalar()!);
        }

        var backup = Path.Combine(root, "v6.stockbackup");
        s.Backup(backup);

        s.Void(docId, "开错", Key());
        Assert.Equal(10, s.GetProduct(car).Warehouse);

        s.Restore(backup);
        Assert.Equal(8, s.GetProduct(car).Warehouse);
        var restored = s.GetDocument(docId);
        Assert.Equal("王集镇", restored.TownshipSnapshot);
        Assert.Equal("老李车行", restored.PartnerNameSnapshot);
        Assert.Equal(pid, restored.PartnerId);
        Assert.Equal("收据101", restored.Reason);
    }

    [Fact]
    public void MigrateFromV5CreatesProtectionBackupAndKeepsHistory()
    {
        var s = new StockService(Data, clock);
        var car = s.CreateProduct(ProductType.Vehicle, "老车", "A", "黑", "K1", 5, 0, Key());
        var legacyWholesale = s.Commit(DocumentKind.Sale, "批发", [new(car, 1)], Key());

        // 模拟一份 v5 数据库（删除 v6 表/列并把 user_version 退回 5）
        var v5Data = Path.Combine(root, "V5Data");
        Directory.CreateDirectory(v5Data);
        File.Copy(s.DatabasePath, Path.Combine(v5Data, "stock.db"));
        using (var cn = new SqliteConnection($"Data Source={Path.Combine(v5Data, "stock.db")};Pooling=False"))
        {
            cn.Open();
            using var cmd = cn.CreateCommand();
            cmd.CommandText = """
                PRAGMA foreign_keys=OFF;
                DROP INDEX IF EXISTS IX_Document_Wholesale;
                DROP INDEX IF EXISTS IX_Partner_Active;
                DROP TABLE IF EXISTS WholesalePartner;
                CREATE TABLE DocV5(Id TEXT PRIMARY KEY, Number TEXT NOT NULL UNIQUE, Kind TEXT NOT NULL, Channel TEXT NOT NULL, Status TEXT NOT NULL,
                    BusinessDate TEXT NOT NULL, OccurredAt TEXT NOT NULL, SubmissionKey TEXT NOT NULL UNIQUE, OriginalId TEXT, VoidId TEXT, VoidAt TEXT, Reason TEXT NOT NULL DEFAULT '');
                INSERT INTO DocV5 SELECT Id,Number,Kind,Channel,Status,BusinessDate,OccurredAt,SubmissionKey,OriginalId,VoidId,VoidAt,Reason FROM Document;
                DROP TABLE Document;
                ALTER TABLE DocV5 RENAME TO Document;
                PRAGMA user_version=5;
                """;
            cmd.ExecuteNonQuery();
        }

        var upgraded = new StockService(v5Data, clock);
        Assert.Single(Directory.GetFiles(Path.Combine(root, "ProtectionBackups"), "*.stockbackup"));
        var doc = upgraded.GetDocument(legacyWholesale);
        Assert.Equal("", doc.TownshipSnapshot);
        Assert.Equal(4, upgraded.GetProduct(car).Warehouse);

        var summary = upgraded.SummarizeWholesaleByTownship(clock.Today, clock.Today);
        Assert.Single(summary);
        Assert.Equal(StockService.UnknownTownshipLabel, summary[0].Township);
        Assert.Equal(1, summary[0].VehicleCount);
    }

    [Fact]
    public void PartnerUpdateAndDeactivateDoNotAlterHistoricalSnapshots()
    {
        var s = new StockService(Data, clock);
        var pid = s.CreatePartner("王集镇", "老李车行");
        // 重名/全半角规范化拦截
        Assert.Throws<BusinessException>(() => s.CreatePartner("  王集镇 ", "老李车行"));

        var car = s.CreateProduct(ProductType.Vehicle, "车型A", "S", "白", "1", 5, 0, Key());
        var docId = s.Commit(DocumentKind.Sale, "批发", [new(car, 2)], Key(), partnerId: pid);

        // 改名并停用
        s.UpdatePartner(pid, "新王集镇", "李记旗舰店", "139", "搬迁", active: false);
        var doc = s.GetDocument(docId);
        Assert.Equal("王集镇", doc.TownshipSnapshot);
        Assert.Equal("老李车行", doc.PartnerNameSnapshot);
        Assert.Equal("王集镇 · 老李车行", doc.PartnerDisplay);

        // 停用门店不能再开新单
        Assert.Throws<BusinessException>(() => s.Commit(DocumentKind.Sale, "批发", [new(car, 1)], Key(), partnerId: pid));
        // 零售单不能挂门店
        Assert.Throws<BusinessException>(() => s.Commit(DocumentKind.Sale, "零售", [new(car, 1)], Key(), partnerId: pid));

        // 默认列表隐藏已停用门店，勾选显示可见
        Assert.Empty(s.ListPartners());
        Assert.Single(s.ListPartners(includeInactive: true));
    }

    [Fact]
    public void SearchMatchesTownshipWholeOrderAndProductReverseLookup()
    {
        var s = new StockService(Data, clock);
        var wang = s.CreatePartner("王集镇", "老李车行");
        var liu = s.CreatePartner("刘湾镇", "小张电动");
        var carA = s.CreateProduct(ProductType.Vehicle, "路行M3", "2026", "红", "C1", 10, 0, Key());
        var bat = s.CreateProduct(ProductType.Battery, "铅酸电池", "60V22A", "", "B1", 10, 0, Key());
        var charger = s.CreateProduct(ProductType.Charger, "智能充电器", "60V3A", "", "G1", 10, 0, Key());

        s.Commit(DocumentKind.Sale, "批发", [new(carA, 2), new(bat, 2)], Key(), partnerId: wang);
        s.Commit(DocumentKind.Sale, "批发", [new(carA, 1), new(charger, 3)], Key(), partnerId: liu);
        s.Commit(DocumentKind.Sale, "零售", [new(carA, 1)], Key());

        // 搜乡镇名：返回该乡镇整张单的所有明细行
        var byTown = s.QueryPage(new QueryFilter(clock.Today, clock.Today, Channel: "批发", Search: "王集镇"));
        Assert.Single(byTown.Items);
        Assert.Equal(2, byTown.Items[0].Lines.Count);

        // 搜货品反查铺到了哪些乡镇：只算匹配货品行
        var byProduct = s.SummarizeWholesaleByTownship(clock.Today, clock.Today, search: "路行M3");
        Assert.Equal(2, byProduct.Count);
        Assert.Equal("王集镇", byProduct[0].Township);
        Assert.Equal(2, byProduct[0].VehicleCount);
        Assert.Equal(0, byProduct[0].BatteryCount);
        Assert.Equal("刘湾镇", byProduct[1].Township);
        Assert.Equal(1, byProduct[1].VehicleCount);
        Assert.Equal(0, byProduct[1].ChargerCount);

        // 搜乡镇做汇总：整单两类都统计进来
        var townOnly = s.SummarizeWholesaleByTownship(clock.Today, clock.Today, township: "王集镇");
        Assert.Single(townOnly);
        Assert.Equal(2, townOnly[0].VehicleCount);
        Assert.Equal(2, townOnly[0].BatteryCount);
        Assert.Equal(4, townOnly[0].TotalQuantity);
    }

    [Fact]
    public void VoidExcludesFromTownshipSummaryAndDormantPartnersDetected()
    {
        var s = new StockService(Data, clock);
        var active = s.CreatePartner("王集镇", "老李车行");
        var dormant = s.CreatePartner("陈集乡", "阿明修理部");
        var car = s.CreateProduct(ProductType.Vehicle, "车型X", "1", "蓝", "X1", 5, 0, Key());
        var acc = s.CreateAccessory("后视镜", warehouse: 0, key: Key());

        // 配件允许负库存，与整车混批
        var docId = s.Commit(DocumentKind.Sale, "批发", [new(car, 2), new(acc, 3)], Key(), partnerId: active, reason: "送货单88");
        Assert.Equal(-3, s.GetProduct(acc).Warehouse);

        var dormantList = s.ListDormantPartners(clock.Today, clock.Today);
        Assert.Single(dormantList);
        Assert.Equal(dormant, dormantList[0].Id);

        // 微信清单文案
        var doc = s.GetDocument(docId);
        var text = DocumentDisplay.FormatWholesaleWeChatText(doc);
        Assert.Contains("王集镇 · 老李车行", text);
        Assert.Contains("成车 2 辆", text);
        Assert.Contains("送货单88", text);
        Assert.Equal("批发", DocumentDisplay.ListTagText(doc.Kind, doc.Channel, doc.Status));
        Assert.Equal("Wholesale", DocumentDisplay.ListTagKind(doc.Kind, doc.Channel, doc.Status));

        // 导出 Excel 含「批发乡镇」「批发门店」列
        var xlsx = Path.Combine(root, "wholesale.xlsx");
        ExcelExporter.Export(s, new QueryFilter(clock.Today, clock.Today, Channel: "批发"), xlsx);
        using (var wb = new XLWorkbook(xlsx))
        {
            var ws = wb.Worksheet("明细");
            var headers = Enumerable.Range(1, ws.LastColumnUsed()!.ColumnNumber()).Select(c => ws.Cell(1, c).GetString()).ToList();
            var twCol = headers.IndexOf("批发乡镇") + 1;
            var stCol = headers.IndexOf("批发门店") + 1;
            Assert.True(twCol > 0 && stCol > 0);
            Assert.Equal("王集镇", ws.Cell(2, twCol).GetString());
            Assert.Equal("老李车行", ws.Cell(2, stCol).GetString());
        }

        // 作废后自动从乡镇统计剔除，反向单保留快照
        var revId = s.Void(docId, "取消订单", Key());
        var rev = s.GetDocument(revId);
        Assert.Equal("王集镇", rev.TownshipSnapshot);
        Assert.Equal(5, s.GetProduct(car).Warehouse);
        Assert.Empty(s.SummarizeWholesaleByTownship(clock.Today, clock.Today));
        Assert.Equal(2, s.ListDormantPartners(clock.Today, clock.Today).Count);
    }
}
