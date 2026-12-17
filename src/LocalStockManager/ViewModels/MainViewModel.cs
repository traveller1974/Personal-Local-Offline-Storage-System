using System.Collections.ObjectModel;
using System.Globalization;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using System.Windows.Threading;
using LocalStockManager.Core;

namespace LocalStockManager.ViewModels;

public sealed record DocumentListItem(DocumentRecord Record, string Text)
{
    public override string ToString() => Text;
}

public sealed partial class MainViewModel(StockService service) : ObservableObject
{
    public StockService Service { get; } = service;
    public ObservableCollection<Product> Products { get; } = [];
    public ObservableCollection<DocumentListItem> Documents { get; } = [];
    public ObservableCollection<string> Summary { get; } = [];

    [ObservableProperty] private string _search = "";
    [ObservableProperty] private bool _onlyLowStock;
    [ObservableProperty] private Product? _selected;
    [ObservableProperty] private string _status = "搜型号或颜色，点“卖出减 1”就能记账。";
    [ObservableProperty] private string _lastDocumentId = "";
    [ObservableProperty] private bool _isEmptyLibrary;
    [ObservableProperty] private string _selectedSummary = "点选上面任意一行货品，就能卖出、调拨或盘点。";
    [ObservableProperty] private string _currentSelectedText = "当前选中：还没选货。先在下面表格里点一行，再点「卖出减 1」。";
    [ObservableProperty] private string _undoBannerText = "";
    [ObservableProperty] private bool _isUndoBannerVisible;
    private DispatcherTimer? undoBannerTimer;

    [ObservableProperty] private string _querySearch = "";
    [ObservableProperty] private int _presetIndex;
    [ObservableProperty] private bool _includeAdjustmentInQuery;
    [ObservableProperty] private DocumentListItem? _selectedDocument;
    [ObservableProperty] private string _queryStatus = "左边是单据（最多显示 100 单），右边是分类汇总。";

    public string[] Presets { get; } = ["今天", "昨天", "最近7天", "上个月", "最近3个月", "最近6个月", "去年"];
    public Func<Product, bool>? ConfirmPullFromStore { get; set; }

    public bool HasSearch => !string.IsNullOrWhiteSpace(Search);
    public bool HasQuerySearch => !string.IsNullOrWhiteSpace(QuerySearch);
    public bool CanUndoLast => LastDocumentId.Length > 0;

    partial void OnSearchChanged(string value)
    {
        OnPropertyChanged(nameof(HasSearch));
        Refresh();
    }

    partial void OnOnlyLowStockChanged(bool value) => Refresh();

    partial void OnLastDocumentIdChanged(string value) => OnPropertyChanged(nameof(CanUndoLast));

    partial void OnSelectedChanged(Product? value) => UpdateSelectedSummary();

    partial void OnPresetIndexChanged(int value) => Query();

    partial void OnIncludeAdjustmentInQueryChanged(bool value) => Query();

    partial void OnQuerySearchChanged(string value)
    {
        OnPropertyChanged(nameof(HasQuerySearch));
        Query();
    }

    private void UpdateSelectedSummary()
    {
        if (Selected is not { } p)
        {
            SelectedSummary = "点选上面任意一行货品，就能卖出、调拨或盘点。";
            CurrentSelectedText = "当前选中：还没选货。先在下面表格里点一行，再点「卖出减 1」。";
            return;
        }
        var nameParts = new[] { p.Name, p.Spec, p.Color ?? "" }.Where(s => !string.IsNullOrWhiteSpace(s));
        CurrentSelectedText = $"当前选中：{string.Join(" ", nameParts)}（仓库 {p.Warehouse} · 店面 {p.Store} · 一共 {p.Total}{p.Unit}）";
        var extras = new List<string>();
        if (p.MissingCount > 0)
            extras.Add(p.MissingNote.Length > 0 ? $"缺件 {p.MissingCount}（{p.MissingNote}）" : $"缺件 {p.MissingCount}");
        if (p.FitModels.Length > 0) extras.Add($"适配：{p.FitModels}");
        if (p.Note.Length > 0) extras.Add($"备注：{p.Note}");
        SelectedSummary = extras.Count > 0
            ? "选中详情：" + string.Join(" · ", extras)
            : "选中详情：没有补充说明。";
    }

    [RelayCommand]
    private void ClearSearch() => Search = "";

    [RelayCommand]
    private void ClearQuerySearch() => QuerySearch = "";

    [RelayCommand]
    public void Refresh()
    {
        try
        {
            var keep = Selected?.Id;
            Products.Clear();
            var items = Service.QuickProducts(Search);
            var filtered = OnlyLowStock ? items.Where(p => p.IsLowStock()).ToList() : items;
            foreach (var p in filtered) Products.Add(p);
            IsEmptyLibrary = Products.Count == 0 && string.IsNullOrWhiteSpace(Search) && !OnlyLowStock;
            Selected = Products.FirstOrDefault(p => p.Id == keep) ?? Products.FirstOrDefault();
            UpdateSelectedSummary();
            var low = items.Count(p => p.IsLowStock());
            if (IsEmptyLibrary)
                Status = "还没有录货品：有送货单点「拍照进货」，没有就点「自己填单进货」，也可以先放入示例假货练手。";
            else if (OnlyLowStock)
                Status = Products.Count > 0
                    ? $"共 {Products.Count} 种快没货了（一共剩 {Rules.LowStockThreshold} 件或更少），记得补货。"
                    : "没有快没货的货品，所有货品库存都够。";
            else
                Status = low > 0
                    ? $"共 {Products.Count} 种货（其中 {low} 种只剩 {Rules.LowStockThreshold} 件或更少，表格「提醒」列写着「快没了」）。"
                    : $"共 {Products.Count} 种货，最常卖的排在最上面。";
        }
        catch (BusinessException ex) { Status = ex.Message; }
    }

    [RelayCommand]
    private void SellOne()
    {
        if (Selected is not { } product) { Status = "还没选货，所以没卖出。先在表格里点一行货品，再点「卖出减 1」。"; return; }
        try
        {
            if (product.Warehouse < 1 && product.Store >= 1 && !product.AllowNegative)
            {
                if (ConfirmPullFromStore?.Invoke(product) != true)
                {
                    Status = "没卖出，账没变。仓库为 0；想卖店面那件，再点一次「卖出减 1」选「好，从店面扣1个」。";
                    return;
                }
                Service.Transfer(product.Id, 1, warehouseToStore: false, Guid.NewGuid().ToString("N"));
            }
            var result = Service.SellOne(product.Id, Guid.NewGuid().ToString("N"));
            LastDocumentId = result.DocumentId;
            Refresh();
            Status = result.Warning ?? $"已卖出 1 {result.Product.Unit}：{result.Product.Display}，仓库还剩 {result.Product.Warehouse}。点错了就点“撤销上一笔”。";
        }
        catch (BusinessException ex) { Status = ex.Message; }
    }

    [RelayCommand]
    private void UndoLast()
    {
        if (LastDocumentId.Length == 0) { Status = "还没有可以撤销的记录，什么都不用做。"; return; }
        try
        {
            var doc = Service.GetDocument(LastDocumentId);
            var lines = string.Join("；", doc.Lines.Select(l => $"{l.Name} {l.Spec} ×{l.Quantity}{l.Unit}".Trim()));
            Service.UndoDocument(LastDocumentId, Guid.NewGuid().ToString("N"));
            LastDocumentId = "";
            Refresh();
            UndoBannerText = doc.Kind == DocumentKind.Sale
                ? $"✓ 已撤销上一笔卖出：{lines} 已退回仓库，库存恢复原样。"
                : $"✓ 已撤销上一笔{Rules.KindName(doc.Kind)}：{lines} 的库存已恢复原样。";
            Status = UndoBannerText;
            IsUndoBannerVisible = true;
            undoBannerTimer?.Stop();
            undoBannerTimer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(5) };
            undoBannerTimer.Tick += (_, _) => { undoBannerTimer?.Stop(); IsUndoBannerVisible = false; };
            undoBannerTimer.Start();
        }
        catch (BusinessException ex) { Status = ex.Message; }
    }

    [RelayCommand]
    public void Query()
    {
        try
        {
            var preset = (DatePreset)PresetIndex;
            var today = DateOnly.FromDateTime(DateTime.Now);
            var (start, end) = Rules.Dates(preset, today);
            var filter = new QueryFilter(start, end, Search: QuerySearch, Inventory: IncludeAdjustmentInQuery);
            Documents.Clear();
            foreach (var doc in Service.QueryPage(filter, 0, 100).Items)
            {
                var time = FormatTime(doc.OccurredAt, today);
                var kind = Rules.KindName(doc.Kind);
                var channel = doc.Channel.Length > 0 ? $"（{doc.Channel}）" : "";
                var lines = string.Join("；", doc.Lines.Select(l => $"{l.Name} {l.Spec} {l.ColorText} ×{l.Quantity}".Trim()));
                var voidMark = doc.Status == RecordStatus.Voided ? "【已作废】" : "";
                var reason = doc.Reason.Length > 0 ? $"｜备注：{doc.Reason}" : "";
                Documents.Add(new(doc, $"[{time}] {kind}{channel} {voidMark}｜ {lines}{reason}"));
            }
            Summary.Clear();
            foreach (var row in Service.Summarize(new GroupFields(), ledger: filter))
                Summary.Add($"{row.TypeText} {row.Name} {row.Spec} {row.Color}｜{row.KindText}（{row.Channel}）共 {row.Quantity} {row.Unit}");
            QueryStatus = Documents.Count == 0
                ? "这段时间没有查到单据。可以换个时间范围，或清空搜索框试试。"
                : $"查到 {Documents.Count} 张单据（最多显示 100 张），右边是分类汇总。";
        }
        catch (BusinessException ex) { QueryStatus = ex.Message; }
    }

    private static string FormatTime(string occurredAt, DateOnly today)
    {
        if (!DateTimeOffset.TryParse(occurredAt, CultureInfo.InvariantCulture, DateTimeStyles.RoundtripKind, out var dto))
            return occurredAt;
        var local = dto.ToLocalTime();
        var d = DateOnly.FromDateTime(local.DateTime);
        var prefix = d == today ? "今天" : d == today.AddDays(-1) ? "昨天" : local.ToString("MM-dd", CultureInfo.InvariantCulture);
        return $"{prefix} {local:HH:mm}";
    }
}
