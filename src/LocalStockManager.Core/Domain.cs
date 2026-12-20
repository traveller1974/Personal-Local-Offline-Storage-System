using Microsoft.Data.Sqlite;

namespace LocalStockManager.Core;

public sealed record QuickSaleResult(string DocumentId, Product Product, string? Warning);

/// <summary>初衷功能：3秒卖出、随手盘点、缺件参考标记、配件宽松建档。全部大白话报错。</summary>
public sealed partial class StockService
{
    /// <summary>首页速查：常用置顶（卖出次数多、最近用过在前），搜型号/名称/颜色/编码/备注俗称/适配车型/放在哪。</summary>
    public IReadOnlyList<Product> QuickProducts(string search = "", int limit = 100)
    {
        if (limit is < 1 or > 1000) throw new BusinessException("显示数量不对。");
        lock (gate)
        {
            using var cn = Connect();
            using var cmd = Command(cn, null, $"""
                SELECT {ProductColumns} FROM Product p JOIN StockBalance b ON b.ProductId=p.Id
                WHERE p.Active=1 AND {ProductSearchCondition("p", "$s")}
                ORDER BY (SELECT COALESCE(SUM(l.Quantity),0) FROM DocumentLine l JOIN Document d ON d.Id=l.DocumentId
                          WHERE l.ProductId=p.Id AND d.Kind='Sale' AND d.Status='Valid') DESC,
                         p.LastUsed DESC, p.Name, p.Spec, p.Id LIMIT $limit
                """, ("$s", search.Trim()), ("$limit", limit));
            using var r = cmd.ExecuteReader(); var items = new List<Product>();
            while (r.Read()) items.Add(ReadProduct(r));
            return items;
        }
    }

    public IReadOnlyList<Product> LowStock(long threshold = Rules.LowStockThreshold) =>
        QuickProducts(limit: 1000).Where(p => p.Total <= threshold).ToList();

    /// <summary>3秒卖出：减1（只扣仓库，与出货规则一致）。配件库存不够只警告不拦。</summary>
    public QuickSaleResult SellOne(long productId, string key, string channel = "零售")
    {
        var before = GetProduct(productId);
        var id = Commit(DocumentKind.Sale, channel, [new(productId, 1)], key);
        var after = GetProduct(productId);
        var warning = after.Warehouse < 0
            ? $"提醒：{before.Display} 仓库已经卖到 {after.Warehouse} 了，记得补录进货或盘点。"
            : after.IsLowStock() ? $"提醒：{before.Display} 只剩 {after.Total} 了，记得补货。" : null;
        return new(id, after, warning);
    }

    /// <summary>一键撤销刚记的卖出/进货（作废反向流水，不真删）。</summary>
    public string UndoDocument(string documentId, string key) => Void(documentId, "点错了，撤销", key);

    /// <summary>随手盘点：填实数、记原因，差额记一笔盘点调整流水。</summary>
    public string AdjustStock(long productId, long warehouseActual, long storeActual, string reason, string key)
    {
        reason = reason.Trim();
        if (reason.Length is 0 or > 500) throw new BusinessException("请写一句盘点原因，比如“数过了”或“拆件用了”。");
        Rules.Quantity(warehouseActual, true); Rules.Quantity(storeActual, true);
        lock (gate)
        {
            using var cn = Connect(); using var tx = cn.BeginTransaction();
            var old = ExistingSubmission(cn, tx, key); if (old != null) return old;
            var product = ProductById(cn, tx, productId);
            var impact = new StockImpact(product, warehouseActual - product.Warehouse, storeActual - product.Store);
            Rules.BalanceFor(product, warehouseActual, storeActual);
            var id = WriteDocument(cn, tx, DocumentKind.Adjust, "盘点", [impact], key, reason: reason);
            tx.Commit(); return id;
        }
    }

    /// <summary>缺件只作参考标记：可选、无校验、不拦截出货、不扣可卖数。</summary>
    public void SetMissingMark(long productId, long missingCount, string note)
    {
        if (missingCount < 0) throw new BusinessException("缺件数量不能是负数。");
        lock (gate)
        {
            using var cn = Connect(); _ = ProductById(cn, null, productId);
            Run(cn, null, "UPDATE Product SET MissingCount=$c,MissingNote=$n WHERE Id=$id",
                ("$c", missingCount), ("$n", note.Trim()), ("$id", productId));
        }
    }

    /// <summary>配件宽松建档：型号（名称）+备注即可，规格/颜色/编码可空，照片可选。</summary>
    public long CreateAccessory(string name, string note = "", string fitModels = "", long warehouse = 0, long store = 0, string? photoSource = null, string key = "")
    {
        name = Rules.Clean(name);
        if (name.Length is 0 or > 120) throw new BusinessException("配件至少写个型号或名字（最多120字）。");
        Rules.Quantity(warehouse, true); Rules.Quantity(store, true); Rules.Balance(warehouse, store);
        if (string.IsNullOrWhiteSpace(key)) key = Guid.NewGuid().ToString("N");
        lock (gate)
        {
            using var cn = Connect(); using var tx = cn.BeginTransaction();
            var old = ExistingSubmission(cn, tx, key);
            if (old != null) return Convert.ToInt64(Scalar(cn, tx, "SELECT ProductId FROM DocumentLine WHERE DocumentId=$id LIMIT 1", ("$id", old)));
            try
            {
                Run(cn, tx, """
                    INSERT INTO Product(Name,Spec,Unit,NameKey,SpecKey,Active,Type,Color,MaterialCode,Complete,ColorKey,CodeKey,LastUsed,Note,FitModels)
                    VALUES($n,'','件',$nk,'',1,'Accessory',NULL,NULL,0,'','',$d,$note,$fit)
                    """, ("$n", name), ("$nk", Rules.Identity(name)), ("$d", Rules.DateText(clock.Today)), ("$note", note.Trim()), ("$fit", fitModels.Trim()));
            }
            catch (SqliteException ex) when (ex.SqliteErrorCode == 19)
            {
                throw new BusinessException("已经有同型号的配件了，直接搜出来用就行（如果停用了请先启用）。");
            }
            var id = Convert.ToInt64(Scalar(cn, tx, "SELECT last_insert_rowid()"));
            Run(cn, tx, "INSERT INTO StockBalance VALUES($id,0,0); INSERT INTO CarryForward VALUES($id,0,0)", ("$id", id));
            WriteDocument(cn, tx, DocumentKind.Opening, "期初", [new(ProductById(cn, tx, id), warehouse, store)], key);
            tx.Commit();
            if (photoSource != null) SetProductPhoto(id, photoSource);
            return id;
        }
    }

    public void UpdateProductExtras(long productId, string note, string fitModels, string? location = null, string? alias = null)
    {
        var cleanLocation = location?.Trim();
        if (cleanLocation != null && cleanLocation.Length > 120)
            throw new BusinessException("「放在哪」最多写 120 字，写简短好记的位置就行。");
        var cleanAlias = alias == null ? null : ProductNameFormatter.CleanSingleLine(alias);
        if (cleanAlias != null && cleanAlias.Length > ProductNameFormatter.MaxAliasLength)
            throw new BusinessException($"「俗名」最多写 {ProductNameFormatter.MaxAliasLength} 字，写简短好记的叫法就行。");
        lock (gate)
        {
            using var cn = Connect(); _ = ProductById(cn, null, productId);
            if (cleanLocation != null && cleanAlias != null)
                Run(cn, null, "UPDATE Product SET Note=$n,FitModels=$f,Location=$loc,Alias=$a WHERE Id=$id",
                    ("$n", note.Trim()), ("$f", fitModels.Trim()), ("$loc", cleanLocation), ("$a", cleanAlias), ("$id", productId));
            else if (cleanLocation != null)
                Run(cn, null, "UPDATE Product SET Note=$n,FitModels=$f,Location=$loc WHERE Id=$id",
                    ("$n", note.Trim()), ("$f", fitModels.Trim()), ("$loc", cleanLocation), ("$id", productId));
            else if (cleanAlias != null)
                Run(cn, null, "UPDATE Product SET Note=$n,FitModels=$f,Alias=$a WHERE Id=$id",
                    ("$n", note.Trim()), ("$f", fitModels.Trim()), ("$a", cleanAlias), ("$id", productId));
            else
                Run(cn, null, "UPDATE Product SET Note=$n,FitModels=$f WHERE Id=$id",
                    ("$n", note.Trim()), ("$f", fitModels.Trim()), ("$id", productId));
        }
    }

    /// <summary>随时修改俗名（店里叫法），只影响显示与搜索，不影响厂家原单身份和历史单据。</summary>
    public void UpdateProductAlias(long productId, string alias)
    {
        var cleanAlias = ProductNameFormatter.CleanSingleLine(alias);
        if (cleanAlias.Length > ProductNameFormatter.MaxAliasLength)
            throw new BusinessException($"「俗名」最多写 {ProductNameFormatter.MaxAliasLength} 字，写简短好记的叫法就行。");
        lock (gate)
        {
            using var cn = Connect(); _ = ProductById(cn, null, productId);
            Run(cn, null, "UPDATE Product SET Alias=$a WHERE Id=$id",
                ("$a", cleanAlias), ("$id", productId));
        }
    }

    /// <summary>单件货品的「上次动静」：只查当前选中的这一件，只算有效进货单和卖出单，同单多行合并数量。</summary>
    public ProductRecentActivity GetProductRecentActivity(long productId)
    {
        lock (gate)
        {
            using var cn = Connect();
            return new(
                QueryLastMovement(cn, productId, DocumentKind.Purchase),
                QueryLastMovement(cn, productId, DocumentKind.Sale));
        }
    }

    private static ProductLastMovement? QueryLastMovement(SqliteConnection cn, long productId, DocumentKind kind)
    {
        using var cmd = Command(cn, null, """
            SELECT d.BusinessDate, COALESCE(SUM(l.Quantity), 0), MAX(l.Unit)
            FROM Document d
            JOIN DocumentLine l ON l.DocumentId = d.Id
            WHERE l.ProductId = $pid AND d.Kind = $kind AND d.Status = 'Valid'
            GROUP BY d.Id, d.BusinessDate, d.OccurredAt
            ORDER BY julianday(d.OccurredAt) DESC, d.Id DESC
            LIMIT 1
            """, ("$pid", productId), ("$kind", kind.ToString()));
        using var r = cmd.ExecuteReader();
        if (!r.Read()) return null;
        return new(DateOnly.Parse(r.GetString(0)), r.GetInt64(1), r.IsDBNull(2) ? "" : r.GetString(2));
    }

    /// <summary>适配车型用一次记一次。</summary>
    public void RememberFitModel(long productId, string model)
    {
        model = model.Trim(); if (model.Length == 0) return;
        var product = GetProduct(productId);
        var models = product.FitModels.Split('、', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries).ToList();
        if (!models.Contains(model)) { models.Add(model); UpdateProductExtras(productId, product.Note, string.Join("、", models)); }
    }

    public void SetProductPhoto(long productId, string sourcePath)
    {
        if (!File.Exists(sourcePath)) throw new BusinessException("找不到选中的照片文件，请重新选一张。");
        var ext = Path.GetExtension(sourcePath).ToLowerInvariant();
        if (ext is not (".jpg" or ".jpeg" or ".png")) throw new BusinessException("照片只支持JPG和PNG。");
        lock (gate)
        {
            using var cn = Connect(); _ = ProductById(cn, null, productId);
            var relative = $"photos/product-{productId}-{Guid.NewGuid():N}{ext}";
            var target = ManagedPath(relative);
            File.Copy(sourcePath, target);
            try
            {
                Run(cn, null, "UPDATE Product SET PhotoPath=$p WHERE Id=$id", ("$p", relative), ("$id", productId));
            }
            catch
            {
                try { File.Delete(target); } catch { }
                throw;
            }
        }
    }

    /// <summary>手工进货新建货品：先建零库存再记进货（两步各自幂等）。</summary>
    public long PurchaseNewProduct(ProductType type, string name, string spec, string color, string code, long quantity, string key)
    {
        Rules.Quantity(quantity, true);
        var id = CreateProduct(type, name, spec, color, code, 0, 0, key + "-create");
        if (quantity > 0) Commit(DocumentKind.Purchase, "厂家", [new(id, quantity)], key + "-buy");
        return id;
    }
}
