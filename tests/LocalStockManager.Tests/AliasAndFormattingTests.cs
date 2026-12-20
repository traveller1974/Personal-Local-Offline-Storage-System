using System.IO.Compression;
using System.Security.Cryptography;
using System.Text.Json;
using LocalStockManager.Core;
using Microsoft.Data.Sqlite;
using Xunit;

namespace LocalStockManager.Tests;

public sealed class AliasAndFormattingTests : IDisposable
{
    private readonly string root = Path.Combine(Path.GetTempPath(), "lsm-alias-" + Guid.NewGuid().ToString("N"));
    private readonly TestClock clock = new() { Today = new DateOnly(2026, 12, 20) };

    public AliasAndFormattingTests() => Directory.CreateDirectory(root);

    public void Dispose()
    {
        try { Directory.Delete(root, true); } catch { }
    }

    private static string Key() => Guid.NewGuid().ToString("N");

    [Fact]
    public void SuggestAliasHandlesRealInvoiceSamplesWithoutGuessingVehicleBattery()
    {
        // 成车不猜 60V/72V，只拼名称+主颜色
        Assert.Equal("优星 栀子白", ProductNameFormatter.SuggestAlias(ProductType.Vehicle, "优星", "VQS-RC20/0800/12DGK0", "栀子白"));
        Assert.Equal("路行M3 合金亮红", ProductNameFormatter.SuggestAlias(ProductType.Vehicle, "路行M3", "VQS-SB22/1000/12DDJ4", "合金亮红/陶爱黑/智橙标准版 v1.0"));

        // 电池计算串数电压
        Assert.Equal("60V22A 铅酸电池", ProductNameFormatter.SuggestAlias(ProductType.Battery, "铅酸电池", "5×12V/22Ah/石墨\n板/DMF/181×77×170", ""));
        Assert.Equal("72V24A 铅酸电池", ProductNameFormatter.SuggestAlias(ProductType.Battery, "铅酸电池", "6×12V/24Ah/石墨\n板/DMF/182×77×171", ""));

        // 充电器提取电压电流
        Assert.Equal("60V3A 充电器", ProductNameFormatter.SuggestAlias(ProductType.Charger, "充电器", "60V3A/铅酸 20-22Ah/国二", ""));
        Assert.Equal("72V3A 充电器", ProductNameFormatter.SuggestAlias(ProductType.Charger, "充电器", "72V3A/铅酸 20-22Ah/国二", ""));

        // 配件泛称自动从规格提炼，且不重复拼接颜色
        Assert.Equal("路行M3 前后护杠", ProductNameFormatter.SuggestAlias(ProductType.Accessory, "附件", "选配组件 路行 M3/前后护杠/无锡", ""));
        Assert.Equal("路行M3 靠背 合金亮红", ProductNameFormatter.SuggestAlias(ProductType.Accessory, "附件", "选配组件 路行 M3/靠背/无锡 合金亮红 cmw", "合金亮红 cmw"));

        // 厂家摘要自动折叠换行并去重颜色
        var summary = ProductNameFormatter.FactorySummary("附件", "选配组件 路行 M3/靠背/无锡\n合金亮红 cmw", "合金亮红 cmw", "210192759", includeName: true);
        Assert.DoesNotContain("\n", summary);
        Assert.Equal(1, summary.Split("合金亮红").Length - 1);
    }

    [Fact]
    public void StructuredAccessoriesRemainSeparateAndMatchAfterNewlineNormalization()
    {
        var service = new StockService(Path.Combine(root, "data"), clock);
        var a1 = service.CreateProduct(ProductType.Accessory, "附件", "选配组件 路行 M3/前后护杠/无锡", "", "210192761", 0, 0, Key());
        var a2 = service.CreateProduct(ProductType.Accessory, "附件", "选配组件 路行 M3/靠背/无锡 合金亮红 cmw", "合金亮红 cmw", "210192759", 0, 0, Key());
        var a3 = service.CreateProduct(ProductType.Accessory, "附件", "选配组件 路行 M3/靠背/无锡 曙光白", "曙光白", "210197195", 0, 0, Key());
        var a4 = service.CreateProduct(ProductType.Accessory, "附件", "选配组件 路行 M3/靠背/无锡 钻石灰", "钻石灰", "210192758", 0, 0, Key());
        var a5 = service.CreateProduct(ProductType.Accessory, "附件", "选配组件 路行 M3/靠背/无锡 陶爱黑", "陶爱黑", "210200824", 0, 0, Key());

        var docId = service.Commit(DocumentKind.Purchase, "厂家", [new(a1, 10), new(a2, 6), new(a3, 3), new(a4, 8), new(a5, 3)], Key());
        Assert.Equal(5, new[] { a1, a2, a3, a4, a5 }.Distinct().Count());
        Assert.Equal(5, service.Products().Count);
        Assert.Equal(10, service.GetProduct(a1).Total);
        Assert.Equal(6, service.GetProduct(a2).Total);
        Assert.Equal(3, service.GetProduct(a3).Total);
        Assert.Equal(8, service.GetProduct(a4).Total);
        Assert.Equal(3, service.GetProduct(a5).Total);

        // 下次识别带硬换行的规格时仍应精准匹配各自独立档案，绝不误并成第一个「附件」
        var recRow = new RecognizedRow("2", "附件(210192759)", "附件", "210192759",
            "选配组件 路行 M3/靠背/无锡\n合金亮红 cmw", "合金亮红 cmw", ProductType.Accessory, "附件", "6", "Z1", "A", []);
        var match = service.MatchRecognition(recRow, "style1");
        Assert.NotNull(match.Selected);
        Assert.Equal(a2, match.Selected!.Id);

        // 泛称未知配件（新颜色新编码）不应被宽松匹配误吸附到已有「附件」上
        var newRecRow = new RecognizedRow("6", "附件(210999999)", "附件", "210999999",
            "选配组件 路行 M3/靠背/无锡 星空蓝", "星空蓝", ProductType.Accessory, "附件", "2", "Z1", "A", []);
        Assert.Null(service.MatchRecognition(newRecRow, "style1").Selected);

        var doc = service.GetDocument(docId);
        Assert.Equal("附件 30 件", DocumentDisplay.FormatCategorySummary(doc.Lines));
        var preview = DocumentDisplay.FormatCompactPreview(doc.Lines, id => id == a1 ? "M3 护杠" : null, maxItems: 2);
        Assert.StartsWith("共 5 项：M3 护杠 ×10、", preview);
        Assert.EndsWith(" 等", preview);
    }

    [Fact]
    public void AliasCanBeUpdatedFreelyAndIsSearchableAcrossProductsAndDocuments()
    {
        var service = new StockService(Path.Combine(root, "data"), clock);
        var id = service.CreateProduct(ProductType.Vehicle, "路行M3", "VQS-SB22/1000/12DDJ4", "合金亮红", "200038637", 4, 0, Key());
        service.Commit(DocumentKind.Purchase, "厂家", [new(id, 2)], Key());

        // 已有库存和单据仍可直接改俗名，不锁账
        service.UpdateProductAlias(id, "亮红小龟 带尾箱");
        var p = service.GetProduct(id);
        Assert.Equal("亮红小龟 带尾箱", p.Alias);
        Assert.Equal("亮红小龟 带尾箱", p.ShortTitle);
        Assert.Contains("亮红小龟 带尾箱", p.Display);
        Assert.Equal("路行M3", p.Name);

        // UpdateProductExtras 不传 alias 时不清空已有俗名
        service.UpdateProductExtras(id, "备注信息", "通用", "仓库一排");
        Assert.Equal("亮红小龟 带尾箱", service.GetProduct(id).Alias);

        // 超过 80 字拒绝
        Assert.Throws<BusinessException>(() => service.UpdateProductAlias(id, new string('啊', 81)));

        // 搜索俗名覆盖首页、列表、分页、导出与查单据
        Assert.Equal(id, Assert.Single(service.QuickProducts("带尾箱")).Id);
        Assert.Equal(id, Assert.Single(service.Products("亮红小龟")).Id);
        Assert.Equal(id, Assert.Single(service.ProductPage(search: "带尾箱").Items).Id);
        Assert.Equal(id, service.Inventory(search: "亮红小龟").Single().Id);
        var docs = service.QueryPage(new QueryFilter(clock.Today, clock.Today, Search: "带尾箱"));
        Assert.Equal(1, docs.Count);
        Assert.Equal(id, docs.Items[0].Lines[0].ProductId);
    }

    [Fact]
    public void LegacyV4DatabaseUpgradesToV5AndRestoresOldV4Backup()
    {
        var v4Dir = Path.Combine(root, "v4data");
        Directory.CreateDirectory(Path.Combine(v4Dir, "photos"));
        var dbPath = Path.Combine(v4Dir, "stock.db");

        // 用当前程序先建好库，再删掉 Alias 列并降 user_version=4 模拟真实 v4 老库
        var seed = new StockService(v4Dir, clock);
        var id = seed.CreateProduct(ProductType.Vehicle, "优星", "VQS-RC20", "栀子白", "200039351", 3, 1, Key());
        seed.UpdateProductExtras(id, "老备注", "", "店门口");
        SqliteConnection.ClearAllPools();

        using (var cn = new SqliteConnection($"Data Source={dbPath};Pooling=False"))
        {
            cn.Open();
            using var cmd = cn.CreateCommand();
            cmd.CommandText = """
                PRAGMA foreign_keys=OFF;
                CREATE TABLE ProductV4(Id INTEGER PRIMARY KEY AUTOINCREMENT, Name TEXT NOT NULL, Spec TEXT NOT NULL, Unit TEXT NOT NULL,
                  NameKey TEXT NOT NULL, SpecKey TEXT NOT NULL, Active INTEGER NOT NULL CHECK(Active IN(0,1)),
                  Type TEXT NOT NULL DEFAULT 'Unknown', Color TEXT, MaterialCode TEXT, Complete INTEGER NOT NULL DEFAULT 0 CHECK(Complete IN(0,1)),
                  ColorKey TEXT NOT NULL DEFAULT '', CodeKey TEXT NOT NULL DEFAULT '', LastUsed TEXT NOT NULL,
                  Note TEXT NOT NULL DEFAULT '', PhotoPath TEXT, MissingCount INTEGER NOT NULL DEFAULT 0,
                  MissingNote TEXT NOT NULL DEFAULT '', FitModels TEXT NOT NULL DEFAULT '', Location TEXT NOT NULL DEFAULT '');
                INSERT INTO ProductV4 SELECT Id,Name,Spec,Unit,NameKey,SpecKey,Active,Type,Color,MaterialCode,Complete,ColorKey,CodeKey,LastUsed,Note,PhotoPath,MissingCount,MissingNote,FitModels,Location FROM Product;
                DROP TABLE Product;
                ALTER TABLE ProductV4 RENAME TO Product;
                CREATE UNIQUE INDEX UX_Product_Identity ON Product(Type,NameKey,SpecKey,ColorKey,CodeKey) WHERE Complete=1;
                CREATE UNIQUE INDEX UX_Product_Legacy ON Product(NameKey,SpecKey) WHERE Complete=0;
                CREATE INDEX IX_Product_Filter ON Product(Type,Name,Spec,Color,MaterialCode);
                DROP INDEX IF EXISTS IX_Document_Wholesale;
                DROP INDEX IF EXISTS IX_Partner_Active;
                DROP TABLE IF EXISTS WholesalePartner;
                CREATE TABLE DocumentV4(Id TEXT PRIMARY KEY, Number TEXT NOT NULL UNIQUE, Kind TEXT NOT NULL, Channel TEXT NOT NULL, Status TEXT NOT NULL,
                    BusinessDate TEXT NOT NULL, OccurredAt TEXT NOT NULL, SubmissionKey TEXT NOT NULL UNIQUE, OriginalId TEXT, VoidId TEXT, VoidAt TEXT, Reason TEXT NOT NULL DEFAULT '');
                INSERT INTO DocumentV4 SELECT Id,Number,Kind,Channel,Status,BusinessDate,OccurredAt,SubmissionKey,OriginalId,VoidId,VoidAt,Reason FROM Document;
                DROP TABLE Document;
                ALTER TABLE DocumentV4 RENAME TO Document;
                CREATE INDEX IX_Document_Date ON Document(BusinessDate,OccurredAt);
                CREATE INDEX IX_Document_Query ON Document(BusinessDate,Kind,Status,OccurredAt,Id);
                PRAGMA user_version=4;
                """;
            cmd.ExecuteNonQuery();
        }

        // 打包 v4 旧备份
        var v4Backup = Path.Combine(root, "legacy-v4.stockbackup");
        var stage = Path.Combine(root, "v4stage");
        Directory.CreateDirectory(stage);
        File.Copy(dbPath, Path.Combine(stage, "stock.db"));
        var dbHash = Convert.ToHexString(SHA256.HashData(File.ReadAllBytes(Path.Combine(stage, "stock.db"))));
        File.WriteAllText(Path.Combine(stage, "manifest.json"),
            JsonSerializer.Serialize(new { SchemaVersion = 4, Files = new Dictionary<string, string> { ["stock.db"] = dbHash } }));
        ZipFile.CreateFromDirectory(stage, v4Backup);

        // 1. 直接打开 v4 库自动升到 v5，生成保护备份，保留数据
        var upgraded = new StockService(v4Dir, clock);
        var p = upgraded.GetProduct(id);
        Assert.Equal("", p.Alias);
        Assert.Equal("店门口", p.Location);
        Assert.Equal((3L, 1L), (p.Warehouse, p.Store));
        upgraded.UpdateProductAlias(id, "优星小白");
        upgraded.ValidateIntegrity();

        // 2. v5 备份恢复往返保留俗名
        var v5Backup = Path.Combine(root, "v5.stockbackup");
        upgraded.Backup(v5Backup);
        var restoredV5 = new StockService(Path.Combine(root, "restored-v5"), clock);
        restoredV5.Restore(v5Backup);
        Assert.Equal("优星小白", restoredV5.GetProduct(id).Alias);

        // 3. 恢复旧 v4 备份也自动升到 v5
        var restoredV4 = new StockService(Path.Combine(root, "restored-v4"), clock);
        restoredV4.Restore(v4Backup);
        Assert.Equal("", restoredV4.GetProduct(id).Alias);
        Assert.Equal("店门口", restoredV4.GetProduct(id).Location);
        Assert.Equal(4, restoredV4.GetProduct(id).Total);
    }

    [Fact]
    public void CategorySummaryOrdersTypesAndSkipsZeroes()
    {
        var lines = new List<DocumentLine>
        {
            new(1, "优星", "S1", "辆", 7, 7, 0, Type: ProductType.Vehicle),
            new(2, "铅酸电池", "B1", "组", 12, 12, 0, Type: ProductType.Battery),
            new(3, "充电器", "C1", "个", 25, 25, 0, Type: ProductType.Charger),
            new(4, "附件", "A1", "件", 10, 10, 0, Type: ProductType.Accessory),
            new(5, "附件", "A2", "件", 0, 0, 0, Type: ProductType.Accessory),
        };
        Assert.Equal("成车 7 辆 · 电池 12 组 · 充电器 25 个 · 附件 10 件", DocumentDisplay.FormatCategorySummary(lines));
    }
}
