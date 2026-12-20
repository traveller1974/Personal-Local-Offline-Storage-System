namespace LocalStockManager.Core;

/// <summary>查单据页的纯展示文案：颜色占位、进/出标签、带符号数量、能不能作废。
/// 只管怎么显示，不改任何业务规则；放 Core 是为了能写单元测试。</summary>
public static class DocumentDisplay
{
    /// <summary>颜色没记录时显示淡灰横线（界面上配淡灰色），不写「未记录」免得像报错。
    /// 汇总查询里 SQL 用 COALESCE 把空颜色写成「未记录」，这里一并认掉。</summary>
    public static string ColorText(string? color) =>
        string.IsNullOrWhiteSpace(color) || color.Trim() == "未记录" ? "—" : color.Trim();

    public static bool HasColor(string? color) => ColorText(color) != "—";

    /// <summary>单据列表左侧的短标签：两个字，配彩色底。已作废的单据标签直接写「已作废」。</summary>
    public static string TagText(DocumentKind kind, RecordStatus status) =>
        status == RecordStatus.Voided ? "已作废" : kind switch
        {
            DocumentKind.Purchase => "进货",
            DocumentKind.Sale => "出货",
            DocumentKind.Transfer => "调拨",
            DocumentKind.Adjust => "盘点",
            DocumentKind.Opening => "期初",
            _ => "作废"
        };

    /// <summary>标签配色类别（界面按它上色）：进绿、出蓝、调拨紫、盘点黄、其余灰。</summary>
    public static string TagKind(DocumentKind kind, RecordStatus status) =>
        status == RecordStatus.Voided ? "Voided" : kind switch
        {
            DocumentKind.Purchase => "Purchase",
            DocumentKind.Sale => "Sale",
            DocumentKind.Transfer => "Transfer",
            DocumentKind.Adjust => "Adjust",
            _ => "Other"
        };

    /// <summary>数量列的带符号文字：进货 +50、出货 -1，一眼分清进出。
    /// 调拨只是搬位置、总数不变，写不带符号的数量；盘点/作废反向按库存净变化写符号。</summary>
    public static string QuantityText(DocumentKind kind, long totalQuantity, long netDelta) => kind switch
    {
        DocumentKind.Purchase or DocumentKind.Opening => $"+{totalQuantity}",
        DocumentKind.Sale => $"-{totalQuantity}",
        DocumentKind.Transfer => $"{totalQuantity}",
        _ => netDelta > 0 ? $"+{netDelta}" : $"{netDelta}"
    };

    /// <summary>数量配色类别：正数绿、负数蓝、调拨和零用普通色。</summary>
    public static string QuantitySign(DocumentKind kind, long totalQuantity, long netDelta)
    {
        var text = QuantityText(kind, totalQuantity, netDelta);
        return text.StartsWith('+') ? "Positive" : text.StartsWith('-') ? "Negative" : "Neutral";
    }

    /// <summary>右边汇总卡片的数量：进货 +50 辆、出货 -1 辆。</summary>
    public static string SummaryQuantityText(string kind, long quantity, string unit) =>
        kind == nameof(DocumentKind.Sale) ? $"-{quantity} {unit}" : $"+{quantity} {unit}";

    /// <summary>只有没作废的进货/出货单能作废；调拨、盘点、已作废的都不行，
    /// 界面据此把「作废选中单据」按钮变灰，点了没反应不如先变灰。</summary>
    public static bool CanVoid(DocumentKind kind, RecordStatus status) =>
        status == RecordStatus.Valid && kind is DocumentKind.Purchase or DocumentKind.Sale;

    private static readonly ProductType[] CategoryOrder =
        [ProductType.Vehicle, ProductType.Battery, ProductType.Charger, ProductType.Accessory, ProductType.Unknown];

    /// <summary>按四类汇总明细数量和单位，如：成车 48 辆 · 电池 30 组 · 充电器 53 个 · 附件 30 件。</summary>
    public static string FormatCategorySummary(IReadOnlyList<DocumentLine> lines)
    {
        if (lines.Count == 0) return "";
        var parts = new List<string>();
        foreach (var type in CategoryOrder)
        {
            var matched = lines.Where(l => l.Type == type && l.Quantity > 0).ToList();
            if (matched.Count == 0) continue;
            var label = type == ProductType.Unknown ? "其他" : Rules.TypeName(type);
            var unitGroups = matched.GroupBy(l => string.IsNullOrWhiteSpace(l.Unit) ? "件" : l.Unit).ToList();
            if (unitGroups.Count == 1)
                parts.Add($"{label} {unitGroups[0].Sum(l => l.Quantity)} {unitGroups[0].Key}");
            else
                parts.Add($"{label} {string.Join("+", unitGroups.Select(g => $"{g.Sum(l => l.Quantity)}{g.Key}"))}");
        }
        if (parts.Count == 0)
            return $"共 {lines.Count} 项";
        return string.Join(" · ", parts);
    }

    /// <summary>单据明细行标题：有俗名优先显示俗名，否则显示精简后的名称/规格。</summary>
    public static string FormatLineTitle(DocumentLine line, string? alias) =>
        !string.IsNullOrWhiteSpace(alias)
            ? alias.Trim()
            : ProductNameFormatter.CompactTitle(line.Type, line.Name, line.Spec, line.Color);

    /// <summary>多行单据在列表里展示的简洁预览，不铺成字墙。</summary>
    public static string FormatCompactPreview(IReadOnlyList<DocumentLine> lines, Func<long, string?> aliasLookup, int maxItems = 3)
    {
        if (lines.Count == 0) return "";
        var visible = lines.Take(Math.Max(1, maxItems))
            .Select(l => $"{FormatLineTitle(l, aliasLookup(l.ProductId))} ×{l.Quantity}");
        var suffix = lines.Count > maxItems ? " 等" : "";
        return $"共 {lines.Count} 项：{string.Join("、", visible)}{suffix}";
    }

    /// <summary>单据列表标签（区分批发与零售）：有效批发单显示「批发」，其他沿用原两字标签。</summary>
    public static string ListTagText(DocumentKind kind, string channel, RecordStatus status) =>
        status == RecordStatus.Valid && kind == DocumentKind.Sale && channel == "批发"
            ? "批发"
            : TagText(kind, status);

    /// <summary>单据列表标签配色类别：批发单用独立紫色/靛蓝系区分普通零售。</summary>
    public static string ListTagKind(DocumentKind kind, string channel, RecordStatus status) =>
        status == RecordStatus.Valid && kind == DocumentKind.Sale && channel == "批发"
            ? "Wholesale"
            : TagKind(kind, status);

    /// <summary>乡镇汇总卡片上的四类数量文案，只展示大于 0 的分类，避免一堆 0 干扰阅读。</summary>
    public static string FormatTownshipCategorySummary(long vehicles, long batteries, long chargers, long accessories, long total)
    {
        var parts = new List<string>();
        if (vehicles > 0) parts.Add($"成车 {vehicles} 辆");
        if (batteries > 0) parts.Add($"电池 {batteries} 组");
        if (chargers > 0) parts.Add($"充电器 {chargers} 个");
        if (accessories > 0) parts.Add($"配件 {accessories} 件");
        return parts.Count > 0 ? string.Join(" · ", parts) : $"共 {total} 件";
    }

    /// <summary>生成可直接发给乡镇门店老板或远仓库配货用的微信发货清单纯文本。</summary>
    public static string FormatWholesaleWeChatText(DocumentRecord doc, Func<long, string?>? aliasLookup = null)
    {
        var lines = new List<string>();
        var target = doc.PartnerDisplay.Length > 0 ? doc.PartnerDisplay : "未写乡镇";
        lines.Add($"【批发发货清单】{target}");
        lines.Add($"日期：{doc.BusinessDate:yyyy-MM-dd}  单号：{doc.Number}");
        if (doc.Lines.Count > 0)
            lines.Add($"合计：{FormatCategorySummary(doc.Lines)}（共 {doc.Lines.Count} 项）");
        if (doc.Status == RecordStatus.Voided)
            lines.Add("（提示：这张单已经作废，库存已恢复）");
        lines.Add("----------------");
        for (var i = 0; i < doc.Lines.Count; i++)
        {
            var l = doc.Lines[i];
            var title = FormatLineTitle(l, aliasLookup?.Invoke(l.ProductId));
            var color = HasColor(l.Color) ? $" [{ColorText(l.Color)}]" : "";
            var unit = string.IsNullOrWhiteSpace(l.Unit) ? "件" : l.Unit;
            lines.Add($"{i + 1}. {title}{color} × {l.Quantity} {unit}");
        }
        if (doc.Reason.Length > 0)
        {
            lines.Add("----------------");
            lines.Add($"备注：{doc.Reason}");
        }
        return string.Join(Environment.NewLine, lines);
    }
}
