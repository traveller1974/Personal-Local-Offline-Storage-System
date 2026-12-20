using System.Collections.ObjectModel;
using System.Globalization;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using System.Windows.Threading;
using LocalStockManager.Core;
using LocalStockManager.Platform;

namespace LocalStockManager.ViewModels;

/// <summary>查单据左列表的一行：时间 / 进出标签 / 紧凑摘要与预览 / 带符号数量四列，
/// 多行混单不铺成字墙，选中后在右侧查看整齐明细。</summary>
public sealed record DocumentListItem(
    DocumentRecord Record, string TimeText, string TagText, string TagKind,
    string ProductText, string PreviewText, string SubText, string QuantityText, string QuantitySign, bool IsVoided)
{
    public bool HasPreviewText => PreviewText.Length > 0;
    public bool HasSubText => SubText.Length > 0;
    public override string ToString() => $"{TimeText} {TagText} {ProductText} {QuantityText}";
}

/// <summary>查单据右侧单据明细卡片：彩色类型标签 + 俗名/品名 + 颜色 + 原厂规格编码 + 数量。</summary>
public sealed record DocumentDetailLineItem(
    string TypeText, string TypeTagKind, string TitleText, string DetailText, string ColorText, bool HasColor,
    string QuantityText, string QuantitySign);

/// <summary>查单据右汇总的一张货品卡片：俗名或精简名 / 原厂规格 / 颜色 / 进出标签 / 数量。</summary>
public sealed record SummaryListItem(
    string NameText, string SpecDetailText, string ColorText, bool HasColor, string TagText, string TagKind,
    string QuantityText, string QuantitySign)
{
    public bool HasSpecDetail => SpecDetailText.Length > 0;
}

/// <summary>「更早的」下拉里的一项：大白话名字 + 对应的日期范围。</summary>
public sealed record PresetOption(string Label, DatePreset Preset)
{
    public override string ToString() => Label;
}

/// <summary>查单据渠道筛选选项。</summary>
public sealed record ChannelFilterOption(string Label, DocumentKind? Kind, string? Channel)
{
    public override string ToString() => Label;
}

/// <summary>查单据右侧「按乡镇汇总」门店明细行。</summary>
public sealed record TownshipStoreCardItem(string StoreDisplay, string MetaText, string CategorySummary);

/// <summary>查单据右侧「按乡镇汇总」乡镇卡片。</summary>
public sealed record TownshipSummaryCardItem(
    string Township, string HeaderMeta, string CategorySummary, IReadOnlyList<TownshipStoreCardItem> Stores)
{
    public bool HasStores => Stores.Count > 0;
}

/// <summary>「这段时间没拿过货的乡镇门店」提示行。</summary>
public sealed record DormantPartnerItem(string Display, string LastUsedText);

public sealed partial class MainViewModel(StockService service) : ObservableObject
{
    public StockService Service { get; } = service;
    public ObservableCollection<Product> Products { get; } = [];
    public ObservableCollection<DocumentListItem> Documents { get; } = [];
    public ObservableCollection<DocumentDetailLineItem> SelectedDocumentLines { get; } = [];
    public ObservableCollection<SummaryListItem> Summary { get; } = [];
    public ObservableCollection<string> TownshipOptions { get; } = ["全部乡镇"];
    public ObservableCollection<TownshipSummaryCardItem> TownshipSummary { get; } = [];
    public ObservableCollection<DormantPartnerItem> DormantPartners { get; } = [];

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
    [ObservableProperty] private DateTime? _customStartDate = DateTime.Today.AddDays(-59);
    [ObservableProperty] private DateTime? _customEndDate = DateTime.Today;
    [ObservableProperty] private string _queryDateRangeText = "";
    [ObservableProperty] private bool _includeAdjustmentInQuery;
    [ObservableProperty] private string _selectedChannelKey = "All";
    [ObservableProperty] private string _selectedTownshipFilter = "全部乡镇";
    [ObservableProperty] private DocumentListItem? _selectedDocument;
    [ObservableProperty] private string _rightPaneMode = "Summary";
    [ObservableProperty] private string _queryStatus = "左边是单据（最多显示 100 单），点选一张看整齐明细，也可切到期间汇总或按乡镇汇总。";
    private Dictionary<long, string> productAliasCache = [];
    private bool updatingTownshipOptions;

    public PresetOption[] OlderPresets { get; } = BuildOlderPresets(DateTime.Now.Year);

    private static PresetOption[] BuildOlderPresets(int year) =>
    [
        new("上个月", DatePreset.PreviousMonth),
        new("近3个月", DatePreset.Last3Months),
        new("近6个月", DatePreset.Last6Months),
        new("过去12个月", DatePreset.Last12Months),
        new($"{year}年（今年）", DatePreset.CurrentYear),
        new($"{year - 1}年", DatePreset.PreviousYear),
        new("自定义日期…", DatePreset.Custom)
    ];

    public bool IsCustomDateSelected => SelectedPreset == DatePreset.Custom;

    /// <summary>选中的单据能不能作废：没选、已作废、调拨盘点都不能，按钮据此变灰。</summary>
    public bool CanVoidSelectedDocument =>
        SelectedDocument is { } item && DocumentDisplay.CanVoid(item.Record.Kind, item.Record.Status);
    public bool IsDocumentsEmpty => Documents.Count == 0;
    public bool IsSummaryEmpty => Summary.Count == 0;
    public bool IsTownshipSummaryEmpty => TownshipSummary.Count == 0;
    public bool HasDormantPartners => DormantPartners.Count > 0;
    public bool HasSelectedDocument => SelectedDocument != null;
    public bool ShowDocumentDetail => RightPaneMode == "Detail";
    public bool ShowPeriodSummary => RightPaneMode == "Summary";
    public bool ShowTownshipSummary => RightPaneMode == "Township";
    public bool IsWholesaleChannelSelected => SelectedChannelKey == "Wholesale";
    public bool HasTownshipFilter => SelectedTownshipFilter != "全部乡镇" && !string.IsNullOrWhiteSpace(SelectedTownshipFilter);
    public bool HasSelectedDocumentAttachments => SelectedDocument?.Record.Attachments.Count > 0;
    public bool CanCopySelectedWholesaleText => SelectedDocument is { Record: { Kind: DocumentKind.Sale, Channel: "批发" } };
    public string SelectedDocumentHeaderTitle => SelectedDocument is { } d
        ? $"{d.TimeText} · {d.TagText}" +
          (d.Record.PartnerDisplay.Length > 0 ? $"（{d.Record.PartnerDisplay}）" : d.Record.Channel.Length > 0 ? $"（{d.Record.Channel}）" : "")
        : "未选择单据";
    public string SelectedDocumentHeaderSub => SelectedDocument is { } d
        ? (d.Record.Status == RecordStatus.Voided ? "这张已经作废，库存已恢复 · " : "") +
          (d.Record.Lines.Count > 1 ? $"{DocumentDisplay.FormatCategorySummary(d.Record.Lines)}（共 {d.Record.Lines.Count} 项）" : $"共 1 项 · {d.QuantityText}") +
          (d.Record.Reason.Length > 0 ? $" · 备注：{d.Record.Reason}" : "")
        : "点选左边任意一张单据，这里显示整齐的货品明细。";
    public string SelectedDocumentPhotoButtonText => SelectedDocument is { } d && d.Record.Attachments.Count > 1
        ? $"查看原单照片（{d.Record.Attachments.Count} 张）"
        : "查看原单照片";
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

    partial void OnSelectedPresetChanged(DatePreset value)
    {
        OnPropertyChanged(nameof(IsCustomDateSelected));
        Query();
    }

    partial void OnCustomStartDateChanged(DateTime? value)
    {
        if (IsCustomDateSelected) Query();
    }

    partial void OnCustomEndDateChanged(DateTime? value)
    {
        if (IsCustomDateSelected) Query();
    }

    partial void OnSelectedOlderPresetChanged(PresetOption? value)
    {
        OnPropertyChanged(nameof(HasOlderPreset));
        if (value != null) SelectedPreset = value.Preset;
    }

    partial void OnRightPaneModeChanged(string value)
    {
        OnPropertyChanged(nameof(ShowDocumentDetail));
        OnPropertyChanged(nameof(ShowPeriodSummary));
        OnPropertyChanged(nameof(ShowTownshipSummary));
    }

    partial void OnSelectedChannelKeyChanged(string value)
    {
        OnPropertyChanged(nameof(IsWholesaleChannelSelected));
        if (value != "Wholesale" && SelectedTownshipFilter != "全部乡镇")
            SelectedTownshipFilter = "全部乡镇";
        else
            Query();
    }

    partial void OnSelectedTownshipFilterChanged(string value)
    {
        OnPropertyChanged(nameof(HasTownshipFilter));
        if (!updatingTownshipOptions) Query();
    }

    partial void OnSelectedDocumentChanged(DocumentListItem? value)
    {
        OnPropertyChanged(nameof(CanVoidSelectedDocument));
        OnPropertyChanged(nameof(HasSelectedDocument));
        OnPropertyChanged(nameof(HasSelectedDocumentAttachments));
        OnPropertyChanged(nameof(CanCopySelectedWholesaleText));
        OnPropertyChanged(nameof(SelectedDocumentHeaderTitle));
        OnPropertyChanged(nameof(SelectedDocumentHeaderSub));
        OnPropertyChanged(nameof(SelectedDocumentPhotoButtonText));
        RebuildSelectedDocumentLines();
        if (value != null && RightPaneMode != "Township") RightPaneMode = "Detail";
    }

    [RelayCommand]
    private void SwitchRightPane(string mode) => RightPaneMode = mode;

    [RelayCommand]
    private void SelectChannelFilter(string key) => SelectedChannelKey = key;

    [RelayCommand]
    private void DrillDownTownship(string township)
    {
        if (string.IsNullOrWhiteSpace(township)) return;
        if (!TownshipOptions.Contains(township)) TownshipOptions.Add(township);
        SelectedChannelKey = "Wholesale";
        SelectedTownshipFilter = township;
        QueryStatus = $"已筛出「{township}」的批发单，点「清除乡镇筛选」可看全部。";
    }

    [RelayCommand]
    private void ClearTownshipFilter() => SelectedTownshipFilter = "全部乡镇";

    public string? GetSelectedWholesaleWeChatText()
    {
        if (SelectedDocument is not { } d) return null;
        return DocumentDisplay.FormatWholesaleWeChatText(d.Record, id => productAliasCache.GetValueOrDefault(id));
    }

    private void RebuildSelectedDocumentLines()
    {
        SelectedDocumentLines.Clear();
        if (SelectedDocument is not { } item) return;
        foreach (var l in item.Record.Lines)
        {
            productAliasCache.TryGetValue(l.ProductId, out var alias);
            var title = DocumentDisplay.FormatLineTitle(l, alias);
            var detail = ProductNameFormatter.FactorySummary(l.Name, l.Spec, l.Color, l.MaterialCode, includeName: !string.IsNullOrWhiteSpace(alias));
            var typeTag = l.Type switch
            {
                ProductType.Vehicle => "Vehicle",
                ProductType.Battery => "Battery",
                ProductType.Charger => "Charger",
                ProductType.Accessory => "Accessory",
                _ => "Other"
            };
            var qtyText = item.Record.Kind == DocumentKind.Transfer
                ? $"{l.Quantity} {l.Unit}"
                : item.Record.Kind == DocumentKind.Adjust
                    ? (l.WarehouseDelta + l.StoreDelta >= 0 ? $"+{l.WarehouseDelta + l.StoreDelta} {l.Unit}" : $"{l.WarehouseDelta + l.StoreDelta} {l.Unit}")
                    : item.Record.Kind == DocumentKind.Sale
                        ? $"-{l.Quantity} {l.Unit}"
                        : $"+{l.Quantity} {l.Unit}";
            var qtySign = qtyText.StartsWith('+') ? "Positive" : qtyText.StartsWith('-') ? "Negative" : "Neutral";
            SelectedDocumentLines.Add(new DocumentDetailLineItem(
                l.Type == ProductType.Unknown ? "其他" : Rules.TypeName(l.Type),
                typeTag,
                title,
                detail,
                DocumentDisplay.ColorText(l.Color),
                DocumentDisplay.HasColor(l.Color),
                qtyText,
                qtySign));
        }
    }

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
        CurrentSelectedText = $"当前选中：{p.ShortTitle}（仓库 {p.Warehouse} · 店面 {p.Store} · 一共 {p.Total}{p.Unit}）";
        var extras = new List<string>();
        if (p.HasAlias && p.FactorySummary.Length > 0) extras.Add($"原厂：{p.FactorySummary}");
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
            DateOnly start;
            DateOnly end;
            if (SelectedPreset == DatePreset.Custom)
            {
                start = DateOnly.FromDateTime((CustomStartDate ?? DateTime.Today).Date);
                end = DateOnly.FromDateTime((CustomEndDate ?? DateTime.Today).Date);
                if (start > end)
                {
                    QueryDateRangeText = $"统计范围：{start:yyyy-MM-dd} 至 {end:yyyy-MM-dd}（日期选反了）";
                    QueryStatus = "开始日期不能晚于结束日期，请重新选一下。";
                    return;
                }
            }
            else
            {
                (start, end) = Rules.Dates(SelectedPreset, today);
            }
            QueryDateRangeText = $"统计范围：{start:yyyy-MM-dd} 至 {end:yyyy-MM-dd}";

            updatingTownshipOptions = true;
            try
            {
                var prevTownship = SelectedTownshipFilter;
                TownshipOptions.Clear();
                TownshipOptions.Add("全部乡镇");
                foreach (var t in Service.ListTownships(includeInactive: true))
                    TownshipOptions.Add(t);
                TownshipOptions.Add(StockService.UnknownTownshipLabel);
                SelectedTownshipFilter = TownshipOptions.Contains(prevTownship) ? prevTownship : "全部乡镇";
            }
            finally { updatingTownshipOptions = false; }

            DocumentKind? kindFilter = SelectedChannelKey switch
            {
                "Purchase" => DocumentKind.Purchase,
                "Retail" => DocumentKind.Sale,
                "Wholesale" => DocumentKind.Sale,
                _ => null
            };
            string? channelFilter = SelectedChannelKey switch
            {
                "Retail" => "零售",
                "Wholesale" => "批发",
                _ => null
            };
            string? townshipFilter = SelectedChannelKey == "Wholesale" && SelectedTownshipFilter != "全部乡镇"
                ? SelectedTownshipFilter
                : null;
            var filter = new QueryFilter(start, end, Kind: kindFilter, Channel: channelFilter, Search: QuerySearch,
                Inventory: IncludeAdjustmentInQuery && kindFilter == null, Township: townshipFilter);
            var keepId = SelectedDocument?.Record.Id;
            var allProducts = Service.Products(includeInactive: true);
            productAliasCache = allProducts.ToDictionary(p => p.Id, p => p.Alias);
            var productAliasByKey = allProducts
                .Where(p => p.HasAlias)
                .GroupBy(p => $"{p.Type}|{Rules.ExactIdentity(p.Name)}|{Rules.ExactIdentity(p.Spec)}|{DocumentDisplay.ColorText(p.Color)}")
                .ToDictionary(g => g.Key, g => g.First().Alias);

            Documents.Clear();
            foreach (var doc in Service.QueryPage(filter, 0, 100).Items)
            {
                string productText;
                string previewText;
                if (doc.Lines.Count > 1)
                {
                    productText = DocumentDisplay.FormatCategorySummary(doc.Lines);
                    previewText = DocumentDisplay.FormatCompactPreview(
                        doc.Lines,
                        id => productAliasCache.GetValueOrDefault(id),
                        maxItems: 3);
                }
                else if (doc.Lines.Count == 1)
                {
                    var line = doc.Lines[0];
                    productAliasCache.TryGetValue(line.ProductId, out var alias);
                    productText = DocumentDisplay.FormatLineTitle(line, alias);
                    previewText = ProductNameFormatter.FactorySummary(line.Name, line.Spec, line.Color, line.MaterialCode, includeName: !string.IsNullOrWhiteSpace(alias));
                }
                else
                {
                    productText = "（空单据）";
                    previewText = "";
                }

                var subParts = new List<string>();
                if (doc.PartnerDisplay.Length > 0) subParts.Add($"批发 · {doc.PartnerDisplay}");
                else if (doc.Channel.Length > 0) subParts.Add(doc.Channel);
                if (doc.Attachments.Count > 0) subParts.Add($"附 {doc.Attachments.Count} 张原单照片");
                if (doc.Status == RecordStatus.Voided) subParts.Add("这张已经作废，库存已恢复");
                if (doc.Reason.Length > 0) subParts.Add($"备注：{doc.Reason}");
                var totalQuantity = doc.Lines.Sum(l => l.Quantity);
                var netDelta = doc.Lines.Sum(l => l.WarehouseDelta + l.StoreDelta);
                Documents.Add(new DocumentListItem(
                    doc,
                    FormatTime(doc.OccurredAt, today),
                    DocumentDisplay.ListTagText(doc.Kind, doc.Channel, doc.Status),
                    DocumentDisplay.ListTagKind(doc.Kind, doc.Channel, doc.Status),
                    productText,
                    previewText,
                    string.Join(" · ", subParts),
                    DocumentDisplay.QuantityText(doc.Kind, totalQuantity, netDelta),
                    DocumentDisplay.QuantitySign(doc.Kind, totalQuantity, netDelta),
                    doc.Status == RecordStatus.Voided));
            }
            // 刷新后尽量还选中原来那张；找不到了就取消选中并回退到期间汇总（保持「按乡镇汇总」视图不跳走）。
            SelectedDocument = Documents.FirstOrDefault(d => d.Record.Id == keepId);
            if (SelectedDocument == null && RightPaneMode == "Detail") RightPaneMode = "Summary";
            Summary.Clear();
            foreach (var row in Service.Summarize(new GroupFields(), ledger: filter))
            {
                var key = $"{row.Type}|{Rules.ExactIdentity(row.Name)}|{Rules.ExactIdentity(row.Spec)}|{DocumentDisplay.ColorText(row.Color)}";
                productAliasByKey.TryGetValue(key, out var alias);
                var name = !string.IsNullOrWhiteSpace(alias)
                    ? alias.Trim()
                    : ProductNameFormatter.CompactTitle(row.Type, row.Name, row.Spec, row.Color);
                var detail = ProductNameFormatter.FactorySummary(row.Name, row.Spec, row.Color, "", includeName: !string.IsNullOrWhiteSpace(alias));
                var kind = Enum.TryParse<DocumentKind>(row.Kind, out var k) ? k : DocumentKind.Purchase;
                if (row.Channel.Length > 0) name = $"{name}（{row.Channel}）";
                Summary.Add(new SummaryListItem(
                    name,
                    detail,
                    DocumentDisplay.ColorText(row.Color),
                    DocumentDisplay.HasColor(row.Color),
                    DocumentDisplay.TagText(kind, RecordStatus.Valid),
                    DocumentDisplay.TagKind(kind, RecordStatus.Valid),
                    DocumentDisplay.SummaryQuantityText(row.Kind, row.Quantity, row.Unit),
                    kind == DocumentKind.Sale ? "Negative" : "Positive"));
            }
            TownshipSummary.Clear();
            foreach (var ts in Service.SummarizeWholesaleByTownship(start, end, search: QuerySearch, township: townshipFilter))
            {
                var storeCards = ts.Stores.Select(st => new TownshipStoreCardItem(
                    st.StoreDisplay,
                    $"{st.DocumentCount} 单 · 最近 {st.LastDate:MM-dd}",
                    DocumentDisplay.FormatTownshipCategorySummary(st.VehicleCount, st.BatteryCount, st.ChargerCount, st.AccessoryCount, st.TotalQuantity))).ToList();
                TownshipSummary.Add(new TownshipSummaryCardItem(
                    ts.Township,
                    $"批了 {ts.DocumentCount} 单（{ts.StoreCount} 家店）· 最近 {ts.LastDate:MM-dd}",
                    DocumentDisplay.FormatTownshipCategorySummary(ts.VehicleCount, ts.BatteryCount, ts.ChargerCount, ts.AccessoryCount, ts.TotalQuantity),
                    storeCards));
            }
            DormantPartners.Clear();
            foreach (var dp in Service.ListDormantPartners(start, end))
            {
                DormantPartners.Add(new DormantPartnerItem(
                    dp.Display,
                    dp.LastUsed.Length > 0 ? $"上次拿货：{dp.LastUsed}" : "还没拿过货"));
            }
            OnPropertyChanged(nameof(IsDocumentsEmpty));
            OnPropertyChanged(nameof(IsSummaryEmpty));
            OnPropertyChanged(nameof(IsTownshipSummaryEmpty));
            OnPropertyChanged(nameof(HasDormantPartners));
            QueryStatus = Documents.Count == 0
                ? "这段时间没有查到单据。可以换个时间范围、渠道，或清空搜索框试试。"
                : $"查到 {Documents.Count} 张单据（最多显示 100 张）；这段时间批发到 {TownshipSummary.Count} 个乡镇。";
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
