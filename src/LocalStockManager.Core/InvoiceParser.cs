using System.Globalization;
using System.Text.RegularExpressions;

namespace LocalStockManager.Core;

public static class IntegerInput
{
    public static bool TryParse(string? text, long minimum, out long value)
    {
        value = 0;
        return !string.IsNullOrEmpty(text) && text.All(c => c is >= '0' and <= '9')
            && long.TryParse(text, NumberStyles.None, CultureInfo.InvariantCulture, out value)
            && value >= minimum && value <= Rules.MaxQuantity;
    }
}

public sealed record OcrBlock(string Text, double Confidence, double[][] Box)
{
    public double X => Box.Average(p => p[0]);
    public double Y => Box.Average(p => p[1]);
    public double Height => Math.Max(1, Box.Max(p => p[1]) - Box.Min(p => p[1]));
}
public sealed record OcrResponse(string RequestId, bool Success, int ImageWidth, int ImageHeight,
    IReadOnlyList<OcrBlock>? Blocks, string? ErrorCode = null, string? Message = null);
public sealed record QuantityColumn(string Id, string Label, double X);
public sealed record InvoiceRow(string Name, string Spec, string RawQuantity, double Confidence, double[][] Box, string Warning,
    string Color = "", string MaterialCode = "", string Shortage = "");
public sealed record InvoiceParseResult(IReadOnlyList<QuantityColumn> QuantityColumns, IReadOnlyList<InvoiceRow> Rows, bool NeedsColumn, string Message);

/// <summary>Position based table extraction. Quantity is never inferred from price or amount.</summary>
public static class InvoiceParser
{
    private static readonly HashSet<string> Names = ["品名", "物料名称", "商品名称", "货品名称", "产品名称", "名称"];
    private static readonly HashSet<string> Specs = ["规格", "型号", "规格型号", "规格/型号", "规格（型号）"];
    private static readonly HashSet<string> Quantities = ["实发", "实发数量", "数量", "实收数量", "实收", "送货数量"];
    private static readonly HashSet<string> Others = ["序号", "编号", "颜色", "计划", "欠发", "标识", "单位", "单价", "金额", "含税单价", "备注", "合计金额"];
    private static string Header(string text) => Rules.Clean(text).Replace(" ", "").Replace("\n", "").Trim(':', '：');

    public static InvoiceParseResult Parse(OcrResponse response, string? quantityColumnId = null)
    {
        var blocks = (response.Blocks ?? []).Where(b => b.Box.Length == 4 && b.Box.All(p => p.Length == 2)
            && !string.IsNullOrWhiteSpace(b.Text)).OrderBy(b => b.Y).ToList();
        var name = blocks.FirstOrDefault(b => Names.Contains(Header(b.Text)));
        if (name is null) return new([], [], false, "没有找到品名表头，请手动录入，或裁剪至表格后重试。");
        var header = blocks.Where(b => Math.Abs(b.Y - name.Y) <= Math.Max(name.Height, b.Height) * 0.85
            && (Names.Contains(Header(b.Text)) || Specs.Contains(Header(b.Text)) || Quantities.Contains(Header(b.Text)) || Others.Contains(Header(b.Text))))
            .OrderBy(b => b.X).ToList();
        var quantities = header.Where(b => Quantities.Contains(Header(b.Text)))
            .Select((b, i) => new QuantityColumn(i.ToString(CultureInfo.InvariantCulture), b.Text + $"（第{i + 1}列）", b.X)).ToList();
        if (quantities.Count == 0) return new([], [], false, "没有找到数量表头；单价和金额不会用于入库数量。请手动录入或更换照片。");
        var selected = quantities.Count == 1 ? quantities[0] : quantities.FirstOrDefault(c => c.Id == quantityColumnId);
        if (selected is null) return new(quantities, [], true, "存在多个数量列，请明确选择本次采用的数量列。");
        var nameIndex = header.IndexOf(name);
        var specIndex = header.FindIndex(b => Specs.Contains(Header(b.Text)));
        var colorIndex = header.FindIndex(b => Header(b.Text) == "颜色");
        var plannedIndex = header.FindIndex(b => Header(b.Text) is "计划" or "计划数量");
        var shortageIndex = header.FindIndex(b => Header(b.Text) is "欠发" or "欠发数量");
        var quantityIndex = header.FindIndex(b => b.X == selected.X && Quantities.Contains(Header(b.Text)));
        int Column(OcrBlock block)
        {
            for (var i = 0; i < header.Count - 1; i++) if (block.X < (header[i].X + header[i + 1].X) / 2) return i;
            return header.Count - 1;
        }
        var rowGroups = new List<List<OcrBlock>>();
        foreach (var block in blocks.Where(b => b.Y > name.Y + name.Height * 0.9))
        {
            var group = rowGroups.LastOrDefault();
            if (group is null || Math.Abs(group.Average(b => b.Y) - block.Y) > Math.Max(block.Height, group.Average(b => b.Height)) * 0.75)
                rowGroups.Add([block]);
            else group.Add(block);
        }
        var rows = new List<InvoiceRow>();
        foreach (var group in rowGroups)
        {
            string Cell(int index) => index < 0 ? "" : string.Join(" ", group.Where(b => Column(b) == index).OrderBy(b => b.X).Select(b => b.Text)).Trim();
            var n = Cell(nameIndex); var s = Cell(specIndex); var raw = Cell(quantityIndex);
            var color = Cell(colorIndex); var planned = Cell(plannedIndex); var shortage = Cell(shortageIndex);
            var joined = string.Concat(group.OrderBy(b => b.X).Select(b => Header(b.Text)));
            // 分组合计行（成车/电池/充电器/配件合计）的标签常落在规格或颜色列，只跳过这一行，后面分区还要继续读。
            if (joined.Contains("合计") || joined.Contains("总计") || joined.Contains("小计")) continue;
            if (new[] { "整单备注", "订单备注", "物流备注", "收货人", "送货人", "签名", "提货人", "审核人", "制单人", "大写" }
                .Any(t => joined.StartsWith(t, StringComparison.Ordinal))) break;
            if (Names.Contains(Header(n))) continue;
            if (string.IsNullOrWhiteSpace(n) && string.IsNullOrWhiteSpace(raw)) continue;
            var materialCode = "";
            var nameWithCode = Regex.Match(n.Replace(" ", ""), @"^(?<name>.+)[（(](?<code>[0-9]{5,})[）)]$");
            if (nameWithCode.Success) { n = nameWithCode.Groups["name"].Value; materialCode = nameWithCode.Groups["code"].Value; }
            var relevant = group.Where(b => Column(b) == nameIndex || Column(b) == specIndex || Column(b) == colorIndex || Column(b) == quantityIndex).ToList();
            var confidence = relevant.Count == 0 ? 0 : relevant.Min(b => b.Confidence);
            var warnings = new List<string>();
            if (string.IsNullOrWhiteSpace(n)) warnings.Add("缺少货品名称");
            if (!IntegerInput.TryParse(raw, 0, out var actual)) warnings.Add("数量缺失或不是有效整数");
            else if (actual == 0) warnings.Add("实发为0，这行本次没有到货，确认时不要入库");
            if (IntegerInput.TryParse(shortage, 1, out var shortCount))
                warnings.Add($"欠发{shortCount}，只作备注，没有算进进货数量");
            if (IntegerInput.TryParse(planned, 0, out var plannedCount) && IntegerInput.TryParse(raw, 0, out var actualCount)
                && IntegerInput.TryParse(shortage, 0, out var shortageCount) && plannedCount != actualCount + shortageCount)
                warnings.Add("计划、实发、欠发对不上，请对照照片检查");
            if (confidence < 0.90) warnings.Add("识别置信度低，请对照照片");
            var x0 = group.Min(b => b.Box.Min(p => p[0])); var x1 = group.Max(b => b.Box.Max(p => p[0]));
            var y0 = group.Min(b => b.Box.Min(p => p[1])); var y1 = group.Max(b => b.Box.Max(p => p[1]));
            rows.Add(new(n, s, raw, confidence, [[x0,y0],[x1,y0],[x1,y1],[x0,y1]], string.Join("；", warnings), color, materialCode, shortage));
        }
        var message = rows.Count == 0 ? "没有提取到货品明细，请对照照片手动录入。" : "请逐行确认名称、规格和数量；勾选已核对后才可加入进货清单。";
        if (blocks.Any(b => b.Text.Contains("补发", StringComparison.Ordinal)))
            message += "照片备注里有「补发」说明，补发数量没有自动加进进货，请对照备注和欠发核对。";
        return new(quantities, rows, false, message);
    }
}
