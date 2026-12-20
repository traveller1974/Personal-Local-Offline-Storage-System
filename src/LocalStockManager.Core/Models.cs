using System.Globalization;
using System.Text;

namespace LocalStockManager.Core;

public sealed class BusinessException(string message) : Exception(message);
public interface IClock { DateTimeOffset Now { get; } DateOnly Today { get; } }
public sealed class SystemClock : IClock
{
    public DateTimeOffset Now => DateTimeOffset.Now;
    public DateOnly Today => DateOnly.FromDateTime(DateTime.Now);
}

public enum DocumentKind { Opening, Purchase, Sale, Transfer, Void, Adjust }
public enum RecordStatus { Valid, Voided }
public enum StatusFilter { Valid, Voided, All }
public enum DatePreset { Today, Yesterday, Last7Days, PreviousMonth, Last3Months, Last6Months, PreviousYear, Custom, Last30Days, CurrentYear, Last12Months }
public enum ProductType { Unknown, Vehicle, Battery, Charger, Accessory }

public sealed record Product(long Id, string Name, string Spec, string Unit, bool Active, long Warehouse, long Store,
    ProductType Type = ProductType.Unknown, string? Color = null, string? MaterialCode = null, bool Complete = false,
    string Note = "", string? PhotoPath = null, long MissingCount = 0, string MissingNote = "", string FitModels = "",
    string Location = "", string Alias = "")
{
    public long Total => Warehouse + Store;
    // 缺件只作参考标记：不扣可卖数、不拦截出货。负库存仅配件/未录全货品警告放行（取舍见规格冻结第7节）。
    public bool AllowNegative => Type == ProductType.Accessory; // 期初未录的成车仍硬拦，避免旧账被卖穿；配件先卖后补只警告
    public bool IsLowStock(long threshold = Rules.LowStockThreshold) => Total <= threshold;
    public string TypeText => Rules.TypeName(Type);
    public string ColorText => Color ?? "未记录";
    public bool HasAlias => !string.IsNullOrWhiteSpace(Alias);
    public string ShortTitle => HasAlias ? Alias.Trim() : ProductNameFormatter.CompactTitle(Type, Name, Spec, Color);
    public string FactorySummary => ProductNameFormatter.FactorySummary(Name, Spec, Color, MaterialCode, includeName: HasAlias);
    public string Display
    {
        get
        {
            if (HasAlias)
            {
                var detail = ProductNameFormatter.FactorySummary(Name, "", Color, MaterialCode, includeName: true);
                return detail.Length > 0 ? $"{Alias.Trim()}（{detail}）" : Alias.Trim();
            }
            var parts = ProductNameFormatter.FactorySummary(Name, Spec, Color, MaterialCode, includeName: true);
            return $"{TypeText} {parts}（{Unit}）";
        }
    }
}

public sealed record ProductLastMovement(DateOnly Date, long Quantity, string Unit);

public sealed record ProductRecentActivity(ProductLastMovement? LastPurchase, ProductLastMovement? LastSale)
{
    public string FormatHumanText(DateOnly today, string fallbackUnit = "件")
    {
        var purchase = FormatPart(LastPurchase, today, fallbackUnit, "上次进货", "进了", "还没记过进货");
        var sale = FormatPart(LastSale, today, fallbackUnit, "最近卖出", "卖了", "还没记过卖出");
        return $"{purchase}；{sale}。";
    }

    private static string FormatPart(ProductLastMovement? move, DateOnly today, string fallbackUnit, string prefix, string verb, string emptyText)
    {
        if (move == null) return emptyText;
        var unit = string.IsNullOrWhiteSpace(move.Unit) ? fallbackUnit : move.Unit;
        var (dateText, isRelative) = FormatDate(move.Date, today);
        return isRelative
            ? $"{prefix}是{dateText}，{verb} {move.Quantity} {unit}"
            : $"{prefix} {dateText}，{verb} {move.Quantity} {unit}";
    }

    private static (string Text, bool IsRelative) FormatDate(DateOnly date, DateOnly today)
    {
        if (date == today) return ("今天", true);
        if (date == today.AddDays(-1)) return ("昨天", true);
        if (date == today.AddDays(-2)) return ("前天", true);
        return date.Year == today.Year
            ? ($"{date.Month} 月 {date.Day} 日", false)
            : ($"{date.Year} 年 {date.Month} 月 {date.Day} 日", false);
    }
}
public sealed record LineInput(long ProductId, long Quantity, int PhotoOrder = 0, string OriginalOrder = "", string Marker = "", string RawUnit = "", string RawName = "", string ReviewNote = "");
public sealed record StockImpact(Product Product, long WarehouseDelta, long StoreDelta)
{
    public long WarehouseAfter => Product.Warehouse + WarehouseDelta;
    public long StoreAfter => Product.Store + StoreDelta;
}
public sealed record DocumentLine(long ProductId, string Name, string Spec, string Unit, long Quantity, long WarehouseDelta, long StoreDelta,
    int LineOrder = 0, int PhotoOrder = 0, string OriginalOrder = "", ProductType Type = ProductType.Unknown,
    string? Color = null, string? MaterialCode = null, string Marker = "", string RawUnit = "", string RawName = "", string ReviewNote = "")
{ public string TypeText=>Type==ProductType.Unknown?"未记录":Rules.TypeName(Type);public string ColorText=>Color??"未记录"; }
public sealed record WholesalePartner(long Id, string Township, string StoreName, string Contact = "", string Note = "", bool Active = true, string LastUsed = "")
{
    public string Display => string.IsNullOrWhiteSpace(StoreName) ? Township : $"{Township} · {StoreName}";
}
public sealed record WholesaleStoreSummary(long? PartnerId, string Township, string StoreName, long DocumentCount,
    long VehicleCount, long BatteryCount, long ChargerCount, long AccessoryCount, long TotalQuantity, DateOnly LastDate)
{
    public string StoreDisplay => string.IsNullOrWhiteSpace(StoreName) ? "未记门店名" : StoreName;
}
public sealed record WholesaleTownshipSummary(string Township, long DocumentCount, long StoreCount,
    long VehicleCount, long BatteryCount, long ChargerCount, long AccessoryCount, long TotalQuantity, DateOnly LastDate,
    IReadOnlyList<WholesaleStoreSummary> Stores);
public sealed record DocumentRecord(string Id, string Number, DocumentKind Kind, string Channel, RecordStatus Status,
    DateOnly BusinessDate, string OccurredAt, string? OriginalId, string? VoidId, string? VoidAt, string Reason,
    IReadOnlyList<DocumentLine> Lines, IReadOnlyList<string> Attachments,
    long? PartnerId = null, string TownshipSnapshot = "", string PartnerNameSnapshot = "")
{
    public string PartnerDisplay => string.IsNullOrWhiteSpace(TownshipSnapshot)
        ? ""
        : string.IsNullOrWhiteSpace(PartnerNameSnapshot) ? TownshipSnapshot : $"{TownshipSnapshot} · {PartnerNameSnapshot}";
}
public sealed record QueryFilter(DateOnly Start, DateOnly End, DocumentKind? Kind = null, string? Channel = null,
    string Search = "", StatusFilter Status = StatusFilter.Valid, bool Inventory = false, ProductFilter? Products = null,
    string? Township = null, long? PartnerId = null);
public sealed record ProductFilter(IReadOnlyList<ProductType>? Types = null, IReadOnlyList<string>? Names = null,
    IReadOnlyList<string>? Specs = null, IReadOnlyList<string>? Colors = null, string Code = "", bool MissingColor = false);
public sealed record PageResult<T>(IReadOnlyList<T> Items, long Count);
public sealed record SummaryRow(string Name, string Spec, string Color, ProductType Type, string Unit, long Warehouse, long Store,
    long Quantity = 0, string Kind = "", string Channel = "") { public long Total => Warehouse + Store;public string TypeText=>Rules.TypeName(Type); }
public sealed record GroupFields(bool Name = true, bool Spec = true, bool Color = true);
public sealed record MaintenanceResult(DateOnly Cutoff, int DeletedDocuments, int DeletedPhotos);

public static class Rules
{
    /// <summary>快没货阈值：仓库+店面一共剩这么多或更少，就提醒补货。</summary>
    public const long LowStockThreshold = 5;
    public static string TypeName(ProductType type) => type switch { ProductType.Vehicle=>"成车", ProductType.Battery=>"电池", ProductType.Charger=>"充电器", ProductType.Accessory=>"附件", _=>"待补全" };
    public static string Unit(ProductType type) => type switch { ProductType.Vehicle=>"辆", ProductType.Battery=>"组", ProductType.Charger=>"个", ProductType.Accessory=>"件", _=>throw new BusinessException("请选择四类货物类型。") };
    public const long MaxQuantity = int.MaxValue;
    public static string Identity(string value) => value.Normalize(NormalizationForm.FormKC).Trim().ToUpperInvariant();
    public static string ExactIdentity(string value) => value.Normalize(NormalizationForm.FormC).Trim();
    public static string Clean(string value) => value.Normalize(NormalizationForm.FormKC).Trim();
    public static void Quantity(long value, bool zeroAllowed = false)
    {
        if (value < (zeroAllowed ? 0 : 1) || value > MaxQuantity) throw new BusinessException(zeroAllowed ? "数量必须是0到2147483647之间的整数。" : "数量必须是1到2147483647之间的整数。");
    }
    public static void Balance(long warehouse, long store)
    {
        if (warehouse < 0 || store < 0) throw new BusinessException("仓库或店面库存不足，操作未记账。请先调整库存分布或核对单据。");
        if (warehouse > MaxQuantity || store > MaxQuantity || warehouse + store > MaxQuantity) throw new BusinessException("库存合计超过允许上限，操作未记账。");
    }
    public static void BalanceFor(Product product, long warehouse, long store)
    {
        if (warehouse > MaxQuantity || store > MaxQuantity || warehouse + store > MaxQuantity) throw new BusinessException("库存合计超过允许上限，操作未记账。");
        if (!product.AllowNegative && (warehouse < 0 || store < 0)) throw new BusinessException("仓库或店面库存不足，操作未记账。请先调整库存分布或核对单据。");
    }
    public static (DateOnly Start, DateOnly End) Dates(DatePreset preset, DateOnly today) => preset switch
    {
        DatePreset.Today => (today, today), DatePreset.Yesterday => (today.AddDays(-1), today.AddDays(-1)),
        DatePreset.Last7Days => (today.AddDays(-6), today),
        DatePreset.PreviousMonth => (new DateOnly(today.Year, today.Month, 1).AddMonths(-1), new DateOnly(today.Year, today.Month, 1).AddDays(-1)),
        DatePreset.Last3Months => (today.AddMonths(-3), today), DatePreset.Last6Months => (today.AddMonths(-6), today),
        DatePreset.PreviousYear => (new DateOnly(today.Year - 1, 1, 1), new DateOnly(today.Year - 1, 12, 31)),
        DatePreset.CurrentYear => (new DateOnly(today.Year, 1, 1), today),
        DatePreset.Last12Months => (today.AddMonths(-12), today),
        DatePreset.Last30Days => (today.AddDays(-29), today),
        _ => (today, today)
    };
    public static string KindName(DocumentKind kind) => kind switch { DocumentKind.Opening => "期初", DocumentKind.Purchase => "进货", DocumentKind.Sale => "出货", DocumentKind.Transfer => "调拨", DocumentKind.Adjust => "盘点调整", _ => "作废反向" };
    public static string DateText(DateOnly date) => date.ToString("yyyy-MM-dd", CultureInfo.InvariantCulture);
}
