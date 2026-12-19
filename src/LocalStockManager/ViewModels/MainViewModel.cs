using System.Collections.ObjectModel;
using System.Globalization;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using System.Windows.Threading;
using LocalStockManager.Core;
using LocalStockManager.Platform;

namespace LocalStockManager.ViewModels;

/// <summary>查单据左列表的一行：时间 / 进出标签 / 货品 / 带符号数量四列，
/// 渠道备注等次要信息放货品名下面一行小字，不挤主信息。</summary>
public sealed record DocumentListItem(
    DocumentRecord Record, string TimeText, string TagText, string TagKind,
    string ProductText, string SubText, string QuantityText, string QuantitySign, bool IsVoided)
{
    public bool HasSubText => SubText.Length > 0;
    public override string ToString() => $"{TimeText} {TagText} {ProductText} {QuantityText}";
}

/// <summary>查单据右汇总的一张货品卡片：名字规格 / 颜色 / 进出标签 / 数量。</summary>
public sealed record SummaryListItem(
    string NameText, string ColorText, bool HasColor, string TagText, string TagKind,
    string QuantityText, string QuantitySign);

/// <summary>「更早的」下拉里的一项：大白话名字 + 对应的日期范围。</summary>
public sealed record PresetOption(string Label, DatePreset Preset)
{
    public override string ToString() => Label;
}

public sealed partial class MainViewModel(StockService service) : ObservableObject
{
    public StockService Service { get; } = service;
    public ObservableCollection<Product> Products { get; } = [];
    public ObservableCollection<DocumentListItem> Documents { get; } = [];
    public ObservableCollection<SummaryListItem> Summary { get; } = [];

    [ObservableProperty] private string _search = "";
    [ObservableProperty] private bool _onlyLowStock;
    [ObservableProperty] private Product? _selected;
    [ObservableProperty] private string _status = "搜型号或颜色，点“卖出减 1”就能记账。";
    [ObservableProperty] private string _lastDocumentId = "";
    [ObservableProperty] private bool _isEmptyLibrary;
    [ObservableProperty] private string _selectedSummary = "点选上面任意一行货品，就能卖出、调拨或盘点。";
    [ObservableProperty] private string _selectedRecentActivityText = "";
    [ObservableProperty] private string _currentSelectedText = "当前选中：还没选货。先在下面表格里点一行，再点「卖出减 1」。";
    [ObservableProperty] private ProductPhotoDisplay _selectedPhoto = ProductPhotoDisplay.Empty;
    [ObservableProperty] private string _selectedPhotoButtonText = "添加照片";
    [ObservableProperty] private string _selectedPhotoHint = "";
    [ObservableProperty] private string _undoBannerText = "";
    [ObservableProperty] private bool _isUndoBannerVisible;
    private DispatcherTimer? undoBannerTimer;

    [ObservableProperty] private string _querySearch = "";
    // 日期筛选：今天/昨天/近7天/近30天是大按钮单选，更早的范围（上个月等）收进「更早的」下拉，
    // 常用的摆在眼前、低频的不占地方，原有范围一个不少。
    [ObservableProperty] private DatePreset _selectedPreset = DatePreset.Today;
    [ObservableProperty] private PresetOption? _selectedOlderPreset;
    [ObservableProperty] private bool _includeAdjustmentInQuery;
    [ObservableProperty] private DocumentListItem? _selectedDocument;
    [ObservableProperty] private string _queryStatus = "左边是单据（最多显示 100 单），右边是分类汇总。";

    public PresetOption[] OlderPresets { get; } =
    [
        new("上个月", DatePreset.PreviousMonth),
        new("近3个月", DatePreset.Last3Months),
        new("近6个月", DatePreset.Last6Months),
        new("去年", DatePreset.PreviousYear)
    ];

    /// <summary>选中的单据能不能作废：没选、已作废、调拨盘点都不能，按钮据此变灰。</summary>
    public bool CanVoidSelectedDocument =>
        SelectedDocument is { } item && DocumentDisplay.CanVoid(item.Record.Kind, item.Record.Status);
    public bool IsDocumentsEmpty => Documents.Count == 0;
    public bool IsSummaryEmpty => Summary.Count == 0;
    /// <summary>「更早的」下拉还没选时，框里显示的提示字。</summary>
    public bool HasOlderPreset => SelectedOlderPreset != null;
    public Func<Product, bool>? ConfirmPullFromStore { get; set; }

    public bool HasSearch => !string.IsNullOrWhiteSpace(Search);
    public bool HasQuerySearch => !string.IsNullOrWhiteSpace(QuerySearch);
    public bool CanUndoLast => LastDocumentId.Length > 0;
    public bool HasSelectedProduct => Selected != null;
    public bool CanViewSelectedPhoto => Selected != null && SelectedPhoto.HasImage;
    public bool HasSelectedPhotoHint => SelectedPhotoHint.Length > 0;
    public bool HasSelectedRecentActivity => SelectedRecentActivityText.Length > 0;

    partial void OnSearchChanged(string value)
    {
        OnPropertyChanged(nameof(HasSearch));
        Refresh();
    }

    partial void OnOnlyLowStockChanged(bool value) => Refresh();

    partial void OnLastDocumentIdChanged(string value) => OnPropertyChanged(nameof(CanUndoLast));

    partial void OnSelectedChanged(Product? value) => UpdateSelectedSummary();

    partial void OnSelectedPresetChanged(DatePreset value) => Query();

    partial void OnSelectedOlderPresetChanged(PresetOption? value)
    {
        OnPropertyChanged(nameof(HasOlderPreset));
        if (value != null) SelectedPreset = value.Preset;
    }

    partial void OnSelectedDocumentChanged(DocumentListItem? value) =>
        OnPropertyChanged(nameof(CanVoidSelectedDocument));

    /// <summary>点日期大按钮：切到对应范围，并把「更早的」下拉清空回提示字。</summary>
    [RelayCommand]
    private void SelectPreset(string presetName)
    {
        SelectedOlderPreset = null;
        var preset = Enum.Parse<DatePreset>(presetName);
        if (SelectedPreset == preset) Query();
        else SelectedPreset = preset;
    }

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
            SelectedRecentActivityText = "";
            CurrentSelectedText = "当前选中：还没选货。先在下面表格里点一行，再点「卖出减 1」。";
            SelectedPhoto = ProductPhotoDisplay.Empty;
            SelectedPhotoButtonText = "添加照片";
            SelectedPhotoHint = "";
            NotifySelectedPhotoState();
            return;
        }
        var nameParts = new[] { p.Name, p.Spec, p.Color ?? "" }.Where(s => !string.IsNullOrWhiteSpace(s));
        CurrentSelectedText = $"当前选中：{string.Join(" ", nameParts)}（仓库 {p.Warehouse} · 店面 {p.Store} · 一共 {p.Total}{p.Unit}）";
        var extras = new List<string>();
        if (p.Location.Length > 0) extras.Add($"放在哪：{p.Location}");
        if (p.MissingCount > 0)
            extras.Add(p.MissingNote.Length > 0 ? $"缺件 {p.MissingCount}（{p.MissingNote}）" : $"缺件 {p.MissingCount}");
        if (p.FitModels.Length > 0) extras.Add($"适配：{p.FitModels}");
        if (p.Note.Length > 0) extras.Add($"备注：{p.Note}");
        SelectedSummary = extras.Count > 0
            ? "选中详情：" + string.Join(" · ", extras)
            : "选中详情：没有补充说明。";

        try
        {
            var activity = Service.GetProductRecentActivity(p.Id);
            SelectedRecentActivityText = "上次动静：" + activity.FormatHumanText(DateOnly.FromDateTime(DateTime.Now), p.Unit);
        }
        catch (BusinessException)
        {
            SelectedRecentActivityText = "";
        }

        SelectedPhoto = ProductPhotoLoader.Load(Service, p.PhotoPath, ProductPhotoLoader.PreviewWidth);
        SelectedPhotoButtonText = SelectedPhoto.Status switch
        {
            ProductPhotoStatus.Ready => "换一张照片",
            ProductPhotoStatus.None => "添加照片",
            _ => "重选照片"
        };
        SelectedPhotoHint = SelectedPhoto.IsProblem ? SelectedPhoto.DetailMessage : "";
        NotifySelectedPhotoState();
    }

    private void NotifySelectedPhotoState()
    {
        OnPropertyChanged(nameof(HasSelectedProduct));
        OnPropertyChanged(nameof(CanViewSelectedPhoto));
        OnPropertyChanged(nameof(HasSelectedPhotoHint));
        OnPropertyChanged(nameof(HasSelectedRecentActivity));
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
            var items = Service.QuickProducts(Search, limit: OnlyLowStock ? 1000 : 200);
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
            var today = DateOnly.FromDateTime(DateTime.Now);
            var (start, end) = Rules.Dates(SelectedPreset, today);
            var filter = new QueryFilter(start, end, Search: QuerySearch, Inventory: IncludeAdjustmentInQuery);
            var keepId = SelectedDocument?.Record.Id;
            Documents.Clear();
            foreach (var doc in Service.QueryPage(filter, 0, 100).Items)
            {
                // 货品名：颜色没记录就跳过不拼（和主界面「当前选中」一致），不写「未记录」免得像报错；
                // 多种货时每种后面带 ×数量，单种货数量只在右边数量列显示，不重复。
                var multi = doc.Lines.Count > 1;
                var product = string.Join("；", doc.Lines.Select(l =>
                {
                    var name = string.Join(" ", new[] { l.Name, l.Spec, DocumentDisplay.HasColor(l.Color) ? l.Color! : "" }
                        .Where(part => !string.IsNullOrWhiteSpace(part)));
                    return multi ? $"{name} ×{l.Quantity}" : name;
                }));
                var subParts = new List<string>();
                if (doc.Channel.Length > 0) subParts.Add(doc.Channel);
                if (doc.Status == RecordStatus.Voided) subParts.Add("这张已经作废，库存已恢复");
                if (doc.Reason.Length > 0) subParts.Add($"备注：{doc.Reason}");
                var totalQuantity = doc.Lines.Sum(l => l.Quantity);
                var netDelta = doc.Lines.Sum(l => l.WarehouseDelta + l.StoreDelta);
                Documents.Add(new DocumentListItem(
                    doc,
                    FormatTime(doc.OccurredAt, today),
                    DocumentDisplay.TagText(doc.Kind, doc.Status),
                    DocumentDisplay.TagKind(doc.Kind, doc.Status),
                    product,
                    string.Join(" · ", subParts),
                    DocumentDisplay.QuantityText(doc.Kind, totalQuantity, netDelta),
                    DocumentDisplay.QuantitySign(doc.Kind, totalQuantity, netDelta),
                    doc.Status == RecordStatus.Voided));
            }
            // 刷新后尽量还选中原来那张；找不到了就取消选中，作废按钮随之变灰，不会作废错单。
            SelectedDocument = Documents.FirstOrDefault(d => d.Record.Id == keepId);
            Summary.Clear();
            foreach (var row in Service.Summarize(new GroupFields(), ledger: filter))
            {
                var name = string.Join(" ", new[] { row.TypeText, row.Name, row.Spec }
                    .Where(part => !string.IsNullOrWhiteSpace(part)));
                var kind = Enum.TryParse<DocumentKind>(row.Kind, out var k) ? k : DocumentKind.Purchase;
                if (row.Channel.Length > 0) name = $"{name}（{row.Channel}）";
                Summary.Add(new SummaryListItem(
                    name,
                    DocumentDisplay.ColorText(row.Color),
                    DocumentDisplay.HasColor(row.Color),
                    DocumentDisplay.TagText(kind, RecordStatus.Valid),
                    DocumentDisplay.TagKind(kind, RecordStatus.Valid),
                    DocumentDisplay.SummaryQuantityText(row.Kind, row.Quantity, row.Unit),
                    kind == DocumentKind.Sale ? "Negative" : "Positive"));
            }
            OnPropertyChanged(nameof(IsDocumentsEmpty));
            OnPropertyChanged(nameof(IsSummaryEmpty));
            QueryStatus = Documents.Count == 0
                ? "这段时间没有查到单据。可以换个时间范围，或清空搜索框试试。"
                : $"查到 {Documents.Count} 张单据（最多显示 100 张），右边是这段时间每种货进出多少。";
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
