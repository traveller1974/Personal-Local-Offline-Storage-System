using Microsoft.Data.Sqlite;

namespace LocalStockManager.Core;

/// <summary>乡镇批发门店档案、按乡镇/门店聚合统计与久未拿货提醒。</summary>
public sealed partial class StockService
{
    public const string UnknownTownshipLabel = "未写乡镇";

    private const string PartnerColumns = "Id,Township,StoreName,Contact,Note,Active,LastUsed";

    private static WholesalePartner ReadPartner(SqliteDataReader r) =>
        new(r.GetInt64(0), r.GetString(1), r.GetString(2), r.GetString(3), r.GetString(4), r.GetInt64(5) != 0, r.GetString(6));

    private static WholesalePartner PartnerById(SqliteConnection cn, SqliteTransaction? tx, long id)
    {
        using var cmd = Command(cn, tx, $"SELECT {PartnerColumns} FROM WholesalePartner WHERE Id=$id", ("$id", id));
        using var r = cmd.ExecuteReader();
        if (!r.Read()) throw new BusinessException("找不到这个乡镇门店，可能还没建档。");
        return ReadPartner(r);
    }

    public WholesalePartner GetPartner(long id)
    {
        lock (gate)
        {
            using var cn = Connect();
            return PartnerById(cn, null, id);
        }
    }

    public IReadOnlyList<WholesalePartner> ListPartners(string search = "", bool includeInactive = false)
    {
        var s = search.Trim();
        lock (gate)
        {
            using var cn = Connect();
            using var cmd = Command(cn, null, $"""
                SELECT {PartnerColumns} FROM WholesalePartner
                WHERE ($inc=1 OR Active=1)
                  AND ($s='' OR instr(lower(Township),lower($s))>0
                       OR instr(lower(StoreName),lower($s))>0
                       OR instr(lower(Contact),lower($s))>0
                       OR instr(lower(Note),lower($s))>0)
                ORDER BY Active DESC, LastUsed DESC, Township, StoreName, Id
                """, ("$inc", includeInactive ? 1 : 0), ("$s", s));
            using var r = cmd.ExecuteReader();
            var list = new List<WholesalePartner>();
            while (r.Read()) list.Add(ReadPartner(r));
            return list;
        }
    }

    public IReadOnlyList<string> ListTownships(bool includeInactive = false)
    {
        lock (gate)
        {
            using var cn = Connect();
            var set = new SortedSet<string>(StringComparer.CurrentCulture);
            using (var cmd = Command(cn, null, "SELECT DISTINCT Township FROM WholesalePartner WHERE ($inc=1 OR Active=1) AND Township<>''",
                       ("$inc", includeInactive ? 1 : 0)))
            using (var r = cmd.ExecuteReader())
                while (r.Read()) set.Add(r.GetString(0));
            using (var cmd = Command(cn, null, "SELECT DISTINCT TownshipSnapshot FROM Document WHERE Channel='批发' AND TownshipSnapshot<>''"))
            using (var r = cmd.ExecuteReader())
                while (r.Read()) set.Add(r.GetString(0));
            return set.ToList();
        }
    }

    private static (string Township, string StoreName, string Contact, string Note) ValidatePartner(
        string township, string storeName, string contact, string note)
    {
        township = Rules.Clean(township);
        storeName = Rules.Clean(storeName);
        contact = Rules.Clean(contact);
        note = note.Trim();
        if (township.Length is 0 or > 60)
            throw new BusinessException("请填写乡镇名称（1到60字），比如“王集镇”。");
        if (storeName.Length > 80)
            throw new BusinessException("门店/老板称呼最多 80 字。");
        if (contact.Length > 60)
            throw new BusinessException("联系方式最多 60 字。");
        if (note.Length > 200)
            throw new BusinessException("备注最多 200 字。");
        return (township, storeName, contact, note);
    }

    public long CreatePartner(string township, string storeName = "", string contact = "", string note = "")
    {
        (township, storeName, contact, note) = ValidatePartner(township, storeName, contact, note);
        lock (gate)
        {
            using var cn = Connect();
            try
            {
                Run(cn, null, """
                    INSERT INTO WholesalePartner(Township,StoreName,Contact,Note,TownshipKey,StoreNameKey,Active,LastUsed)
                    VALUES($t,$s,$c,$n,$tk,$sk,1,'')
                    """,
                    ("$t", township), ("$s", storeName), ("$c", contact), ("$n", note),
                    ("$tk", Rules.Identity(township)), ("$sk", Rules.Identity(storeName)));
                return Convert.ToInt64(Scalar(cn, null, "SELECT last_insert_rowid()"));
            }
            catch (SqliteException ex) when (ex.SqliteErrorCode == 19)
            {
                throw new BusinessException($"「{(storeName.Length > 0 ? $"{township} · {storeName}" : township)}」已经在档案里了，直接选它就行（如果停用了请去管理页启用）。");
            }
        }
    }

    /// <summary>修改乡镇门店档案（不改写任何历史单据快照，保障历史统计不漂移）。</summary>
    public void UpdatePartner(long id, string township, string storeName, string contact, string note, bool active)
    {
        (township, storeName, contact, note) = ValidatePartner(township, storeName, contact, note);
        lock (gate)
        {
            using var cn = Connect();
            _ = PartnerById(cn, null, id);
            try
            {
                Run(cn, null, """
                    UPDATE WholesalePartner SET Township=$t,StoreName=$s,Contact=$c,Note=$n,TownshipKey=$tk,StoreNameKey=$sk,Active=$a
                    WHERE Id=$id
                    """,
                    ("$t", township), ("$s", storeName), ("$c", contact), ("$n", note),
                    ("$tk", Rules.Identity(township)), ("$sk", Rules.Identity(storeName)),
                    ("$a", active ? 1 : 0), ("$id", id));
            }
            catch (SqliteException ex) when (ex.SqliteErrorCode == 19)
            {
                throw new BusinessException("已经有同乡镇、同门店名的档案了，请换个名字再保存。");
            }
        }
    }

    /// <summary>按乡镇与门店聚合有效批发单：既支持按时间看铺了哪些乡镇，也支持搜某款车反查批到了哪些乡镇。</summary>
    public IReadOnlyList<WholesaleTownshipSummary> SummarizeWholesaleByTownship(
        DateOnly start, DateOnly end, string search = "", ProductFilter? products = null, string? township = null)
    {
        var filter = new QueryFilter(start, end, Kind: DocumentKind.Sale, Channel: "批发", Search: search,
            Status: StatusFilter.Valid, Inventory: false, Products: products, Township: township);
        lock (gate)
        {
            using var cn = Connect();
            var w = QueryWhere(filter);
            var sql = $"""
                SELECT d.Id, d.BusinessDate, d.PartnerId, d.TownshipSnapshot, d.PartnerNameSnapshot, l.Type, l.Quantity
                FROM Document d
                JOIN DocumentLine l ON l.DocumentId = d.Id
                WHERE {w.Doc} AND {w.Line}
                """;
            using var cmd = Command(cn, null, sql, w.Args.ToArray());
            using var r = cmd.ExecuteReader();
            var rows = new List<(string DocId, DateOnly Date, long? PartnerId, string Township, string StoreName, ProductType Type, long Qty)>();
            while (r.Read())
            {
                var rawTownship = r.GetString(3).Trim();
                var displayTownship = rawTownship.Length == 0 ? UnknownTownshipLabel : rawTownship;
                var storeName = r.GetString(4).Trim();
                var type = Enum.TryParse<ProductType>(r.GetString(5), out var pt) ? pt : ProductType.Unknown;
                rows.Add((r.GetString(0), DateOnly.Parse(r.GetString(1)), r.IsDBNull(2) ? null : r.GetInt64(2), displayTownship, storeName, type, r.GetInt64(6)));
            }

            return rows
                .GroupBy(x => x.Township, StringComparer.CurrentCulture)
                .Select(tg =>
                {
                    var stores = tg
                        .GroupBy(x => (x.PartnerId, x.StoreName))
                        .Select(sg => new WholesaleStoreSummary(
                            sg.Key.PartnerId,
                            tg.Key,
                            sg.Key.StoreName,
                            sg.Select(x => x.DocId).Distinct().LongCount(),
                            sg.Where(x => x.Type == ProductType.Vehicle).Sum(x => x.Qty),
                            sg.Where(x => x.Type == ProductType.Battery).Sum(x => x.Qty),
                            sg.Where(x => x.Type == ProductType.Charger).Sum(x => x.Qty),
                            sg.Where(x => x.Type == ProductType.Accessory || x.Type == ProductType.Unknown).Sum(x => x.Qty),
                            sg.Sum(x => x.Qty),
                            sg.Max(x => x.Date)))
                        .OrderByDescending(s => s.TotalQuantity)
                        .ThenByDescending(s => s.DocumentCount)
                        .ThenBy(s => s.StoreDisplay, StringComparer.CurrentCulture)
                        .ToList();

                    return new WholesaleTownshipSummary(
                        tg.Key,
                        tg.Select(x => x.DocId).Distinct().LongCount(),
                        stores.Count,
                        tg.Where(x => x.Type == ProductType.Vehicle).Sum(x => x.Qty),
                        tg.Where(x => x.Type == ProductType.Battery).Sum(x => x.Qty),
                        tg.Where(x => x.Type == ProductType.Charger).Sum(x => x.Qty),
                        tg.Where(x => x.Type == ProductType.Accessory || x.Type == ProductType.Unknown).Sum(x => x.Qty),
                        tg.Sum(x => x.Qty),
                        tg.Max(x => x.Date),
                        stores);
                })
                .OrderByDescending(t => t.TotalQuantity)
                .ThenByDescending(t => t.DocumentCount)
                .ThenBy(t => t.Township, StringComparer.CurrentCulture)
                .ToList();
        }
    }

    /// <summary>列出指定时间段内没有有效批发单的在用乡镇门店，方便老板回访补货。</summary>
    public IReadOnlyList<WholesalePartner> ListDormantPartners(DateOnly start, DateOnly end)
    {
        if (start > end) throw new BusinessException("开始日期不能晚于结束日期。");
        lock (gate)
        {
            using var cn = Connect();
            using var cmd = Command(cn, null, $"""
                SELECT {PartnerColumns} FROM WholesalePartner p
                WHERE p.Active=1
                  AND NOT EXISTS(
                      SELECT 1 FROM Document d
                      WHERE d.PartnerId=p.Id
                        AND d.Kind='Sale'
                        AND d.Channel='批发'
                        AND d.Status='Valid'
                        AND d.BusinessDate>=$start AND d.BusinessDate<=$end
                  )
                ORDER BY p.LastUsed ASC, p.Township, p.StoreName, p.Id
                """, ("$start", Rules.DateText(start)), ("$end", Rules.DateText(end)));
            using var r = cmd.ExecuteReader();
            var list = new List<WholesalePartner>();
            while (r.Read()) list.Add(ReadPartner(r));
            return list;
        }
    }
}
