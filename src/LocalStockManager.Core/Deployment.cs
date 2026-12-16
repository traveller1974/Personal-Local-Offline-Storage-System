using System.IO.Compression;
using System.Text;
using System.Text.Encodings.Web;
using System.Text.Json;

namespace LocalStockManager.Core;

/// <summary>预配置导入（儿子预置、父母零配置）：文件由家人生成，只在本机导入一次，
/// 导入后密钥经 DPAPI 加密保存，界面提示删掉原文件；密钥不进仓库/安装包/备份/日志。</summary>
public sealed record Preconfig(string DefaultProvider, string QwenEndpoint, string Workspace,
    bool SupplementEnabled, string QwenKey, string DeepSeekKey)
{
    public static Preconfig Parse(string json)
    {
        Preconfig? value;
        try { value = JsonSerializer.Deserialize<Preconfig>(json); }
        catch (JsonException) { throw new BusinessException("这个预配置不完整，请让家人重新发一份。"); }
        if (value is null || value.DefaultProvider is not ("Qwen" or "DeepSeek"))
            throw new BusinessException("这个预配置不完整，请让家人重新发一份。");
        if (!Uri.TryCreate(value.QwenEndpoint, UriKind.Absolute, out var uri) || uri.Scheme != "https")
            throw new BusinessException("预配置里的服务地址不对，请让家人重新发一份。");
        return value with { QwenKey = value.QwenKey?.Trim() ?? "", DeepSeekKey = value.DeepSeekKey?.Trim() ?? "",
            Workspace = value.Workspace?.Trim() ?? "" };
    }
    /// <summary>给家人生成预配置文件的模板说明（不含真实密钥）。</summary>
    public static string Template() => JsonSerializer.Serialize(new Preconfig("Qwen",
        Recognition.QwenConfiguration.Beijing, "", false, "在这里填千问密钥", "在这里填DeepSeek密钥"),
        new JsonSerializerOptions { WriteIndented = true, Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping });
}

public sealed partial class StockService
{
    public const string SampleNote = "示例数据，练手用，可一键清空";

    /// <summary>自动备份：每天一份，保留最近 keep 份，放在数据目录同级的 AutoBackups。
    /// 今天已有就跳过；失败抛大白话异常，由界面提示但不挡记账。</summary>
    public string? AutoBackupIfDue(int keep = 14)
    {
        var folder = Path.Combine(Path.GetDirectoryName(DataDirectory)!, "AutoBackups");
        Directory.CreateDirectory(folder);
        var today = Path.Combine(folder, $"auto-{clock.Today:yyyyMMdd}.stockbackup");
        if (File.Exists(today)) return null;
        Backup(today);
        foreach (var old in Directory.GetFiles(folder, "auto-*.stockbackup")
                     .OrderByDescending(f => f, StringComparer.Ordinal).Skip(Math.Max(keep, 1)))
            try { File.Delete(old); } catch { /* 删不掉下次再清，不挡正事 */ }
        return today;
    }

    /// <summary>导出诊断包给家人远程排查：只含版本/数量/完整性/日志尾部/设置摘要，
    /// 绝不含密钥、库存明细和照片。摘要里带 key/secret/token 字样的项直接剔除。</summary>
    public void ExportDiagnosticPackage(string destination, IReadOnlyDictionary<string, string> settingsSummary)
    {
        lock (gate)
        {
            string integrity;
            try { ValidateIntegrity(); integrity = "正常"; }
            catch (BusinessException ex) { integrity = ex.Message; }
            using var cn = Connect();
            long Count(string sql) => Convert.ToInt64(Scalar(cn, null, sql));
            var info = new Dictionary<string, object?>
            {
                ["生成时间"] = clock.Now.ToString("O"),
                ["数据库版本"] = Convert.ToInt32(Scalar(cn, null, "PRAGMA user_version")),
                ["完整性"] = integrity,
                ["货品种数"] = Count("SELECT COUNT(*) FROM Product"),
                ["单据数"] = Count("SELECT COUNT(*) FROM Document"),
                ["照片数"] = Count("SELECT COUNT(*) FROM Attachment"),
                ["保留起始日期"] = Rules.DateText(Cutoff),
                ["设置摘要"] = settingsSummary
                    .Where(kv => !kv.Key.Contains("key", StringComparison.OrdinalIgnoreCase)
                              && !kv.Key.Contains("secret", StringComparison.OrdinalIgnoreCase)
                              && !kv.Key.Contains("token", StringComparison.OrdinalIgnoreCase))
                    .ToDictionary(kv => kv.Key, kv => kv.Value),
            };
            var full = Path.GetFullPath(destination);
            Directory.CreateDirectory(Path.GetDirectoryName(full)!);
            var pending = full + "." + Guid.NewGuid().ToString("N") + ".tmp.zip";
            try
            {
                using (var zip = ZipFile.Open(pending, ZipArchiveMode.Create))
                {
                    void Entry(string name, string text)
                    {
                        using var stream = zip.CreateEntry(name).Open();
                        var bytes = Encoding.UTF8.GetBytes(text);
                        stream.Write(bytes, 0, bytes.Length);
                    }
                    Entry("诊断说明.json", JsonSerializer.Serialize(info, new JsonSerializerOptions { WriteIndented = true, Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping }));
                    var log = Path.Combine(DataDirectory, "maintenance.log");
                    Entry("维护日志.txt", File.Exists(log)
                        ? string.Join('\n', File.ReadLines(log).TakeLast(200)) : "暂无日志。");
                    Entry("说明.txt", "这个包不含密钥、不含库存明细和照片，只给家人排查问题用。");
                }
                File.Move(pending, full, true);
            }
            finally { if (File.Exists(pending)) File.Delete(pending); }
        }
    }

    /// <summary>纠错记忆导出（查看/停用在设置界面，导出给家人看）：不含密钥。</summary>
    public void ExportCorrectionMemory(string destination)
    {
        var entries = CorrectionMemory().Select(e => new
        {
            e.DocumentId, e.RowId, e.HumanConfirmed, e.Enabled, e.RecordedAt,
            识别 = new { e.Original.Name, e.Original.Spec, e.Original.Color, e.Original.MaterialCode },
            确认 = new { e.Final.Name, e.Final.Spec, e.Final.Color, e.Final.MaterialCode, e.Final.Quantity },
        });
        var full = Path.GetFullPath(destination);
        Directory.CreateDirectory(Path.GetDirectoryName(full)!);
        File.WriteAllText(full, JsonSerializer.Serialize(entries, new JsonSerializerOptions { WriteIndented = true, Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping }), Encoding.UTF8);
    }

    /// <summary>示例数据练手：幂等，已有示例就不重复加。全部带示例备注，可一键清空。</summary>
    public int SeedSampleData()
    {
        lock (gate)
        {
            if (Products(includeInactive: true).Any(p => p.Note.StartsWith("示例数据"))) return 0;
        }
        var samples = new (ProductType Type, string Name, string Spec, string Color, long W, long S)[]
        {
            (ProductType.Vehicle, "示例小车", "A1型", "红色", 5, 2),
            (ProductType.Vehicle, "示例小车", "A1型", "蓝色", 3, 1),
            (ProductType.Battery, "示例电池", "48V20Ah", "", 10, 4),
            (ProductType.Charger, "示例充电器", "48V", "", 8, 3),
        };
        foreach (var s in samples)
        {
            var id = CreateProduct(s.Type, s.Name, s.Spec, s.Color, "", s.W, s.S, "sample-" + s.Name + s.Spec + s.Color);
            UpdateProductExtras(id, SampleNote, "");
        }
        var accessory = CreateAccessory("示例刹车片", SampleNote, "示例小车 A1型", 20, 5, key: "sample-accessory");
        UpdateProductExtras(accessory, SampleNote, "示例小车 A1型");
        return samples.Length + 1;
    }

    /// <summary>一键清空示例：只删示例货品和只含示例货品的单据；示例货品若混入真实单据则拒绝，
    /// 请家人处理。真实数据不提供真删除，此入口只针对示例。</summary>
    public int ClearSampleData()
    {
        lock (gate)
        {
            using var cn = Connect(); using var tx = cn.BeginTransaction();
            var ids = new List<long>();
            using (var cmd = Command(cn, tx, "SELECT Id FROM Product WHERE Note LIKE '示例数据%'"))
            using (var r = cmd.ExecuteReader()) { while (r.Read()) ids.Add(r.GetInt64(0)); }
            if (ids.Count == 0) { tx.Rollback(); return 0; }
            var list = string.Join(',', ids);
            var mixed = Convert.ToInt64(Scalar(cn, tx,
                $"SELECT COUNT(*) FROM DocumentLine WHERE ProductId NOT IN ({list}) AND DocumentId IN (SELECT DocumentId FROM DocumentLine WHERE ProductId IN ({list}))"));
            if (mixed > 0) throw new BusinessException("示例货品已经和真实单据混在一起了，请让家人来处理，先不要清空。");
            Run(cn, tx, $"DELETE FROM Attachment WHERE DocumentId IN (SELECT DocumentId FROM DocumentLine WHERE ProductId IN ({list}))");
            Run(cn, tx, $"DELETE FROM Document WHERE Id IN (SELECT DocumentId FROM DocumentLine WHERE ProductId IN ({list}))");
            Run(cn, tx, $"DELETE FROM DocumentLine WHERE ProductId IN ({list})");
            Run(cn, tx, $"DELETE FROM StockBalance WHERE ProductId IN ({list})");
            Run(cn, tx, $"DELETE FROM CarryForward WHERE ProductId IN ({list})");
            Run(cn, tx, $"DELETE FROM Product WHERE Id IN ({list})");
            tx.Commit();
            ValidateIntegrity();
            return ids.Count;
        }
    }
}
