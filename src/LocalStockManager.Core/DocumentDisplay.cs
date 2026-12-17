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
}
