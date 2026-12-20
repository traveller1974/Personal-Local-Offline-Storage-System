using LocalStockManager.Core;
using Xunit;

namespace LocalStockManager.Tests;

/// <summary>查单据页展示文案与日期按钮范围：纯展示逻辑，不碰账。</summary>
public sealed class DocumentDisplayTests
{
    [Fact]
    public void 近30天从29天前算到今天含今天共30天()
    {
        var today = new DateOnly(2026, 12, 17);
        var (start, end) = Rules.Dates(DatePreset.Last30Days, today);
        Assert.Equal(new DateOnly(2026, 11, 18), start);
        Assert.Equal(today, end);
        Assert.Equal(30, end.DayNumber - start.DayNumber + 1);
    }

    [Fact]
    public void 近30天跨年也对()
    {
        var (start, end) = Rules.Dates(DatePreset.Last30Days, new DateOnly(2027, 1, 10));
        Assert.Equal(new DateOnly(2026, 12, 12), start);
        Assert.Equal(new DateOnly(2027, 1, 10), end);
    }

    [Fact]
    public void 今年与上一年和过去12个月日期范围正确()
    {
        var dec2026 = new DateOnly(2026, 12, 20);
        Assert.Equal((new DateOnly(2026, 1, 1), dec2026), Rules.Dates(DatePreset.CurrentYear, dec2026));
        Assert.Equal((new DateOnly(2025, 1, 1), new DateOnly(2025, 12, 31)), Rules.Dates(DatePreset.PreviousYear, dec2026));
        Assert.Equal((new DateOnly(2025, 12, 20), dec2026), Rules.Dates(DatePreset.Last12Months, dec2026));

        var feb2027 = new DateOnly(2027, 2, 10);
        Assert.Equal((new DateOnly(2027, 1, 1), feb2027), Rules.Dates(DatePreset.CurrentYear, feb2027));
        Assert.Equal((new DateOnly(2026, 1, 1), new DateOnly(2026, 12, 31)), Rules.Dates(DatePreset.PreviousYear, feb2027));
        Assert.Equal((new DateOnly(2026, 2, 10), feb2027), Rules.Dates(DatePreset.Last12Months, feb2027));
    }

    [Theory]
    [InlineData(null)]
    [InlineData("")]
    [InlineData("  ")]
    [InlineData("未记录")]
    public void 颜色没记录显示横线不写未记录(string? color)
    {
        Assert.Equal("—", DocumentDisplay.ColorText(color));
        Assert.False(DocumentDisplay.HasColor(color));
    }

    [Fact]
    public void 颜色有记录原样显示并去空格()
    {
        Assert.Equal("红色", DocumentDisplay.ColorText(" 红色 "));
        Assert.True(DocumentDisplay.HasColor("红色"));
    }

    [Theory]
    [InlineData(DocumentKind.Purchase, RecordStatus.Valid, true)]
    [InlineData(DocumentKind.Sale, RecordStatus.Valid, true)]
    [InlineData(DocumentKind.Purchase, RecordStatus.Voided, false)]
    [InlineData(DocumentKind.Sale, RecordStatus.Voided, false)]
    [InlineData(DocumentKind.Transfer, RecordStatus.Valid, false)]
    [InlineData(DocumentKind.Adjust, RecordStatus.Valid, false)]
    [InlineData(DocumentKind.Opening, RecordStatus.Valid, false)]
    [InlineData(DocumentKind.Void, RecordStatus.Valid, false)]
    public void 只有没作废的进货出货能作废(DocumentKind kind, RecordStatus status, bool expected) =>
        Assert.Equal(expected, DocumentDisplay.CanVoid(kind, status));

    [Theory]
    [InlineData(DocumentKind.Purchase, 50, 50, "+50", "Positive")]
    [InlineData(DocumentKind.Sale, 1, -1, "-1", "Negative")]
    [InlineData(DocumentKind.Transfer, 5, 0, "5", "Neutral")]
    [InlineData(DocumentKind.Adjust, 3, 2, "+2", "Positive")]
    [InlineData(DocumentKind.Adjust, 3, -3, "-3", "Negative")]
    [InlineData(DocumentKind.Adjust, 3, 0, "0", "Neutral")]
    [InlineData(DocumentKind.Opening, 10, 10, "+10", "Positive")]
    public void 数量列带符号分清进出(DocumentKind kind, long quantity, long netDelta, string text, string sign)
    {
        Assert.Equal(text, DocumentDisplay.QuantityText(kind, quantity, netDelta));
        Assert.Equal(sign, DocumentDisplay.QuantitySign(kind, quantity, netDelta));
    }

    [Theory]
    [InlineData(DocumentKind.Purchase, RecordStatus.Valid, "进货", "Purchase")]
    [InlineData(DocumentKind.Sale, RecordStatus.Valid, "出货", "Sale")]
    [InlineData(DocumentKind.Transfer, RecordStatus.Valid, "调拨", "Transfer")]
    [InlineData(DocumentKind.Adjust, RecordStatus.Valid, "盘点", "Adjust")]
    [InlineData(DocumentKind.Purchase, RecordStatus.Voided, "已作废", "Voided")]
    public void 单据标签大白话两个字(DocumentKind kind, RecordStatus status, string tag, string tagKind)
    {
        Assert.Equal(tag, DocumentDisplay.TagText(kind, status));
        Assert.Equal(tagKind, DocumentDisplay.TagKind(kind, status));
    }

    [Fact]
    public void 汇总数量进货加号出货减号带单位()
    {
        Assert.Equal("+50 辆", DocumentDisplay.SummaryQuantityText("Purchase", 50, "辆"));
        Assert.Equal("-1 辆", DocumentDisplay.SummaryQuantityText("Sale", 1, "辆"));
    }
}
