using LocalStockManager.Core;
using Xunit;

namespace LocalStockManager.Tests;

public class InvoiceTests
{
    private static OcrBlock B(string text, double x, double y, double confidence = .99) => new(text, confidence, [[x-25,y-10],[x+25,y-10],[x+25,y+10],[x-25,y+10]]);
    private static OcrResponse Invoice(params OcrBlock[] blocks) => new("test", true, 1000, 1000, blocks);
    [Fact] public void A13_QuantityIsNotPriceAndTotalIsExcluded()
    {
        var data = Invoice(B("品名",100,100),B("规格",300,100),B("数量",500,100),B("单价",700,100),B("金额",900,100),
            B("螺丝",100,150),B("M8",300,150),B("5",500,150),B("12",700,150),B("60",900,150),B("合计",100,200),B("60",900,200));
        var result = InvoiceParser.Parse(data); var row = Assert.Single(result.Rows);
        Assert.Equal("5",row.RawQuantity); Assert.Equal("螺丝",row.Name); Assert.Equal("M8",row.Spec);
    }
    [Fact] public void A14_MultipleQuantityColumnsRequireExplicitSelection()
    {
        var data = Invoice(B("商品名称",100,100),B("数量",400,100),B("实收数量",700,100),B("螺丝",100,150),B("5",400,150),B("4",700,150));
        var unresolved = InvoiceParser.Parse(data); Assert.True(unresolved.NeedsColumn); Assert.Empty(unresolved.Rows);
        Assert.Equal("4",Assert.Single(InvoiceParser.Parse(data,"1").Rows).RawQuantity);
    }
    [Fact] public void A14_MissingDecimalAndLowConfidenceRemainFlagged()
    {
        var data = Invoice(B("货品名称",100,100),B("型号",300,100),B("实收数量",500,100),B("螺丝",100,150,.70),B("M8",300,150),B("1.5",500,150),B("螺帽",100,200));
        var rows = InvoiceParser.Parse(data).Rows;
        Assert.Equal(2,rows.Count); Assert.Contains("置信度低",rows[0].Warning); Assert.Contains("不是有效整数",rows[0].Warning); Assert.Contains("数量缺失",rows[1].Warning);
    }
    [Fact] public void A13_NoQuantityHeaderDoesNotInferAmount()
    { var r=InvoiceParser.Parse(Invoice(B("品名",100,100),B("金额",500,100),B("螺丝",100,150),B("500",500,150))); Assert.Empty(r.Rows); Assert.Contains("不会",r.Message); }
    [Theory] [InlineData("",false)] [InlineData("-1",false)] [InlineData("1.5",false)] [InlineData("1e3",false)] [InlineData("2147483648",false)] [InlineData("５",false)] [InlineData("12",true)]
    public void A09_IntegerTextIsStrict(string text,bool valid) => Assert.Equal(valid,IntegerInput.TryParse(text,1,out _));

    [Fact] public void DeliveryNote_ActualQuantityShortageAndSectionTotals()
    {
        // 合成送货单（虚构数据）：计划/实发/欠发三列、成车与电池分组合计、同款两行、实发为0、备注补发。
        var data = Invoice(
            B("序号",50,100),B("物料名称",150,100),B("规格",300,100),B("颜色",450,100),
            B("计划",550,100),B("实发",620,100),B("欠发",690,100),B("单位",760,100),B("标识",830,100),
            B("1",50,150),B("示例车(200099001)",150,150),B("XX-100/1000",300,150),B("红色",450,150),
            B("12",550,150),B("10",620,150),B("2",690,150),B("PC",760,150),B("A",830,150),
            B("2",50,200),B("示例车(200099001)",150,200),B("XX-100/1000",300,200),B("蓝色",450,200),
            B("5",550,200),B("5",620,200),B("0",690,200),B("PC",760,200),B("A",830,200),
            B("成车合计：",450,250),B("17",550,250),B("15",620,250),B("2",690,250),
            B("1",50,300),B("示例电池(210099002)",150,300),B("6x12V/20Ah",300,300),
            B("15",550,300),B("0",620,300),B("15",690,300),B("PAA",760,300),B("A",830,300),
            B("电池合计：",450,350),B("15",550,350),B("0",620,350),B("15",690,350),
            B("物流备注：补发电池15组",150,400));
        var result = InvoiceParser.Parse(data);
        Assert.Equal(3, result.Rows.Count);
        Assert.Equal("10", result.Rows[0].RawQuantity);
        Assert.Equal("示例车", result.Rows[0].Name);
        Assert.Equal("200099001", result.Rows[0].MaterialCode);
        Assert.Equal("红色", result.Rows[0].Color);
        Assert.Equal("2", result.Rows[0].Shortage);
        Assert.Contains("欠发2", result.Rows[0].Warning);
        Assert.Equal("蓝色", result.Rows[1].Color);
        Assert.Equal("0", result.Rows[2].RawQuantity);
        Assert.Contains("实发为0", result.Rows[2].Warning);
        Assert.Contains("补发", result.Message);
    }
    [Fact] public void DeliveryNote_InconsistentPlanActualShortageIsFlaggedNotCalculated()
    {
        var data = Invoice(
            B("物料名称",150,100),B("规格",300,100),B("计划",550,100),B("实发",620,100),B("欠发",690,100),
            B("示例车",150,150),B("XX-100",300,150),B("12",550,150),B("12",620,150),B("2",690,150));
        var row = Assert.Single(InvoiceParser.Parse(data).Rows);
        Assert.Equal("12", row.RawQuantity);
        Assert.Contains("对不上", row.Warning);
    }
}
