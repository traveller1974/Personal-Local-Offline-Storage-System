using System.Collections.ObjectModel;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using LocalStockManager.Core;

namespace LocalStockManager.ViewModels;

public sealed partial class MainViewModel(StockService service) : ObservableObject
{
    public StockService Service { get; } = service;
    public ObservableCollection<Product> Products { get; } = [];
    public ObservableCollection<string> Documents { get; } = [];
    public ObservableCollection<string> Summary { get; } = [];

    [ObservableProperty] private string _search = "";
    [ObservableProperty] private Product? _selected;
    [ObservableProperty] private string _status = "搜型号或颜色，点“卖出减1”就能记账。";
    [ObservableProperty] private string _lastDocumentId = "";
    [ObservableProperty] private string _querySearch = "";
    [ObservableProperty] private int _presetIndex;

    public string[] Presets { get; } = ["今天", "昨天", "最近7天", "上个月", "最近3个月", "最近6个月", "去年"];

    partial void OnSearchChanged(string value) => Refresh();

    [RelayCommand]
    public void Refresh()
    {
        try
        {
            var keep = Selected?.Id;
            Products.Clear();
            foreach (var p in Service.QuickProducts(Search)) Products.Add(p);
            Selected = Products.FirstOrDefault(p => p.Id == keep) ?? Products.FirstOrDefault();
            var low = Products.Count(p => p.Total <= 1);
            Status = low > 0 ? $"有 {low} 种货只剩1件或没了，记得补货。" : $"共 {Products.Count} 种货，常用在最上面。";
        }
        catch (BusinessException ex) { Status = ex.Message; }
    }

    [RelayCommand]
    private void SellOne()
    {
        if (Selected == null) { Status = "先点选一种货。"; return; }
        try
        {
            var result = Service.SellOne(Selected.Id, Guid.NewGuid().ToString("N"));
            LastDocumentId = result.DocumentId;
            Refresh();
            Status = result.Warning ?? $"已卖出1件：{result.Product.Display}，仓库还剩 {result.Product.Warehouse}。点错了就点“撤销上一笔”。";
        }
        catch (BusinessException ex) { Status = ex.Message; }
    }

    [RelayCommand]
    private void UndoLast()
    {
        if (LastDocumentId.Length == 0) { Status = "还没有可以撤销的记录。"; return; }
        try
        {
            Service.UndoDocument(LastDocumentId, Guid.NewGuid().ToString("N"));
            LastDocumentId = ""; Refresh(); Status = "已撤销上一笔，库存恢复了。";
        }
        catch (BusinessException ex) { Status = ex.Message; }
    }

    [RelayCommand]
    private void Query()
    {
        try
        {
            var preset = (DatePreset)PresetIndex;
            var (start, end) = Rules.Dates(preset, DateOnly.FromDateTime(DateTime.Now));
            var filter = new QueryFilter(start, end, Search: QuerySearch);
            Documents.Clear();
            foreach (var doc in Service.QueryPage(filter, 0, 100).Items)
                Documents.Add($"{doc.Number} {Rules.KindName(doc.Kind)} {doc.Channel} " +
                    string.Join("；", doc.Lines.Select(l => $"{l.Name} {l.Spec} {l.ColorText} ×{l.Quantity}")) +
                    (doc.Status == RecordStatus.Voided ? "（已作废）" : ""));
            Summary.Clear();
            foreach (var row in Service.Summarize(new GroupFields(), ledger: filter))
                Summary.Add($"{row.TypeText} {row.Name} {row.Spec} {row.Color} {row.KindText}{row.Channel} 共{row.Quantity}{row.Unit}");
            if (Documents.Count == 0) Documents.Add("这段时间没有单据。");
        }
        catch (BusinessException ex) { Status = ex.Message; }
    }
}
