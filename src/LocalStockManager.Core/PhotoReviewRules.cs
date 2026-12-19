namespace LocalStockManager.Core;

/// <summary>拍照进货入库前的人工核对门禁输入行（纯数据，放 Core 便于单元测试）。</summary>
public sealed record PhotoReviewItem(
    long? ProductId,
    ProductType Type,
    string Name,
    string Spec,
    string Color,
    string QuantityText,
    bool FromRecognition,
    bool IsChecked,
    bool HasWarning);

public sealed record PhotoReviewValidation(bool Ok, int? FocusRowIndex, string Message);

/// <summary>送货单识别结果必须经人工核对后才能入账的纯校验规则。</summary>
public static class PhotoReviewRules
{
    public static PhotoReviewValidation Validate(IReadOnlyList<PhotoReviewItem> rows)
    {
        if (rows.Count == 0)
            return new(false, null, "还没有货品行，先识别或点“补一行”。");

        long totalQuantity = 0;
        int? firstUncheckedIndex = null;
        var uncheckedCount = 0;

        for (var i = 0; i < rows.Count; i++)
        {
            var row = rows[i];
            var lineNo = i + 1;
            var qtyText = row.QuantityText.Trim();
            if (!IntegerInput.TryParse(qtyText, 0, out var qty))
                return new(false, i, $"第 {lineNo} 行数量“{row.QuantityText}”不对，请填整数（没到货可以填 0）。");

            totalQuantity += qty;

            if (row.ProductId == null)
            {
                if (row.Type == ProductType.Unknown)
                    return new(false, i, $"第 {lineNo} 行还没选类型（成车/电池/充电器/配件），请先选好。");
                if (row.Name.Trim().Length == 0 && !(row.Type == ProductType.Accessory && row.Spec.Trim().Length > 0))
                    return new(false, i, $"第 {lineNo} 行还没填名称，请对照照片补上。");
                if (row.Type is ProductType.Battery or ProductType.Charger && row.Color.Trim().Length > 0)
                    return new(false, i, $"第 {lineNo} 行是电池或充电器，颜色请清空（请核对原单是否列错位）。");
            }

            if (row.FromRecognition && !row.IsChecked)
            {
                if (row.HasWarning)
                    return new(false, i, $"第 {lineNo} 行有识别提醒，请对照左边照片核对无误后，勾选「已核对」再入库。");
                firstUncheckedIndex ??= i;
                uncheckedCount++;
            }
        }

        if (uncheckedCount > 0)
            return new(false, firstUncheckedIndex,
                $"还有 {uncheckedCount} 行识别结果没勾选「已核对」。请对照照片逐行检查并勾选，核对无误后也可以点上方「全部标为已核对」。");

        if (totalQuantity == 0)
            return new(false, 0, "所有行的数量都是 0，没有需要入库的货品。请核对实发数量后再入库。");

        return new(true, null, "");
    }
}
