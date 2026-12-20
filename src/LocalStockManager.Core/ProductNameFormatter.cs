using System.Text.RegularExpressions;

namespace LocalStockManager.Core;

/// <summary>货品显示名称、厂家摘要与俗名草稿生成（纯函数，无副作用）。</summary>
public static partial class ProductNameFormatter
{
    public const int MaxAliasLength = 80;
    private const int MaxSuggestedLength = 40;

    [GeneratedRegex(@"\s+")]
    private static partial Regex MultiWhitespaceRegex();

    [GeneratedRegex(@"(\d+)\s*[×xX*]\s*12\s*[vV]")]
    private static partial Regex BatterySeriesRegex();

    [GeneratedRegex(@"(\d+)\s*[vV]\s*(?:(\d+)\s*[aA][hH]?)?")]
    private static partial Regex VoltageAmpRegex();

    [GeneratedRegex(@"(\d+)\s*[aA][hH]?")]
    private static partial Regex AmpHourRegex();

    [GeneratedRegex(@"\s+[a-zA-Z]{2,6}$")]
    private static partial Regex TrailingCodeRegex();

    [GeneratedRegex(@"路行\s+M")]
    private static partial Regex LuxingSpaceRegex();

    /// <summary>折叠换行符与连续空白为单个空格，并去掉首尾空格。</summary>
    public static string CleanSingleLine(string? text)
    {
        if (string.IsNullOrWhiteSpace(text)) return "";
        return MultiWhitespaceRegex().Replace(text, " ").Trim();
    }

    /// <summary>从颜色串提取主要颜色词（如 "合金亮红/陶爱黑/智橙标准版 v1.0" → "合金亮红"）。</summary>
    public static string PrimaryColor(string? color)
    {
        var cleaned = CleanSingleLine(color);
        if (cleaned.Length == 0 || cleaned == "未记录") return "";
        foreach (var part in cleaned.Split('/', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries))
        {
            var trimmed = TrailingCodeRegex().Replace(part, "").Trim();
            if (trimmed.Length > 0) return trimmed;
        }
        return TrailingCodeRegex().Replace(cleaned, "").Trim();
    }

    /// <summary>判断文本中是否已经包含该颜色信息，避免重复拼接（如 "合金亮红 cmw 合金亮红 cmw"）。</summary>
    public static bool ColorAlreadyInText(string text, string? color)
    {
        var haystack = CleanSingleLine(text);
        var needle = CleanSingleLine(color);
        if (haystack.Length == 0 || needle.Length == 0 || needle == "未记录") return false;
        if (haystack.Contains(needle, StringComparison.OrdinalIgnoreCase)) return true;
        var primary = PrimaryColor(needle);
        return primary.Length >= 2 && haystack.Contains(primary, StringComparison.OrdinalIgnoreCase);
    }

    /// <summary>判断名称是否是厂家单据上的泛称（附件/配件/空）。</summary>
    public static bool IsGenericAccessoryName(string? name)
    {
        var cleaned = CleanSingleLine(name);
        return cleaned.Length == 0 || cleaned is "附件" or "配件" or "选配组件";
    }

    /// <summary>根据厂家原始字段自动生成简记俗名草稿，方便人工随手微调。</summary>
    public static string SuggestAlias(ProductType type, string name, string spec, string? color)
    {
        var cleanName = CleanSingleLine(name);
        var cleanSpec = CleanSingleLine(spec);
        var cleanColor = PrimaryColor(color);

        var result = type switch
        {
            ProductType.Battery => SuggestBatteryAlias(cleanName, cleanSpec),
            ProductType.Charger => SuggestChargerAlias(cleanName, cleanSpec),
            ProductType.Vehicle => JoinParts(cleanName, cleanColor),
            ProductType.Accessory => SuggestAccessoryAlias(cleanName, cleanSpec, cleanColor),
            _ => JoinParts(cleanName, cleanColor)
        };

        if (result.Length == 0)
            result = JoinParts(cleanName, FirstSegment(cleanSpec), cleanColor);

        return result.Length > MaxSuggestedLength ? result[..MaxSuggestedLength].Trim() : result;
    }

    /// <summary>无俗名时在主表/单据第一行展示的精简标题。</summary>
    public static string CompactTitle(ProductType type, string name, string spec, string? color)
    {
        var cleanName = CleanSingleLine(name);
        var cleanSpec = CleanSingleLine(spec);
        var cleanColor = PrimaryColor(color);

        if (type == ProductType.Accessory && IsGenericAccessoryName(cleanName) && cleanSpec.Length > 0)
            return SuggestAccessoryAlias(cleanName, cleanSpec, cleanColor);

        if (type is ProductType.Battery or ProductType.Charger)
        {
            var suggested = SuggestAlias(type, cleanName, cleanSpec, color);
            if (suggested.Length > 0) return suggested;
        }

        if (cleanName.Length > 0)
            return ColorAlreadyInText(cleanName, cleanColor) ? cleanName : JoinParts(cleanName, cleanColor);

        return FirstSegment(cleanSpec);
    }

    /// <summary>单行紧凑展示厂家原单信息（用 " · " 连接，自动清洗换行与重复颜色）。</summary>
    public static string FactorySummary(string name, string spec, string? color, string? materialCode, bool includeName = true)
    {
        var cleanName = CleanSingleLine(name);
        var cleanSpec = CleanSingleLine(spec);
        var cleanColor = CleanSingleLine(color);
        if (cleanColor == "未记录") cleanColor = "";
        var cleanCode = CleanSingleLine(materialCode);

        var parts = new List<string>(4);
        if (includeName && cleanName.Length > 0) parts.Add(cleanName);
        if (cleanSpec.Length > 0) parts.Add(cleanSpec);
        if (cleanColor.Length > 0 && !ColorAlreadyInText(cleanSpec, cleanColor) && !(includeName && ColorAlreadyInText(cleanName, cleanColor)))
            parts.Add(cleanColor);
        if (cleanCode.Length > 0) parts.Add(cleanCode);
        return string.Join(" · ", parts);
    }

    private static string SuggestBatteryAlias(string cleanName, string cleanSpec)
    {
        var kind = cleanSpec.Contains("锂") || cleanName.Contains("锂") ? "锂电池" : "铅酸电池";
        var series = BatterySeriesRegex().Match(cleanSpec);
        if (series.Success && int.TryParse(series.Groups[1].Value, out var count) && count is > 0 and <= 20)
        {
            var totalVolt = count * 12;
            var ahMatch = AmpHourRegex().Match(cleanSpec[series.Index..]);
            var ah = ahMatch.Success ? ahMatch.Groups[1].Value + "A" : "";
            return $"{totalVolt}V{ah} {kind}";
        }

        var va = VoltageAmpRegex().Match(cleanSpec);
        if (va.Success)
        {
            var volt = va.Groups[1].Value + "V";
            var amp = va.Groups[2].Success ? va.Groups[2].Value + "A" : "";
            return $"{volt}{amp} {kind}";
        }

        return JoinParts(cleanName, FirstSegment(cleanSpec));
    }

    private static string SuggestChargerAlias(string cleanName, string cleanSpec)
    {
        var va = VoltageAmpRegex().Match(cleanSpec);
        if (va.Success)
        {
            var volt = va.Groups[1].Value + "V";
            var amp = va.Groups[2].Success ? va.Groups[2].Value + "A" : "";
            return $"{volt}{amp} 充电器";
        }
        return JoinParts(FirstSegment(cleanSpec), cleanName.Length > 0 ? cleanName : "充电器");
    }

    private static string SuggestAccessoryAlias(string cleanName, string cleanSpec, string cleanColor)
    {
        if (!IsGenericAccessoryName(cleanName))
            return ColorAlreadyInText(cleanName, cleanColor) ? cleanName : JoinParts(cleanName, cleanColor);

        if (cleanSpec.Length == 0)
            return cleanName.Length > 0 ? cleanName : "配件";

        var segments = cleanSpec
            .Split('/', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries)
            .Select(seg =>
            {
                var s = seg.Replace("选配组件", "", StringComparison.Ordinal).Trim();
                s = s.Replace("无锡", "", StringComparison.Ordinal).Trim();
                s = TrailingCodeRegex().Replace(s, "").Trim();
                s = LuxingSpaceRegex().Replace(s, "路行M");
                return CleanSingleLine(s);
            })
            .Where(s => s.Length > 0)
            .ToList();

        var joined = string.Join(" ", segments);
        if (joined.Length == 0) joined = cleanSpec;
        if (cleanColor.Length > 0 && !ColorAlreadyInText(joined, cleanColor))
            joined = JoinParts(joined, cleanColor);
        return joined;
    }

    private static string FirstSegment(string cleanSpec)
    {
        if (cleanSpec.Length == 0) return "";
        var idx = cleanSpec.IndexOf('/');
        return idx > 0 ? cleanSpec[..idx].Trim() : cleanSpec;
    }

    private static string JoinParts(params string[] parts) =>
        string.Join(" ", parts.Where(p => !string.IsNullOrWhiteSpace(p)).Select(p => p.Trim()));
}
