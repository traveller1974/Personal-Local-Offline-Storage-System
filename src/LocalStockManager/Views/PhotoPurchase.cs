using System.Collections.ObjectModel;
using System.ComponentModel;
using System.Globalization;
using System.IO;
using System.Net.Http;
using Path = System.IO.Path;
using System.Security.Cryptography;
using System.Text.Json;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Data;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Shapes;
using CommunityToolkit.Mvvm.ComponentModel;
using LocalStockManager.Core;
using LocalStockManager.Platform;
using Shared = LocalStockManager.Core.Recognition;

namespace LocalStockManager.Views;

/// <summary>照片进货：选图/拖入/拍照→手工裁剪→确认截图才上传→左图40%右填60%核对→最终确认才入库。
/// 默认千问（便宜），置信不足只提示、经确认才升级 DeepSeek 并明示预估费用，禁止静默切换。</summary>
public sealed partial class ReviewRow : ObservableObject
{
    public static string[] TypeNames { get; } = ["成车", "电池", "充电器", "配件", "待选"];
    [ObservableProperty] private int _typeIndex = 4;
    [ObservableProperty] private string _name = "";
    [ObservableProperty] private string _spec = "";
    [ObservableProperty] private string _color = "";
    [ObservableProperty] private string _code = "";
    [ObservableProperty] private string _alias = "";
    [ObservableProperty] private string _quantityText = "";
    [ObservableProperty] private bool _isChecked;
    [ObservableProperty] private string _hint = "";
    [ObservableProperty] private string _productText = "还没选货品";
    private bool applyingProduct;
    private bool updatingAliasAutomatically;
    public long? ProductId { get; set; }
    public string OriginalProductAlias { get; private set; } = "";
    public bool Edited { get; set; }
    public bool AliasEdited { get; set; }
    public bool ManuallySelected { get; set; }
    public int PhotoIndex { get; set; }
    public RecognizedRow? Original { get; set; }

    public string TypeName
    {
        get => TypeNames[TypeIndex];
        set { var i = Array.IndexOf(TypeNames, value); if (i >= 0) TypeIndex = i; }
    }
    public ProductType Type => TypeIndex is >= 0 and <= 3 ? (ProductType)(TypeIndex + 1) : ProductType.Unknown;
    public long QuantitySortKey => IntegerInput.TryParse(QuantityText.Trim(), 0, out var v) ? v : -1;
    public bool HasHint => !string.IsNullOrWhiteSpace(Hint);

    public bool NeedsAttention =>
        Type == ProductType.Unknown ||
        !IntegerInput.TryParse(QuantityText.Trim(), 0, out _) ||
        (ProductId == null && Name.Trim().Length == 0 && !(Type == ProductType.Accessory && Spec.Trim().Length > 0)) ||
        HasHint;

    public string StatusBadge => HasHint ? "⚠ 待核对" : ProductId != null ? "✓ 已有" : "新建";

    public string StatusPrimary => HasHint
        ? ProductNameFormatter.CleanSingleLine(Hint)
        : !string.IsNullOrWhiteSpace(Alias) ? Alias.Trim() : "待设俗名";

    public string StatusSecondary => HasHint
        ? (!string.IsNullOrWhiteSpace(Alias) ? $"俗名：{Alias.Trim()}" : ProductText)
        : ProductId != null ? "✓ 已有货品" : "新建货品";

    public void RefreshSuggestedAlias()
    {
        if (applyingProduct || AliasEdited || ProductId != null) return;
        updatingAliasAutomatically = true;
        try
        {
            Alias = ProductNameFormatter.SuggestAlias(Type, Name, Spec, Color);
        }
        finally { updatingAliasAutomatically = false; }
    }

    public void ApplyProduct(Product product, string text)
    {
        applyingProduct = true;
        try
        {
            ProductId = product.Id;
            Name = product.Name;
            Spec = ProductNameFormatter.CleanSingleLine(product.Spec);
            Color = product.Color ?? "";
            Code = product.MaterialCode ?? "";
            Alias = product.Alias;
            OriginalProductAlias = product.Alias;
            AliasEdited = false;
            TypeIndex = product.Type is >= ProductType.Vehicle and <= ProductType.Accessory ? (int)product.Type - 1 : 4;
            ProductText = text;
            NotifyStatusChanged();
        }
        finally { applyingProduct = false; }
    }

    private void InvalidateMatchedProduct()
    {
        if (applyingProduct) return;
        Edited = true;
        if (ProductId != null)
        {
            ProductId = null;
            OriginalProductAlias = "";
            ManuallySelected = false;
            ProductText = "资料已改，请重选或入库时新建";
        }
        RefreshSuggestedAlias();
        NotifyStatusChanged();
    }

    private void NotifyStatusChanged()
    {
        OnPropertyChanged(nameof(HasHint));
        OnPropertyChanged(nameof(NeedsAttention));
        OnPropertyChanged(nameof(StatusBadge));
        OnPropertyChanged(nameof(StatusPrimary));
        OnPropertyChanged(nameof(StatusSecondary));
    }

    public void StepQuantity(int delta)
    {
        var current = IntegerInput.TryParse(QuantityText.Trim(), 0, out var v) ? v : 0;
        var next = Math.Max(0, current + delta);
        QuantityText = next.ToString(CultureInfo.InvariantCulture);
    }

    partial void OnNameChanged(string value) { InvalidateMatchedProduct(); }
    partial void OnSpecChanged(string value) { InvalidateMatchedProduct(); }
    partial void OnColorChanged(string value) { InvalidateMatchedProduct(); }
    partial void OnCodeChanged(string value) { InvalidateMatchedProduct(); }
    partial void OnAliasChanged(string value)
    {
        if (!applyingProduct && !updatingAliasAutomatically) AliasEdited = true;
        NotifyStatusChanged();
    }
    partial void OnQuantityTextChanged(string value) { if (!applyingProduct) Edited = true; NotifyStatusChanged(); }
    partial void OnHintChanged(string value) { NotifyStatusChanged(); }
    partial void OnProductTextChanged(string value) { NotifyStatusChanged(); }
    partial void OnTypeIndexChanged(int value)
    {
        InvalidateMatchedProduct();
        OnPropertyChanged(nameof(TypeName));
    }
}

public sealed class PhotoPurchaseWindow : Window
{
    private static readonly HttpClient RecognitionHttpClient = new(new SocketsHttpHandler { UseProxy = false, AllowAutoRedirect = false }) { Timeout = Timeout.InfiniteTimeSpan };
    private readonly StockService service;
    private readonly ObservableCollection<ReviewRow> rows = [];
    private readonly Image image = new() { Stretch = Stretch.Fill };
    private readonly Canvas overlay = new() { Background = Brushes.Transparent };
    private readonly Border imageHost = new()
    {
        BorderBrush = (Brush)Application.Current.FindResource("Line"),
        BorderThickness = new(1),
        CornerRadius = new(8),
        Background = Brushes.White,
        ClipToBounds = true
    };
    private readonly TextBlock emptyImageHint = new()
    {
        Text = "把送货单照片拖到这里\n或点左上角“选照片”/“拍照”",
        FontSize = 18,
        Foreground = (Brush)Application.Current.FindResource("Muted"),
        TextAlignment = TextAlignment.Center,
        HorizontalAlignment = HorizontalAlignment.Center,
        VerticalAlignment = VerticalAlignment.Center
    };
    private readonly Border cropBanner = new()
    {
        Background = (Brush)Application.Current.FindResource("WarningSurface"),
        BorderBrush = (Brush)Application.Current.FindResource("Warning"),
        BorderThickness = new(1),
        CornerRadius = new(6),
        Padding = new(10, 6, 10, 6),
        Margin = new(0, 6, 0, 0),
        Visibility = Visibility.Collapsed
    };
    private readonly TextBlock cropBannerText = new()
    {
        FontSize = 15,
        FontWeight = FontWeights.SemiBold,
        Foreground = (Brush)Application.Current.FindResource("Warning"),
        TextWrapping = TextWrapping.Wrap,
        VerticalAlignment = VerticalAlignment.Center
    };
    private readonly CheckBox confirmUpload = new()
    {
        Content = "我看过截图，只上传框里的表格",
        FontSize = 17,
        FontWeight = FontWeights.SemiBold
    };
    private readonly TextBlock status = new() { TextWrapping = TextWrapping.Wrap, FontSize = 16, Margin = new(0, 6, 0, 0) };
    private readonly TextBlock rowsSummary = new() { TextWrapping = TextWrapping.Wrap, FontSize = 16, FontWeight = FontWeights.SemiBold, VerticalAlignment = VerticalAlignment.Center };
    private readonly Button recognizeButton = new() { Content = "用千问识别（便宜）" };
    private readonly Button offlineButton = new() { Content = "本机识别（不花钱）" };
    private readonly Button upgradeButton = new() { Content = "换 DeepSeek 再认一次", Visibility = Visibility.Collapsed };
    private readonly Button cancelButton = new() { Content = "停下", Visibility = Visibility.Collapsed };
    private readonly DataGrid grid = new() { IsReadOnly = false };
    private readonly Border selectedRowCard = new()
    {
        Style = (Style)Application.Current.FindResource("Card"),
        Background = (Brush)Application.Current.FindResource("SubtleSurface"),
        Padding = new(12, 8, 12, 8),
        Margin = new(0, 8, 0, 0),
        Visibility = Visibility.Collapsed
    };
    private readonly TextBox selectedAliasBox = new() { MinHeight = 36, Height = 36, FontSize = 15, Padding = new(8, 2, 8, 2), Margin = new(0, 0, 12, 0) };
    private readonly TextBox selectedCodeBox = new() { MinHeight = 36, Height = 36, FontSize = 15, Padding = new(8, 2, 8, 2), Width = 150, Margin = new(0, 0, 12, 0) };
    private readonly TextBlock selectedStatusText = new() { FontSize = 14, Foreground = (Brush)Application.Current.FindResource("Muted"), VerticalAlignment = VerticalAlignment.Center, TextTrimming = TextTrimming.CharacterEllipsis };
    private readonly Border selectedHintBanner = new()
    {
        Background = (Brush)Application.Current.FindResource("WarningSurface"),
        BorderBrush = (Brush)Application.Current.FindResource("Warning"),
        BorderThickness = new(1),
        CornerRadius = new(6),
        Padding = new(10, 6, 10, 6),
        Margin = new(0, 8, 0, 0),
        Visibility = Visibility.Collapsed
    };
    private readonly TextBlock selectedHintText = new()
    {
        FontSize = 14,
        FontWeight = FontWeights.SemiBold,
        Foreground = (Brush)Application.Current.FindResource("Warning"),
        TextWrapping = TextWrapping.Wrap
    };
    private bool syncingSelectedBar;
    private BitmapSource? bitmap;
    private BitmapSource? originalBitmap;
    private readonly string workDirectory = Path.Combine(DataPaths.TempDirectoryFromEnvironment(), "stock-recognition", Guid.NewGuid().ToString("N"));
    private readonly List<string> photoPaths = [];
    private readonly HashSet<string> recognizedKeys = [];
    private readonly List<ReviewRow> lastPhotoRows = [];
    private string lastStyle = "";
    private int lastPreparedSegmentCount;
    private CancellationTokenSource? recognizing;
    public bool Committed { get; private set; }
    private enum CropMode { None, Box, Quad }
    private CropMode cropMode;
    private Point dragStart;
    private readonly List<Point> quadPoints = [];
    private Rectangle? dragRect;

    public PhotoPurchaseWindow(StockService service)
    {
        this.service = service;
        Title = "拍照进货"; Width = 1360; Height = 760; MinWidth = 980; MinHeight = 600;
        WindowStartupLocation = WindowStartupLocation.CenterScreen; AllowDrop = true;
        Drop += OnDrop; DragOver += (_, e) => e.Effects = DragDropEffects.Copy;
        Closed += (_, _) =>
        {
            UiSettings.AllowColumnSortChanged -= OnAllowColumnSortChanged;
            recognizing?.Cancel();
            recognizing?.Dispose();
            recognizing = null;
            try { if (Directory.Exists(workDirectory)) Directory.Delete(workDirectory, true); } catch { }
        };
        rows.CollectionChanged += (_, e) =>
        {
            if (e.NewItems != null)
                foreach (ReviewRow item in e.NewItems) item.PropertyChanged += OnRowPropertyChanged;
            if (e.OldItems != null)
                foreach (ReviewRow item in e.OldItems) item.PropertyChanged -= OnRowPropertyChanged;
            UpdateRowsSummary();
        };
        var root = new Grid { Margin = new(14) };
        root.ColumnDefinitions.Add(new() { Width = new(38, GridUnitType.Star) }); // 图片约38%
        root.ColumnDefinitions.Add(new() { Width = new(62, GridUnitType.Star) }); // 填写约62%
        root.Children.Add(BuildLeft()); root.Children.Add(BuildRight());
        Grid.SetColumn(root.Children[1], 1);
        Content = root;
        SyncDefaultRecognizeButton();
        UpdateRowsSummary();
        status.Text = "第 1 步：选一张送货单照片，或把照片拖到这里；也可以点“拍照”。";
    }

    private void OnRowPropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (e.PropertyName is nameof(ReviewRow.QuantityText) or nameof(ReviewRow.NeedsAttention) or nameof(ReviewRow.IsChecked))
            UpdateRowsSummary();
        if (sender is ReviewRow changed && ReferenceEquals(changed, grid.SelectedItem) &&
            e.PropertyName is nameof(ReviewRow.Alias) or nameof(ReviewRow.Code) or nameof(ReviewRow.Hint) or nameof(ReviewRow.ProductText) or nameof(ReviewRow.StatusBadge))
            SyncSelectedRowBar();
    }

    private void UpdateRowsSummary()
    {
        if (rows.Count == 0) { rowsSummary.Text = "还没有货品行，先识别或点“补一行”。"; return; }
        long totalQty = 0;
        foreach (var r in rows)
            if (IntegerInput.TryParse(r.QuantityText.Trim(), 0, out var q)) totalQty += q;
        var needCount = rows.Count(r => r.NeedsAttention);
        var uncheckedCount = rows.Count(r => r.Original != null && !r.IsChecked);
        if (needCount > 0)
            rowsSummary.Text = $"共 {rows.Count} 行，合计 {totalQty} 件（{needCount} 行带提醒或没选好，已用浅黄标出）";
        else if (uncheckedCount > 0)
            rowsSummary.Text = $"共 {rows.Count} 行，合计 {totalQty} 件（还有 {uncheckedCount} 行识别结果待勾选「已核对」）";
        else
            rowsSummary.Text = $"共 {rows.Count} 行，合计 {totalQty} 件，全部核对完成，可以点“确认入库”。";
    }

    private Shared.RecognitionProviderKind PreferredProvider() =>
        RecognitionSettings.Load(service.DataDirectory).DefaultProvider == "DeepSeek"
            ? Shared.RecognitionProviderKind.DeepSeek
            : Shared.RecognitionProviderKind.Qwen;

    private void SyncDefaultRecognizeButton()
    {
        recognizeButton.Content = PreferredProvider() == Shared.RecognitionProviderKind.DeepSeek
            ? "用 DeepSeek 识别（当前默认）"
            : "用千问识别（便宜）";
    }

    private UIElement BuildLeft()
    {
        var panel = new DockPanel { Margin = new(0, 0, 12, 0) };
        var topCard = new Border { Style = (Style)Application.Current.FindResource("Card"), Padding = new(10, 8, 10, 2), Margin = new(0, 0, 0, 8) };
        var topDock = new DockPanel();
        var settingsBtn = Button("识别设置", (_, _) => ShowSettings());
        settingsBtn.Margin = new(0, 0, 0, 6);
        DockPanel.SetDock(settingsBtn, Dock.Right);
        topDock.Children.Add(settingsBtn);
        var topLeft = new WrapPanel();
        topLeft.Children.Add(Button("选照片", OnPick));
        topLeft.Children.Add(Button("拍照", OnCamera));
        topDock.Children.Add(topLeft);
        topCard.Child = topDock;
        DockPanel.SetDock(topCard, Dock.Top); panel.Children.Add(topCard);

        var bottomCard = new Border { Style = (Style)Application.Current.FindResource("Card"), Padding = new(12, 10, 12, 10), Margin = new(0, 8, 0, 0) };
        var bottom = new StackPanel();
        var crop = new WrapPanel();
        crop.Children.Add(Button("框选裁剪", (_, _) => StartCrop(CropMode.Box, "请在照片上按住左键拖出一个框，只框住表格。")));
        crop.Children.Add(Button("四角校正", (_, _) => StartCrop(CropMode.Quad, "请依次点表格的：左上 → 右上 → 右下 → 左下 四个角。")));
        crop.Children.Add(Button("旋转 90°", (_, _) => { if (bitmap != null) SetBitmap(ImagePrep.Rotate90(bitmap)); }));
        crop.Children.Add(Button("恢复原图", (_, _) => { if (originalBitmap != null) { SetBitmap(originalBitmap); status.Text = "已恢复原图。"; } }));
        bottom.Children.Add(crop);

        var confirmCard = new Border
        {
            Background = (Brush)Application.Current.FindResource("HoverSurface"),
            BorderBrush = (Brush)Application.Current.FindResource("Line"),
            BorderThickness = new(1),
            CornerRadius = new(8),
            Padding = new(10, 8, 10, 8),
            Margin = new(0, 4, 0, 8),
            Child = confirmUpload
        };
        bottom.Children.Add(confirmCard);

        var actions = new WrapPanel();
        recognizeButton.Style = (Style)Application.Current.FindResource("Primary");
        recognizeButton.Click += async (_, _) => await RecognizeAsync(PreferredProvider(), replaceLast: false);
        offlineButton.Click += async (_, _) => await RecognizeOfflineAsync();
        upgradeButton.Click += OnUpgrade;
        cancelButton.Style = (Style)Application.Current.FindResource("SoftDanger");
        cancelButton.Click += (_, _) => recognizing?.Cancel();
        actions.Children.Add(recognizeButton);
        actions.Children.Add(offlineButton);
        actions.Children.Add(upgradeButton);
        actions.Children.Add(cancelButton);
        bottom.Children.Add(actions);
        bottom.Children.Add(status);
        bottomCard.Child = bottom;
        DockPanel.SetDock(bottomCard, Dock.Bottom); panel.Children.Add(bottomCard);

        var cropBannerDock = new DockPanel();
        var exitCrop = new Button { Content = "退出框选", MinHeight = 34, Padding = new(10, 4, 10, 4), Margin = new(8, 0, 0, 0), FontSize = 14 };
        exitCrop.Click += (_, _) => CancelCrop("已退出框选。");
        DockPanel.SetDock(exitCrop, Dock.Right);
        cropBannerDock.Children.Add(exitCrop);
        cropBannerDock.Children.Add(cropBannerText);
        cropBanner.Child = cropBannerDock;
        DockPanel.SetDock(cropBanner, Dock.Top); panel.Children.Add(cropBanner);

        var canvasHost = new Canvas();
        canvasHost.Children.Add(image); canvasHost.Children.Add(overlay);
        var hostGrid = new Grid();
        hostGrid.Children.Add(canvasHost);
        hostGrid.Children.Add(emptyImageHint);
        imageHost.Child = hostGrid;
        imageHost.SizeChanged += (_, _) => FitImage();
        overlay.MouseLeftButtonDown += OnOverlayDown;
        overlay.MouseMove += OnOverlayMove;
        overlay.MouseLeftButtonUp += OnOverlayUp;
        panel.Children.Add(imageHost);
        return panel;
    }

    private UIElement BuildRight()
    {
        var panel = new DockPanel();
        var topCard = new Border { Style = (Style)Application.Current.FindResource("Card"), Padding = new(12, 10, 12, 4), Margin = new(0, 0, 0, 8) };
        var topStack = new StackPanel();
        topStack.Children.Add(new TextBlock
        {
            Text = "对照左边照片逐行核对：点一下数量直接改或按 - / +，漏了点“补一行”，多余点“删这行”。重复的货品各占一行，最后点“确认入库”才增加库存。",
            TextWrapping = TextWrapping.Wrap, FontSize = 16, Foreground = (Brush)Application.Current.FindResource("Muted"), Margin = new(0, 0, 0, 8)
        });
        var tools = new WrapPanel();
        tools.Children.Add(Button("补一行", (_, _) => rows.Add(new ReviewRow { PhotoIndex = Math.Max(0, photoPaths.Count - 1) })));
        var deleteBtn = Button("删这行", (_, _) => { if (grid.SelectedItem is ReviewRow row) rows.Remove(row); else status.Text = "先点选要删的那一行。"; });
        deleteBtn.Style = (Style)Application.Current.FindResource("SoftDanger");
        tools.Children.Add(deleteBtn);
        tools.Children.Add(Button("选已有货品", OnPickProduct));
        tools.Children.Add(Button("按这行新建货品", OnCreateProduct));
        var checkAllBtn = Button("全部标为已核对", OnMarkCleanRowsChecked);
        checkAllBtn.Style = (Style)Application.Current.FindResource("Primary");
        tools.Children.Add(checkAllBtn);
        topStack.Children.Add(tools);
        topCard.Child = topStack;
        DockPanel.SetDock(topCard, Dock.Top); panel.Children.Add(topCard);

        var bottomCard = new Border { Style = (Style)Application.Current.FindResource("Card"), Padding = new(12, 10, 12, 10), Margin = new(0, 8, 0, 0) };
        var bottomDock = new DockPanel();
        var actionButtons = new StackPanel { Orientation = Orientation.Horizontal };
        var commit = Button("确认入库", OnCommit);
        commit.Style = (Style)Application.Current.FindResource("SuccessButton");
        commit.Margin = new(8, 0, 8, 0);
        commit.Padding = new(22, 10, 22, 10);
        var cancelWin = Button("取消（不入库）", (_, _) => Close());
        cancelWin.Margin = new(0);
        actionButtons.Children.Add(commit);
        actionButtons.Children.Add(cancelWin);
        DockPanel.SetDock(actionButtons, Dock.Right);
        bottomDock.Children.Add(actionButtons);
        bottomDock.Children.Add(rowsSummary);
        bottomCard.Child = bottomDock;
        DockPanel.SetDock(bottomCard, Dock.Bottom); panel.Children.Add(bottomCard);

        var selectedBar = BuildSelectedRowBar();
        DockPanel.SetDock(selectedBar, Dock.Bottom); panel.Children.Add(selectedBar);

        ConfigureGrid();
        panel.Children.Add(grid);
        return panel;
    }

    private Border BuildSelectedRowBar()
    {
        var stack = new StackPanel();
        var rowGrid = new Grid();
        rowGrid.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        rowGrid.ColumnDefinitions.Add(new() { Width = new(1.6, GridUnitType.Star) });
        rowGrid.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        rowGrid.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        rowGrid.ColumnDefinitions.Add(new() { Width = new(1.0, GridUnitType.Star) });

        var aliasLabel = new TextBlock { Text = "俗名（店里叫法）：", FontSize = 14, FontWeight = FontWeights.SemiBold, VerticalAlignment = VerticalAlignment.Center, Margin = new(0, 0, 6, 0) };
        Grid.SetColumn(aliasLabel, 0);
        selectedAliasBox.ToolTip = "如：路行M3 亮红 带尾箱、60V22A 铅酸电池；随时可改，不影响原单身份";
        selectedAliasBox.TextChanged += (_, _) =>
        {
            if (syncingSelectedBar || grid.SelectedItem is not ReviewRow r) return;
            syncingSelectedBar = true;
            try { r.Alias = selectedAliasBox.Text; }
            finally { syncingSelectedBar = false; }
        };
        Grid.SetColumn(selectedAliasBox, 1);

        var codeLabel = new TextBlock { Text = "编码：", FontSize = 14, FontWeight = FontWeights.SemiBold, VerticalAlignment = VerticalAlignment.Center, Margin = new(0, 0, 6, 0) };
        Grid.SetColumn(codeLabel, 2);
        selectedCodeBox.TextChanged += (_, _) =>
        {
            if (syncingSelectedBar || grid.SelectedItem is not ReviewRow r) return;
            syncingSelectedBar = true;
            try { r.Code = selectedCodeBox.Text; }
            finally { syncingSelectedBar = false; }
        };
        Grid.SetColumn(selectedCodeBox, 3);
        Grid.SetColumn(selectedStatusText, 4);

        rowGrid.Children.Add(aliasLabel);
        rowGrid.Children.Add(selectedAliasBox);
        rowGrid.Children.Add(codeLabel);
        rowGrid.Children.Add(selectedCodeBox);
        rowGrid.Children.Add(selectedStatusText);

        selectedHintBanner.Child = selectedHintText;
        stack.Children.Add(rowGrid);
        stack.Children.Add(selectedHintBanner);
        selectedRowCard.Child = stack;
        return selectedRowCard;
    }

    private void SyncSelectedRowBar()
    {
        if (syncingSelectedBar) return;
        if (grid.SelectedItem is not ReviewRow row)
        {
            selectedRowCard.Visibility = Visibility.Collapsed;
            return;
        }
        syncingSelectedBar = true;
        try
        {
            selectedRowCard.Visibility = Visibility.Visible;
            if (selectedAliasBox.Text != row.Alias) selectedAliasBox.Text = row.Alias;
            if (selectedCodeBox.Text != row.Code) selectedCodeBox.Text = row.Code;
            selectedStatusText.Text = row.ProductText;
            selectedStatusText.ToolTip = row.ProductText;
            if (row.HasHint)
            {
                selectedHintText.Text = "提醒：" + row.Hint;
                selectedHintBanner.Visibility = Visibility.Visible;
            }
            else
            {
                selectedHintBanner.Visibility = Visibility.Collapsed;
            }
        }
        finally { syncingSelectedBar = false; }
    }

    private void ConfigureGrid()
    {
        grid.ItemsSource = rows;
        grid.MinRowHeight = 48;
        grid.RowHeight = double.NaN;
        grid.FontSize = 15;
        grid.SelectionChanged += (_, _) => SyncSelectedRowBar();

        var rowStyle = new Style(typeof(DataGridRow));
        var warnTrigger = new DataTrigger
        {
            Binding = new Binding(nameof(ReviewRow.NeedsAttention)),
            Value = true
        };
        warnTrigger.Setters.Add(new Setter(BackgroundProperty, Application.Current.FindResource("WarningSurface")));
        rowStyle.Triggers.Add(warnTrigger);
        grid.RowStyle = rowStyle;

        // 单击即进入编辑，避免父母不知道要双击两下才打得出字
        grid.PreviewMouseLeftButtonDown += OnGridSingleClickEdit;
        grid.MouseDoubleClick += (_, e) =>
        {
            if (FindVisualParent<DataGridCell>(e.OriginalSource as DependencyObject) is { Column.Header: "俗名 / 提醒" })
                OnPickProduct(this, new RoutedEventArgs());
        };

        grid.Columns.Add(BuildTypeColumn());
        grid.Columns.Add(TextColumn("名称", "Name", 1.05));
        grid.Columns.Add(TextColumn("颜色", "Color", 1.15));
        grid.Columns.Add(TextColumn("规格/型号", "Spec", 1.85));
        grid.Columns.Add(BuildQuantityColumn());
        grid.Columns.Add(BuildCheckedColumn());
        grid.Columns.Add(BuildStatusColumn());

        ApplySortSetting(UiSettings.Load(service.DataDirectory).AllowColumnSort);
        UiSettings.AllowColumnSortChanged += OnAllowColumnSortChanged;
    }

    private void OnAllowColumnSortChanged(bool allowSort) =>
        Dispatcher.Invoke(() => ApplySortSetting(allowSort));

    private void ApplySortSetting(bool allowSort)
    {
        grid.CanUserSortColumns = allowSort;
        if (!allowSort)
        {
            CollectionViewSource.GetDefaultView(grid.ItemsSource)?.SortDescriptions.Clear();
            foreach (var col in grid.Columns) col.SortDirection = null;
        }
    }

    private static DataGridTemplateColumn BuildTypeColumn()
    {
        var textFactory = new FrameworkElementFactory(typeof(TextBlock));
        textFactory.SetBinding(TextBlock.TextProperty, new Binding("TypeName"));
        textFactory.SetValue(VerticalAlignmentProperty, VerticalAlignment.Center);
        textFactory.SetValue(HorizontalAlignmentProperty, HorizontalAlignment.Center);
        textFactory.SetValue(FontSizeProperty, 15.0);
        textFactory.SetValue(FontWeightProperty, FontWeights.SemiBold);

        var comboFactory = new FrameworkElementFactory(typeof(ComboBox));
        comboFactory.SetValue(ItemsControl.ItemsSourceProperty, ReviewRow.TypeNames);
        comboFactory.SetBinding(System.Windows.Controls.Primitives.Selector.SelectedItemProperty,
            new Binding("TypeName") { UpdateSourceTrigger = UpdateSourceTrigger.PropertyChanged });
        comboFactory.SetValue(MinHeightProperty, 34.0);
        comboFactory.SetValue(HeightProperty, 34.0);
        comboFactory.SetValue(FontSizeProperty, 14.0);
        comboFactory.SetValue(PaddingProperty, new Thickness(8, 0, 26, 0));
        comboFactory.SetValue(VerticalAlignmentProperty, VerticalAlignment.Center);

        return new DataGridTemplateColumn
        {
            Header = "类型",
            SortMemberPath = nameof(ReviewRow.TypeIndex),
            Width = 94,
            CanUserResize = false,
            CellTemplate = new DataTemplate { VisualTree = textFactory },
            CellEditingTemplate = new DataTemplate { VisualTree = comboFactory }
        };
    }

    private static DataGridTemplateColumn BuildCheckedColumn()
    {
        var checkFactory = new FrameworkElementFactory(typeof(CheckBox));
        checkFactory.SetBinding(System.Windows.Controls.Primitives.ToggleButton.IsCheckedProperty,
            new Binding("IsChecked") { Mode = BindingMode.TwoWay, UpdateSourceTrigger = UpdateSourceTrigger.PropertyChanged });
        checkFactory.SetValue(HorizontalAlignmentProperty, HorizontalAlignment.Center);
        checkFactory.SetValue(VerticalAlignmentProperty, VerticalAlignment.Center);
        checkFactory.SetValue(ToolTipProperty, "对照左边照片核对无误后打勾");
        checkFactory.SetValue(CursorProperty, Cursors.Hand);
        var scale = new ScaleTransform(1.2, 1.2);
        checkFactory.SetValue(LayoutTransformProperty, scale);

        return new DataGridTemplateColumn
        {
            Header = "已核对",
            SortMemberPath = nameof(ReviewRow.IsChecked),
            Width = 84,
            CanUserResize = false,
            CellTemplate = new DataTemplate { VisualTree = checkFactory }
        };
    }

    private static DataGridTemplateColumn BuildStatusColumn()
    {
        var stackFactory = new FrameworkElementFactory(typeof(StackPanel));
        stackFactory.SetValue(VerticalAlignmentProperty, VerticalAlignment.Center);
        stackFactory.SetValue(MarginProperty, new Thickness(4, 3, 4, 3));
        stackFactory.SetBinding(ToolTipProperty, new Binding("Hint"));

        var primaryFactory = new FrameworkElementFactory(typeof(TextBlock));
        primaryFactory.SetBinding(TextBlock.TextProperty, new Binding("StatusPrimary"));
        primaryFactory.SetValue(TextBlock.FontSizeProperty, 14.0);
        primaryFactory.SetValue(TextBlock.FontWeightProperty, FontWeights.SemiBold);
        primaryFactory.SetValue(TextBlock.TextTrimmingProperty, TextTrimming.CharacterEllipsis);
        primaryFactory.SetValue(TextBlock.TextWrappingProperty, TextWrapping.NoWrap);
        var primaryStyle = new Style(typeof(TextBlock));
        primaryStyle.Setters.Add(new Setter(TextBlock.ForegroundProperty, Application.Current.FindResource("Ink")));
        primaryStyle.Triggers.Add(new DataTrigger
        {
            Binding = new Binding("HasHint"),
            Value = true,
            Setters = { new Setter(TextBlock.ForegroundProperty, Application.Current.FindResource("WarningInk")) }
        });
        primaryFactory.SetValue(StyleProperty, primaryStyle);

        var secondaryFactory = new FrameworkElementFactory(typeof(TextBlock));
        secondaryFactory.SetBinding(TextBlock.TextProperty, new Binding("StatusSecondary"));
        secondaryFactory.SetValue(TextBlock.FontSizeProperty, 12.5);
        secondaryFactory.SetValue(TextBlock.TextTrimmingProperty, TextTrimming.CharacterEllipsis);
        secondaryFactory.SetValue(MarginProperty, new Thickness(0, 2, 0, 0));
        var secondaryStyle = new Style(typeof(TextBlock));
        secondaryStyle.Setters.Add(new Setter(TextBlock.ForegroundProperty, Application.Current.FindResource("Muted")));
        secondaryStyle.Triggers.Add(new DataTrigger
        {
            Binding = new Binding("StatusBadge"),
            Value = "✓ 已有",
            Setters = { new Setter(TextBlock.ForegroundProperty, Application.Current.FindResource("SuccessInk")) }
        });
        secondaryFactory.SetValue(StyleProperty, secondaryStyle);

        stackFactory.AppendChild(primaryFactory);
        stackFactory.AppendChild(secondaryFactory);

        return new DataGridTemplateColumn
        {
            Header = "俗名 / 提醒",
            SortMemberPath = nameof(ReviewRow.StatusPrimary),
            Width = new(1.55, DataGridLengthUnitType.Star),
            CellTemplate = new DataTemplate { VisualTree = stackFactory }
        };
    }

    private DataGridTemplateColumn BuildQuantityColumn()
    {
        var panelFactory = new FrameworkElementFactory(typeof(StackPanel));
        panelFactory.SetValue(StackPanel.OrientationProperty, Orientation.Horizontal);
        panelFactory.SetValue(HorizontalAlignmentProperty, HorizontalAlignment.Center);
        panelFactory.SetValue(VerticalAlignmentProperty, VerticalAlignment.Center);

        var minusFactory = new FrameworkElementFactory(typeof(Button));
        minusFactory.SetValue(ContentProperty, "−");
        minusFactory.SetValue(MinWidthProperty, 0.0);
        minusFactory.SetValue(WidthProperty, 30.0);
        minusFactory.SetValue(MinHeightProperty, 32.0);
        minusFactory.SetValue(HeightProperty, 32.0);
        minusFactory.SetValue(PaddingProperty, new Thickness(0));
        minusFactory.SetValue(MarginProperty, new Thickness(0));
        minusFactory.SetValue(FontSizeProperty, 18.0);
        minusFactory.SetValue(FontWeightProperty, FontWeights.Bold);
        minusFactory.AddHandler(System.Windows.Controls.Primitives.ButtonBase.ClickEvent,
            new RoutedEventHandler((s, _) => { if ((s as FrameworkElement)?.DataContext is ReviewRow r) r.StepQuantity(-1); }));

        var boxFactory = new FrameworkElementFactory(typeof(TextBox));
        boxFactory.SetBinding(TextBox.TextProperty, new Binding("QuantityText") { UpdateSourceTrigger = UpdateSourceTrigger.PropertyChanged });
        boxFactory.SetValue(MinWidthProperty, 0.0);
        boxFactory.SetValue(WidthProperty, 50.0);
        boxFactory.SetValue(MinHeightProperty, 32.0);
        boxFactory.SetValue(HeightProperty, 32.0);
        boxFactory.SetValue(PaddingProperty, new Thickness(2, 0, 2, 0));
        boxFactory.SetValue(MarginProperty, new Thickness(4, 0, 4, 0));
        boxFactory.SetValue(TextBox.TextAlignmentProperty, TextAlignment.Center);
        boxFactory.SetValue(VerticalContentAlignmentProperty, VerticalAlignment.Center);
        boxFactory.SetValue(FontSizeProperty, 17.0);
        boxFactory.SetValue(FontWeightProperty, FontWeights.Bold);

        var plusFactory = new FrameworkElementFactory(typeof(Button));
        plusFactory.SetValue(ContentProperty, "+");
        plusFactory.SetValue(MinWidthProperty, 0.0);
        plusFactory.SetValue(WidthProperty, 30.0);
        plusFactory.SetValue(MinHeightProperty, 32.0);
        plusFactory.SetValue(HeightProperty, 32.0);
        plusFactory.SetValue(PaddingProperty, new Thickness(0));
        plusFactory.SetValue(MarginProperty, new Thickness(0));
        plusFactory.SetValue(FontSizeProperty, 18.0);
        plusFactory.SetValue(FontWeightProperty, FontWeights.Bold);
        plusFactory.AddHandler(System.Windows.Controls.Primitives.ButtonBase.ClickEvent,
            new RoutedEventHandler((s, _) => { if ((s as FrameworkElement)?.DataContext is ReviewRow r) r.StepQuantity(1); }));

        panelFactory.AppendChild(minusFactory);
        panelFactory.AppendChild(boxFactory);
        panelFactory.AppendChild(plusFactory);

        return new DataGridTemplateColumn
        {
            Header = "数量",
            SortMemberPath = nameof(ReviewRow.QuantitySortKey),
            Width = 126,
            CanUserResize = false,
            CellTemplate = new DataTemplate { VisualTree = panelFactory }
        };
    }

    private void OnGridSingleClickEdit(object sender, MouseButtonEventArgs e)
    {
        if (FindVisualParent<System.Windows.Controls.Primitives.ButtonBase>(e.OriginalSource as DependencyObject) != null) return;
        if (FindVisualParent<TextBox>(e.OriginalSource as DependencyObject) != null) return;
        if (FindVisualParent<CheckBox>(e.OriginalSource as DependencyObject) != null) return;
        var cell = FindVisualParent<DataGridCell>(e.OriginalSource as DependencyObject);
        if (cell == null || cell.IsEditing || cell.IsReadOnly) return;
        if (cell.Column is DataGridTemplateColumn && cell.Column.Header as string != "类型") return;
        if (!cell.IsFocused) cell.Focus();
        grid.BeginEdit(e);
    }

    private static T? FindVisualParent<T>(DependencyObject? child) where T : DependencyObject
    {
        while (child != null)
        {
            if (child is T target) return target;
            child = VisualTreeHelper.GetParent(child);
        }
        return null;
    }

    private static DataGridTextColumn TextColumn(string header, string path, double star)
    {
        var elementStyle = new Style(typeof(TextBlock));
        elementStyle.Setters.Add(new Setter(VerticalAlignmentProperty, VerticalAlignment.Center));
        elementStyle.Setters.Add(new Setter(TextBlock.TextWrappingProperty, TextWrapping.Wrap));
        elementStyle.Setters.Add(new Setter(TextBlock.PaddingProperty, new Thickness(4, 6, 4, 6)));
        elementStyle.Setters.Add(new Setter(TextBlock.FontSizeProperty, 15.0));

        var editStyle = new Style(typeof(TextBox));
        editStyle.Setters.Add(new Setter(MinHeightProperty, 34.0));
        editStyle.Setters.Add(new Setter(PaddingProperty, new Thickness(6, 4, 6, 4)));
        editStyle.Setters.Add(new Setter(FontSizeProperty, 15.0));
        editStyle.Setters.Add(new Setter(VerticalContentAlignmentProperty, VerticalAlignment.Center));

        return new DataGridTextColumn
        {
            Header = header,
            Binding = new Binding(path) { UpdateSourceTrigger = UpdateSourceTrigger.PropertyChanged },
            Width = new(star, DataGridLengthUnitType.Star),
            ElementStyle = elementStyle,
            EditingElementStyle = editStyle
        };
    }
    private static Button Button(string text, RoutedEventHandler click)
    { var button = new Button { Content = text }; button.Click += click; return button; }

    private void OnPick(object sender, RoutedEventArgs e)
    {
        var dialog = new Microsoft.Win32.OpenFileDialog { Filter = "照片|*.jpg;*.jpeg;*.png", Title = "选送货单照片" };
        if (dialog.ShowDialog(this) == true) LoadPhoto(dialog.FileName);
    }
    private async void OnCamera(object sender, RoutedEventArgs e)
    {
        try { if (await CameraCapture.CaptureAsync(this) is { } path) LoadPhoto(path); }
        catch (Exception) { status.Text = "摄像头没打开。可以改用“选照片”，或先用手机拍好再发到电脑。"; }
    }
    private void OnDrop(object sender, DragEventArgs e)
    {
        if (e.Data.GetData(DataFormats.FileDrop) is string[] files && files.Length > 0) LoadPhoto(files[0]);
    }
    private void LoadPhoto(string path)
    {
        try
        {
            if (Path.GetExtension(path).ToLowerInvariant() is not (".jpg" or ".jpeg" or ".png"))
            { status.Text = "只能用 JPG 或 PNG 照片。"; return; }
            originalBitmap = ImagePrep.Load(path);
            SetBitmap(originalBitmap);
            status.Text = "第 2 步：如果照片周围有无关杂物，点“框选裁剪”框住表格；然后勾选“我看过截图”再点识别。";
        }
        catch (FileNotFoundException) { status.Text = "找不到这张照片文件了，请重新选一张。"; }
        catch (UnauthorizedAccessException) { status.Text = "没有权限读取这张照片，请先复制到桌面或图片文件夹再选。"; }
        catch (InvalidDataException ex) { status.Text = $"这张照片内容有问题，打不开（{ex.Message}），请换一张。"; }
        catch (Exception ex) when (ex is NotSupportedException or FileFormatException) { status.Text = "这张照片格式不对或文件损坏，打不开，请换一张 JPG 或 PNG 照片。"; }
        catch (Exception ex) { status.Text = $"这张照片打不开，请换一张。（错误：{ex.GetType().Name}：{ex.Message}）"; }
    }
    private void SetBitmap(BitmapSource source)
    {
        bitmap = source; image.Source = source;
        emptyImageHint.Visibility = Visibility.Collapsed;
        confirmUpload.IsChecked = false; // 裁剪/旋转后重新确认截图范围
        CancelCrop(null);
        FitImage();
    }
    private void FitImage()
    {
        if (bitmap == null || imageHost.ActualWidth < 10) return;
        var scale = Math.Min(imageHost.ActualWidth / bitmap.PixelWidth, imageHost.ActualHeight / bitmap.PixelHeight);
        var w = bitmap.PixelWidth * scale; var h = bitmap.PixelHeight * scale;
        image.Width = overlay.Width = w; image.Height = overlay.Height = h;
        Canvas.SetLeft(image, (imageHost.ActualWidth - w) / 2); Canvas.SetTop(image, (imageHost.ActualHeight - h) / 2);
        Canvas.SetLeft(overlay, Canvas.GetLeft(image)); Canvas.SetTop(overlay, Canvas.GetTop(image));
    }
    private Point Normalized(Point point) => new(
        Math.Clamp(point.X / Math.Max(1, overlay.Width), 0, 1),
        Math.Clamp(point.Y / Math.Max(1, overlay.Height), 0, 1));

    private void StartCrop(CropMode mode, string message)
    {
        if (bitmap == null) { status.Text = "先选照片。"; return; }
        cropMode = mode; quadPoints.Clear(); overlay.Children.Clear(); dragRect = null;
        overlay.Cursor = Cursors.Cross;
        cropBannerText.Text = message;
        cropBanner.Visibility = Visibility.Visible;
        status.Text = message;
    }

    private void CancelCrop(string? message)
    {
        cropMode = CropMode.None; quadPoints.Clear(); overlay.Children.Clear(); dragRect = null;
        overlay.Cursor = Cursors.Arrow;
        if (overlay.IsMouseCaptured) overlay.ReleaseMouseCapture();
        cropBanner.Visibility = Visibility.Collapsed;
        if (message != null) status.Text = message;
    }

    private void OnOverlayDown(object sender, MouseButtonEventArgs e)
    {
        if (bitmap == null || cropMode == CropMode.None) return;
        var point = e.GetPosition(overlay);
        if (cropMode == CropMode.Box)
        {
            overlay.Children.Clear();
            dragStart = point;
            dragRect = new Rectangle { Stroke = Brushes.OrangeRed, StrokeThickness = 3, Fill = new SolidColorBrush(Color.FromArgb(30, 255, 69, 0)) };
            overlay.Children.Add(dragRect);
            overlay.CaptureMouse();
        }
        else
        {
            quadPoints.Add(Normalized(point));
            var dot = new Ellipse { Width = 18, Height = 18, Fill = Brushes.OrangeRed, Stroke = Brushes.White, StrokeThickness = 2 };
            Canvas.SetLeft(dot, point.X - 9); Canvas.SetTop(dot, point.Y - 9); overlay.Children.Add(dot);
            if (quadPoints.Count < 4)
            {
                var next = quadPoints.Count switch { 1 => "右上", 2 => "右下", _ => "左下" };
                var msg = $"已点 {quadPoints.Count} 个角，请继续点【{next}】角。";
                cropBannerText.Text = msg; status.Text = msg;
            }
            else
            {
                try
                {
                    SetBitmap(ImagePrep.WarpQuad(bitmap, quadPoints));
                    status.Text = "四角校正好了，勾选“我看过截图”后点识别。";
                }
                catch (BusinessException ex)
                {
                    CancelCrop(ex.Message);
                }
            }
        }
    }
    private void OnOverlayMove(object sender, MouseEventArgs e)
    {
        if (cropMode != CropMode.Box || dragRect == null || e.LeftButton != MouseButtonState.Pressed) return;
        var point = e.GetPosition(overlay);
        point.X = Math.Clamp(point.X, 0, overlay.Width);
        point.Y = Math.Clamp(point.Y, 0, overlay.Height);
        Canvas.SetLeft(dragRect, Math.Min(dragStart.X, point.X)); Canvas.SetTop(dragRect, Math.Min(dragStart.Y, point.Y));
        dragRect.Width = Math.Abs(point.X - dragStart.X); dragRect.Height = Math.Abs(point.Y - dragStart.Y);
    }
    private void OnOverlayUp(object sender, MouseButtonEventArgs e)
    {
        if (cropMode != CropMode.Box || dragRect == null || bitmap == null) return;
        if (overlay.IsMouseCaptured) overlay.ReleaseMouseCapture();
        var point = e.GetPosition(overlay);
        point.X = Math.Clamp(point.X, 0, overlay.Width);
        point.Y = Math.Clamp(point.Y, 0, overlay.Height);
        var rect = new Rect(Normalized(new(Math.Min(dragStart.X, point.X), Math.Min(dragStart.Y, point.Y))),
            Normalized(new(Math.Max(dragStart.X, point.X), Math.Max(dragStart.Y, point.Y))));
        dragRect = null;
        if (rect.Width < 0.02 || rect.Height < 0.02)
        {
            overlay.Children.Clear();
            status.Text = "框太小了，请按住左键重新拖一个大框。";
            return;
        }
        SetBitmap(ImagePrep.CropBox(bitmap, rect));
        status.Text = "裁剪好了，勾选“我看过截图”后再点识别。";
    }

    private async Task RecognizeAsync(Shared.RecognitionProviderKind provider, bool replaceLast)
    {
        if (bitmap == null) { status.Text = "先选照片。"; return; }
        if (confirmUpload.IsChecked != true)
        {
            if (!Dialogs.Confirm(this, "先确认截图范围",
                    "请看一眼左边的截图范围：只留送货单表格，不要带上客户电话、收款码等无关信息。\n\n确认没问题，再点右边按钮开始识别。",
                    "截图没问题，开始识别", "回去裁剪一下"))
            {
                status.Text = "还没开始识别。如果需要裁剪，点“框选裁剪”。";
                return;
            }
            confirmUpload.IsChecked = true;
        }
        var settings = RecognitionSettings.Load(service.DataDirectory);
        var key = provider == Shared.RecognitionProviderKind.Qwen ? settings.QwenKey : settings.DeepSeekKey;
        if (key.Length == 0)
        {
            status.Text = provider == Shared.RecognitionProviderKind.Qwen
                ? "还没填千问密钥。点“识别设置”填好（一般由家人预先填），或用“本机识别”。"
                : "还没填 DeepSeek 密钥。点“识别设置”填好，或先用千问结果手动核对。";
            ShowSettings(); return;
        }
        var prepared = ImagePrep.PrepareForUpload(bitmap, workDirectory);
        var hash = Convert.ToHexString(SHA256.HashData(prepared.Bytes));
        if (!replaceLast && recognizedKeys.Contains(hash + provider))
        { status.Text = "这张截图已经识别过了，不要重复加入。换一张照片再继续。"; return; }
        var model = provider == Shared.RecognitionProviderKind.Qwen
            ? Shared.QwenRecognitionService.Model : Shared.RecognitionConfiguration.DeepSeekModel;
        var configuration = provider == Shared.RecognitionProviderKind.Qwen
            ? new Shared.RecognitionConfiguration(provider, settings.QwenKey, settings.QwenEndpoint, settings.Workspace)
            : new Shared.RecognitionConfiguration(provider, settings.DeepSeekKey, Shared.RecognitionConfiguration.DeepSeekEndpoint);
        var plannedSegmentCount = Shared.RecognitionPolicy.PlanSegments(prepared.Bitmap.PixelWidth, prepared.Bitmap.PixelHeight).Count;
        var segments = provider == Shared.RecognitionProviderKind.DeepSeek
            ? ImagePrep.Segments(prepared.Bitmap, workDirectory) : [];
        Shared.RecognitionResult? first = null;
        recognizing?.Dispose();
        recognizing = new CancellationTokenSource();
        SetBusy(true, provider == Shared.RecognitionProviderKind.Qwen ? "千问识别中，请等一下…" : "DeepSeek 识别中，请等一下…");
        try
        {
            var orchestrator = new Shared.RecognitionOrchestrator(
                new Shared.RecognitionCache(Path.Combine(service.DataDirectory, "recognition-cache")),
                new Shared.RecognitionOptions(settings.SupplementEnabled));
            var outcome = await orchestrator.RunAsync(provider, model, prepared.Bytes, async (supplement, token) =>
            {
                var examples = supplement && first != null
                    ? service.RelevantCorrectionExamples(first.Rows.Select(r => r.Name).Concat(first.Rows.Select(r => r.MaterialCode)))
                    : null;
                var serviceProvider = Shared.RecognitionProviderFactory.Create(RecognitionHttpClient, configuration,
                    new Shared.RecognitionContext(examples, segments));
                var result = await serviceProvider.RecognizeAsync(prepared.Path, token);
                first ??= result;
                return result;
            }, service.CorrectionMemory().Any(e => e.Enabled && e.HumanConfirmed), recognizing.Token);
            recognizedKeys.Add(hash + provider);
            if (replaceLast) foreach (var row in lastPhotoRows) rows.Remove(row);
            else photoPaths.Add(prepared.Path);
            lastPhotoRows.Clear();
            lastPreparedSegmentCount = plannedSegmentCount;
            AddResultRows(outcome.Result, photoPaths.Count - 1);
            var reasons = Shared.RecognitionPolicy.UpgradeReasons(outcome.Result);
            upgradeButton.Visibility = provider == Shared.RecognitionProviderKind.Qwen && reasons.Count > 0
                ? Visibility.Visible : Visibility.Collapsed;
            upgradeButton.Content = $"换 DeepSeek 再认一次（{Shared.RecognitionPolicy.CostText(Shared.RecognitionProviderKind.DeepSeek, plannedSegmentCount)}）";
            status.Text = (outcome.FromCache ? "这张图以前识别过，直接用了旧结果，没花钱。" : "识别好了。")
                + $"共 {outcome.Result.Rows.Count} 行，请在右边对照照片核对并勾选「已核对」。"
                + (reasons.Count > 0 && provider == Shared.RecognitionProviderKind.Qwen
                    ? $"有点没认准：{string.Join("；", reasons)}。可以手动改，或点“换 DeepSeek 再认一次”。"
                    : "")
                + (outcome.Supplemented ? "（已用以前的核对记录补充一次。）" : "");
        }
        catch (OperationCanceledException) { status.Text = "已停下。照片和填写都还在。注意：刚才那次可能已经在服务商那边算费了。"; }
        catch (Exception ex) when (ex is Shared.RecognitionException or BusinessException) { status.Text = ex.Message; }
        catch (Exception) { status.Text = "识别没成功，照片和填写都还在。可以再点一次，或用本机识别、手动填写。"; }
        finally { SetBusy(false, status.Text); recognizing?.Dispose(); recognizing = null; }
    }
    private void OnUpgrade(object sender, RoutedEventArgs e)
    {
        var estimate = Shared.RecognitionPolicy.CostText(Shared.RecognitionProviderKind.DeepSeek, lastPreparedSegmentCount);
        if (Dialogs.Confirm(this, "确认换 DeepSeek 再认一次？",
                $"换 DeepSeek 再认一次，{estimate}。\n\n不会自动扣款之外的费用，认完仍要你逐行核对。确定继续吗？",
                "确认再认一次", "先不用，我自己改"))
            _ = RecognizeAsync(Shared.RecognitionProviderKind.DeepSeek, replaceLast: true);
    }
    private async Task RecognizeOfflineAsync()
    {
        if (bitmap == null) { status.Text = "先选照片。"; return; }
        var prepared = ImagePrep.PrepareForUpload(bitmap, workDirectory);
        var hash = Convert.ToHexString(SHA256.HashData(prepared.Bytes));
        if (recognizedKeys.Contains(hash + "Offline"))
        { status.Text = "这张截图已经本机识别过了，不要重复加入。"; return; }
        SetBusy(true, "本机识别中…");
        try
        {
            var result = await OfflineOcr.RecognizeAsync(prepared.Path);
            if (result.NeedsColumn)
            { status.Text = "照片里有好几列数量，本机识别分不清用哪列。请裁剪到只剩实发列，或用云端识别。"; return; }
            recognizedKeys.Add(hash + "Offline");
            photoPaths.Add(prepared.Path); lastPhotoRows.Clear();
            foreach (var row in result.Rows)
            {
                var review = new ReviewRow
                {
                    Name = row.Name, Spec = row.Spec, Color = row.Color, Code = row.MaterialCode, QuantityText = row.RawQuantity,
                    Hint = row.Warning, PhotoIndex = photoPaths.Count - 1,
                    Original = new RecognizedRow("", row.Name, row.Name, row.MaterialCode, row.Spec, row.Color, ProductType.Unknown, "", row.RawQuantity, "", "", [row.Warning])
                };
                rows.Add(review); lastPhotoRows.Add(review);
            }
            status.Text = result.Message;
        }
        catch (BusinessException ex) { status.Text = ex.Message; }
        catch (Exception) { status.Text = "本机识别没成功。可以试试云端识别，或手动填写。"; }
        finally { SetBusy(false, status.Text); }
    }
    private void AddResultRows(Shared.RecognitionResult result, int photoIndex)
    {
        var core = RecognitionMapping.Map(result);
        lastStyle = StockService.InvoiceStyle(core);
        foreach (var (shared, row) in result.Rows.Zip(core.Rows))
        {
            var match = service.MatchRecognition(row, lastStyle);
            var hints = row.Issues.Concat(
                Shared.RecognitionPolicy.QuantityWarnings(shared, result.ActualQuantityColumn)).ToList();
            if (Shared.RecognitionParser.Quantity(shared.RawQuantity, out var actualQty) && actualQty == 0)
                hints.Add("实发为 0，本次未到货，可保留 0 或删掉这行");
            foreach (var candidate in shared.QuantityCandidates.Where(c => c.Header.Contains("欠发", StringComparison.Ordinal)))
            {
                if (Shared.RecognitionParser.Quantity(candidate.Value.Trim(), out var shortageQty) && shortageQty > 0)
                {
                    hints.Add($"原单欠发 {shortageQty}，未计入本次入库");
                    break;
                }
            }
            var cleanName = ProductNameFormatter.CleanSingleLine(row.Name);
            var cleanSpec = ProductNameFormatter.CleanSingleLine(row.Spec);
            var cleanColor = ProductNameFormatter.CleanSingleLine(row.Color);
            var review = new ReviewRow
            {
                TypeIndex = row.Type == ProductType.Unknown ? 4 : (int)row.Type - 1,
                Name = cleanName, Spec = cleanSpec, Color = cleanColor, Code = row.MaterialCode,
                QuantityText = row.RawQuantity, PhotoIndex = photoIndex, Original = row,
                Hint = string.Join("；", hints.Distinct())
            };
            if (match.Selected is { } product)
                review.ApplyProduct(product, $"已匹配：{product.Display}");
            else
            {
                review.RefreshSuggestedAlias();
                if (match.Candidates.Count > 0)
                    review.ProductText = $"有 {match.Candidates.Count} 个相近货品，点“选已有货品”挑一个";
            }
            review.Edited = false;
            rows.Add(review); lastPhotoRows.Add(review);
        }
        if (grid.SelectedItem == null && rows.Count > 0) grid.SelectedIndex = 0;
        UpdateRowsSummary();
        SyncSelectedRowBar();
    }
    private void SetBusy(bool busy, string message)
    {
        recognizeButton.IsEnabled = !busy;
        offlineButton.IsEnabled = !busy;
        upgradeButton.IsEnabled = !busy;
        cancelButton.Visibility = busy ? Visibility.Visible : Visibility.Collapsed;
        status.Text = message;
    }

    private sealed class ProductPickItem(Product product, StockService service)
    {
        public string Title => product.ShortTitle;
        public string StockLine =>
            (product.FactorySummary.Length > 0 ? product.FactorySummary + "\n" : "") +
            $"仓库 {product.Warehouse} · 店面 {product.Store} · 一共 {product.Total}{product.Unit}" +
            (product.Location.Length > 0 ? $" · 放在哪：{product.Location}" : "");
        // 延迟按需解码缩略图（仅当虚拟化 ListBox 渲染到该行时触发），命中 LRU 缓存、不锁文件。
        private ProductPhotoDisplay? photo;
        public ProductPhotoDisplay Photo => photo ??= ProductPhotoLoader.Load(service, product.PhotoPath, ProductPhotoLoader.ListThumbnailWidth);
    }

    private static DataTemplate BuildProductPickTemplate()
    {
        var template = new DataTemplate(typeof(ProductPickItem));
        var grid = new FrameworkElementFactory(typeof(Grid));
        grid.SetValue(FrameworkElement.MarginProperty, new Thickness(4, 6, 4, 6));

        var colPhoto = new FrameworkElementFactory(typeof(ColumnDefinition));
        colPhoto.SetValue(ColumnDefinition.WidthProperty, GridLength.Auto);
        var colText = new FrameworkElementFactory(typeof(ColumnDefinition));
        colText.SetValue(ColumnDefinition.WidthProperty, new GridLength(1, GridUnitType.Star));
        grid.AppendChild(colPhoto);
        grid.AppendChild(colText);

        var photoBorder = new FrameworkElementFactory(typeof(Border));
        photoBorder.SetValue(Grid.ColumnProperty, 0);
        photoBorder.SetValue(FrameworkElement.WidthProperty, 96.0);
        photoBorder.SetValue(FrameworkElement.HeightProperty, 68.0);
        photoBorder.SetValue(FrameworkElement.MarginProperty, new Thickness(0, 0, 12, 0));
        photoBorder.SetValue(Border.CornerRadiusProperty, new CornerRadius(6));
        photoBorder.SetValue(Border.BorderThicknessProperty, new Thickness(1));
        photoBorder.SetValue(Border.PaddingProperty, new Thickness(2));
        photoBorder.SetResourceReference(Border.BackgroundProperty, "SubtleSurface");
        photoBorder.SetResourceReference(Border.BorderBrushProperty, "Line");

        var photoHost = new FrameworkElementFactory(typeof(Grid));
        var img = new FrameworkElementFactory(typeof(Image));
        img.SetBinding(Image.SourceProperty, new Binding("Photo.Image"));
        img.SetValue(Image.StretchProperty, Stretch.Uniform);
        img.SetBinding(UIElement.VisibilityProperty, new Binding("Photo.HasImage") { Converter = new BooleanToVisibilityConverter() });

        var label = new FrameworkElementFactory(typeof(TextBlock));
        label.SetBinding(TextBlock.TextProperty, new Binding("Photo.ShortLabel"));
        label.SetValue(TextBlock.FontSizeProperty, 12.0);
        label.SetValue(TextBlock.TextAlignmentProperty, TextAlignment.Center);
        label.SetValue(TextBlock.TextWrappingProperty, TextWrapping.Wrap);
        label.SetValue(FrameworkElement.HorizontalAlignmentProperty, HorizontalAlignment.Center);
        label.SetValue(FrameworkElement.VerticalAlignmentProperty, VerticalAlignment.Center);
        label.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        var labelStyle = new Style(typeof(TextBlock));
        labelStyle.Triggers.Add(new DataTrigger { Binding = new Binding("Photo.HasImage"), Value = true, Setters = { new Setter(UIElement.VisibilityProperty, Visibility.Collapsed) } });
        labelStyle.Triggers.Add(new DataTrigger { Binding = new Binding("Photo.IsMissing"), Value = true, Setters = { new Setter(TextBlock.ForegroundProperty, Application.Current.FindResource("WarningInk")), new Setter(TextBlock.FontWeightProperty, FontWeights.Bold) } });
        labelStyle.Triggers.Add(new DataTrigger { Binding = new Binding("Photo.IsCorrupted"), Value = true, Setters = { new Setter(TextBlock.ForegroundProperty, Application.Current.FindResource("DangerInk")), new Setter(TextBlock.FontWeightProperty, FontWeights.Bold) } });
        label.SetValue(FrameworkElement.StyleProperty, labelStyle);

        photoHost.AppendChild(img);
        photoHost.AppendChild(label);
        photoBorder.AppendChild(photoHost);
        grid.AppendChild(photoBorder);

        var textStack = new FrameworkElementFactory(typeof(StackPanel));
        textStack.SetValue(Grid.ColumnProperty, 1);
        textStack.SetValue(FrameworkElement.VerticalAlignmentProperty, VerticalAlignment.Center);

        var title = new FrameworkElementFactory(typeof(TextBlock));
        title.SetBinding(TextBlock.TextProperty, new Binding("Title"));
        title.SetValue(TextBlock.FontSizeProperty, 17.0);
        title.SetValue(TextBlock.FontWeightProperty, FontWeights.SemiBold);
        title.SetValue(TextBlock.TextWrappingProperty, TextWrapping.Wrap);

        var stock = new FrameworkElementFactory(typeof(TextBlock));
        stock.SetBinding(TextBlock.TextProperty, new Binding("StockLine"));
        stock.SetValue(TextBlock.FontSizeProperty, 15.0);
        stock.SetValue(FrameworkElement.MarginProperty, new Thickness(0, 4, 0, 0));
        stock.SetResourceReference(TextBlock.ForegroundProperty, "Muted");

        textStack.AppendChild(title);
        textStack.AppendChild(stock);
        grid.AppendChild(textStack);

        template.VisualTree = grid;
        return template;
    }

    private void OnPickProduct(object sender, RoutedEventArgs e)
    {
        if (grid.SelectedItem is not ReviewRow row) { status.Text = "先点选右边表格里的一行。"; return; }
        var search = new TextBox { Text = row.Name.Length > 0 ? row.Name : row.Spec, Margin = new(0, 0, 0, 8) };
        var list = new ListBox
        {
            Height = 380,
            FontSize = 17,
            ItemTemplate = BuildProductPickTemplate(),
            HorizontalContentAlignment = HorizontalAlignment.Stretch
        };
        VirtualizingPanel.SetIsVirtualizing(list, true);
        VirtualizingPanel.SetVirtualizationMode(list, VirtualizationMode.Recycling);
        ScrollViewer.SetCanContentScroll(list, true);
        IReadOnlyList<Product> currentItems = [];
        void Refresh()
        {
            currentItems = service.QuickProducts(search.Text, 200);
            list.ItemsSource = currentItems.Select(p => new ProductPickItem(p, service)).ToList();
            if (currentItems.Count > 0) list.SelectedIndex = 0;
        }
        search.TextChanged += (_, _) => Refresh(); Refresh();
        var panel = new StackPanel { Margin = new(16) };
        panel.Children.Add(new TextBlock { Text = "搜型号、颜色、编码、俗称或位置，对照照片双击或点“就选这个”：", FontWeight = FontWeights.SemiBold, Margin = new(0, 0, 0, 8) });
        panel.Children.Add(search); panel.Children.Add(list);
        var window = new Window { Title = "选已有货品", Width = 760, Height = 580, Owner = this, WindowStartupLocation = WindowStartupLocation.CenterOwner, Content = panel };
        WindowChromeHelper.HideMinimizeButton(window);
        var ok = new Button { Content = "就选这个", Style = (Style)Application.Current.FindResource("Primary"), IsDefault = true, Margin = new(0, 10, 8, 0) };
        var cancel = new Button { Content = "取消", IsCancel = true, Margin = new(0, 10, 0, 0) };
        ok.Click += (_, _) => window.DialogResult = list.SelectedIndex >= 0;
        list.MouseDoubleClick += (_, _) => { if (list.SelectedIndex >= 0) window.DialogResult = true; };
        var btnRow = new StackPanel { Orientation = Orientation.Horizontal };
        btnRow.Children.Add(ok); btnRow.Children.Add(cancel);
        panel.Children.Add(btnRow);
        window.Loaded += (_, _) => { search.Focus(); search.SelectAll(); };
        if (window.ShowDialog() == true && list.SelectedIndex >= 0 && list.SelectedIndex < currentItems.Count)
        {
            var product = currentItems[list.SelectedIndex];
            row.ApplyProduct(product, $"已选：{product.Display}");
            row.ManuallySelected = true;
            SyncSelectedRowBar();
        }
    }

    private void OnCreateProduct(object sender, RoutedEventArgs e)
    {
        if (grid.SelectedItem is not ReviewRow row) { status.Text = "先点选右边表格里的一行。"; return; }
        try { CreateForRow(row); SyncSelectedRowBar(); status.Text = "新货品建好了（库存还是 0，点“确认入库”后才增加）。"; }
        catch (BusinessException ex) { status.Text = ex.Message; }
    }

    private Product? FindExistingMatch(ReviewRow row)
    {
        var name = ProductNameFormatter.CleanSingleLine(row.Name);
        var spec = ProductNameFormatter.CleanSingleLine(row.Spec);
        var color = ProductNameFormatter.CleanSingleLine(row.Color);
        var code = row.Code.Trim();
        var hasStructuredAccessoryInfo = spec.Length > 0 || color.Length > 0 || code.Length > 0;
        if (row.Type == ProductType.Accessory && !hasStructuredAccessoryInfo)
        {
            if (name.Length == 0 || ProductNameFormatter.IsGenericAccessoryName(name)) return null;
            var key = Rules.Identity(name);
            return service.Products().FirstOrDefault(p => p.Type == ProductType.Accessory && !p.Complete &&
                (Rules.Identity(p.Name) == key || Rules.Identity(p.Spec) == key));
        }
        var exact = service.MatchRecognitionProducts(row.Type, name, spec, color, code);
        if (exact.Count == 1) return exact[0];
        if (code.Length > 0)
        {
            var codeKey = Rules.ExactIdentity(code);
            var byCode = service.Products().Where(p => p.Complete && p.Type == row.Type && Rules.ExactIdentity(p.MaterialCode ?? "") == codeKey).ToList();
            if (byCode.Count == 1 &&
                (name.Length == 0 || Rules.ExactIdentity(ProductNameFormatter.CleanSingleLine(byCode[0].Name)) == Rules.ExactIdentity(name)) &&
                (spec.Length == 0 || Rules.ExactIdentity(ProductNameFormatter.CleanSingleLine(byCode[0].Spec)) == Rules.ExactIdentity(spec)) &&
                (color.Length == 0 || Rules.ExactIdentity(ProductNameFormatter.CleanSingleLine(byCode[0].Color ?? "")) == Rules.ExactIdentity(color)))
                return byCode[0];
        }
        return null;
    }

    private void CreateForRow(ReviewRow row)
    {
        if (row.ProductId != null)
        {
            var cleanAlias = ProductNameFormatter.CleanSingleLine(row.Alias);
            if (row.AliasEdited && cleanAlias != row.OriginalProductAlias)
                service.UpdateProductAlias(row.ProductId.Value, cleanAlias);
            return;
        }
        if (FindExistingMatch(row) is { } existing)
        {
            var desiredAlias = row.AliasEdited ? ProductNameFormatter.CleanSingleLine(row.Alias) : "";
            row.ApplyProduct(existing, $"已有：{existing.Display}");
            if (desiredAlias.Length > 0 && desiredAlias != existing.Alias)
            {
                service.UpdateProductAlias(existing.Id, desiredAlias);
                row.Alias = desiredAlias;
            }
            return;
        }
        var key = Guid.NewGuid().ToString("N");
        var name = ProductNameFormatter.CleanSingleLine(row.Name);
        var spec = ProductNameFormatter.CleanSingleLine(row.Spec);
        var color = ProductNameFormatter.CleanSingleLine(row.Color);
        var code = row.Code.Trim();
        var hasStructuredAccessoryInfo = spec.Length > 0 || color.Length > 0 || code.Length > 0;
        if (row.Type == ProductType.Accessory && !hasStructuredAccessoryInfo)
        {
            var model = name.Length > 0 ? name : spec;
            row.ProductId = service.CreateAccessory(model, key: key);
        }
        else
        {
            if (row.Type == ProductType.Unknown) throw new BusinessException("有一行还没选类型，请先选成车、电池、充电器或配件。");
            if (name.Length == 0) throw new BusinessException("有一行还没填名称，请对照照片补上。");
            row.ProductId = service.CreateProduct(row.Type, name, spec, color, code, 0, 0, key);
        }
        var alias = ProductNameFormatter.CleanSingleLine(row.Alias);
        if (alias.Length > 0) service.UpdateProductAlias(row.ProductId.Value, alias);
        row.ManuallySelected = true;
        row.ProductText = $"新建：{service.GetProduct(row.ProductId.Value).Display}";
    }

    private void OnMarkCleanRowsChecked(object sender, RoutedEventArgs e)
    {
        if (rows.Count == 0) { status.Text = "还没有货品行，先识别或点“补一行”。"; return; }
        var marked = 0;
        var skipped = 0;
        foreach (var row in rows)
        {
            if (row.IsChecked) continue;
            if (row.NeedsAttention)
            {
                skipped++;
                continue;
            }
            row.IsChecked = true;
            marked++;
        }
        status.Text = skipped > 0
            ? $"已勾选 {marked} 行无提醒的货品；还有 {skipped} 行带浅黄提醒，请对照照片逐行检查后再手动勾选「已核对」。"
            : marked > 0
                ? $"已将 {marked} 行标为已核对，确认无误后点右下角「确认入库」。"
                : "能批量勾选的行都已经勾选好了。";
    }

    private void OnCommit(object sender, RoutedEventArgs e)
    {
        try
        {
            grid.CommitEdit(DataGridEditingUnit.Cell, true);
            grid.CommitEdit(DataGridEditingUnit.Row, true);
            var items = rows.Select(r => new PhotoReviewItem(
                r.ProductId, r.Type, r.Name, r.Spec, r.Color, r.QuantityText,
                r.Original != null, r.IsChecked, r.Hint.Trim().Length > 0)).ToArray();
            var validation = PhotoReviewRules.Validate(items);
            if (!validation.Ok)
            {
                status.Text = validation.Message;
                if (validation.FocusRowIndex is { } idx && idx >= 0 && idx < rows.Count)
                {
                    grid.SelectedItem = rows[idx];
                    grid.ScrollIntoView(rows[idx]);
                }
                return;
            }
            if (!ShowConfirmPurchaseDialog(rows)) return;
            foreach (var row in rows) CreateForRow(row);
            var lines = rows.Select((row, index) => new LineInput(row.ProductId!.Value, long.Parse(row.QuantityText.Trim(), CultureInfo.InvariantCulture),
                row.PhotoIndex + 1, row.Original?.OriginalOrder ?? "", row.Original?.Marker ?? "",
                row.Original?.RawUnit ?? "", row.Original?.RawName ?? "", row.Hint)).ToArray();
            var metadata = new Dictionary<string, string>();
            for (var i = 0; i < photoPaths.Count; i++)
            {
                var feedbackRows = rows.Select((row, index) => (row, index)).Where(x => x.row.PhotoIndex == i && x.row.Original != null)
                    .Select(x => new RecognitionFeedbackRow(
                        x.row.Original!.RowId.Length > 0 ? x.row.Original.RowId : $"row-{x.index + 1:D4}",
                        x.index + 1, x.row.Original,
                        x.row.IsChecked || x.row.Edited || x.row.ManuallySelected)).ToArray();
                if (feedbackRows.Length > 0)
                    metadata[photoPaths[i]] = JsonSerializer.Serialize(new { feedback = new RecognitionFeedback(lastStyle, feedbackRows) });
            }
            service.Commit(DocumentKind.Purchase, "厂家", lines, Guid.NewGuid().ToString("N"), photoPaths, metadata);
            Committed = true;
            Close();
        }
        catch (BusinessException ex) { status.Text = ex.Message; }
    }

    private bool ShowConfirmPurchaseDialog(IReadOnlyList<ReviewRow> reviewRows)
    {
        var groups = reviewRows
            .GroupBy(r => r.ProductId?.ToString(CultureInfo.InvariantCulture) ??
                          $"{r.Type}|{ProductNameFormatter.CleanSingleLine(r.Name)}|{ProductNameFormatter.CleanSingleLine(r.Spec)}|{ProductNameFormatter.CleanSingleLine(r.Color)}|{r.Code.Trim()}")
            .Select(g =>
            {
                var first = g.First();
                var qty = g.Sum(r => long.Parse(r.QuantityText.Trim(), CultureInfo.InvariantCulture));
                var existing = first.ProductId is { } id ? service.GetProduct(id) : null;
                var type = existing?.Type ?? first.Type;
                var name = ProductNameFormatter.CleanSingleLine(existing?.Name ?? first.Name);
                var spec = ProductNameFormatter.CleanSingleLine(existing?.Spec ?? first.Spec);
                var color = ProductNameFormatter.CleanSingleLine(existing?.Color ?? first.Color);
                var code = ProductNameFormatter.CleanSingleLine(existing?.MaterialCode ?? first.Code);
                var alias = ProductNameFormatter.CleanSingleLine(first.AliasEdited ? first.Alias : (existing?.HasAlias == true ? existing.Alias : first.Alias));
                var title = alias.Length > 0 ? alias : ProductNameFormatter.CompactTitle(type, name, spec, color);
                var detail = ProductNameFormatter.FactorySummary(name, spec, color, code, includeName: alias.Length > 0 && name.Length > 0);
                var unit = existing?.Unit ?? (type is >= ProductType.Vehicle and <= ProductType.Accessory ? Rules.Unit(type) : "件");
                return (Type: type, Title: title, Detail: detail, Color: color, Unit: unit, Quantity: qty, IsExisting: existing != null);
            })
            .ToList();

        var totalQty = groups.Sum(g => g.Quantity);
        var categoryParts = new List<string>();
        foreach (var type in new[] { ProductType.Vehicle, ProductType.Battery, ProductType.Charger, ProductType.Accessory, ProductType.Unknown })
        {
            var matched = groups.Where(g => g.Type == type && g.Quantity > 0).ToList();
            if (matched.Count == 0) continue;
            var label = type == ProductType.Unknown ? "其他" : Rules.TypeName(type);
            var unit = matched[0].Unit;
            categoryParts.Add($"{label} {matched.Sum(g => g.Quantity)} {unit}");
        }

        var root = new DockPanel { Margin = new(16) };

        var headerCard = new Border
        {
            Style = (Style)Application.Current.FindResource("Card"),
            Padding = new(16, 12, 16, 12),
            Margin = new(0, 0, 0, 10)
        };
        var headerStack = new StackPanel();
        headerStack.Children.Add(new TextBlock
        {
            Text = "最后确认：把这些货记进库存？",
            FontSize = 20,
            FontWeight = FontWeights.Bold
        });
        headerStack.Children.Add(new TextBlock
        {
            Text = $"共 {groups.Count} 项，合计 {totalQty} 件" + (categoryParts.Count > 0 ? $"（{string.Join(" · ", categoryParts)}）" : ""),
            FontSize = 15,
            FontWeight = FontWeights.SemiBold,
            Foreground = (Brush)Application.Current.FindResource("Accent"),
            TextWrapping = TextWrapping.Wrap,
            Margin = new(0, 6, 0, 0)
        });
        headerCard.Child = headerStack;
        DockPanel.SetDock(headerCard, Dock.Top);
        root.Children.Add(headerCard);

        var footerCard = new Border
        {
            Style = (Style)Application.Current.FindResource("Card"),
            Background = (Brush)Application.Current.FindResource("SubtleSurface"),
            Padding = new(16, 12, 16, 12),
            Margin = new(0, 10, 0, 0)
        };
        var footerDock = new DockPanel();
        var btnRow = new StackPanel { Orientation = Orientation.Horizontal };
        var backBtn = new Button { Content = "再检查一下", IsCancel = true, IsDefault = true, Margin = new(0, 0, 10, 0) };
        var okBtn = new Button
        {
            Content = "确认入库",
            Style = (Style)Application.Current.FindResource("SuccessButton"),
            IsDefault = false,
            Margin = new(0),
            Padding = new(24, 10, 24, 10)
        };
        btnRow.Children.Add(backBtn);
        btnRow.Children.Add(okBtn);
        DockPanel.SetDock(btnRow, Dock.Right);
        footerDock.Children.Add(btnRow);
        footerDock.Children.Add(new TextBlock
        {
            Text = "点错了之后可以在「查单据」里作废这张单。",
            FontSize = 14,
            Foreground = (Brush)Application.Current.FindResource("Muted"),
            VerticalAlignment = VerticalAlignment.Center,
            TextWrapping = TextWrapping.Wrap
        });
        footerCard.Child = footerDock;
        DockPanel.SetDock(footerCard, Dock.Bottom);
        root.Children.Add(footerCard);

        var listHost = new Border
        {
            Background = (Brush)Application.Current.FindResource("Surface"),
            BorderBrush = (Brush)Application.Current.FindResource("Line"),
            BorderThickness = new(1),
            CornerRadius = new(10),
            Padding = new(6, 4, 6, 4)
        };
        var listStack = new StackPanel();
        var colHeader = new Grid { Margin = new(10, 6, 10, 6) };
        colHeader.ColumnDefinitions.Add(new() { Width = new(66) });
        colHeader.ColumnDefinitions.Add(new() { Width = new(1, GridUnitType.Star) });
        colHeader.ColumnDefinitions.Add(new() { Width = new(130) });
        colHeader.ColumnDefinitions.Add(new() { Width = new(56) });
        colHeader.ColumnDefinitions.Add(new() { Width = new(96) });
        void AddHeader(string text, int col, TextAlignment align = TextAlignment.Left)
        {
            var tb = new TextBlock { Text = text, FontSize = 13, FontWeight = FontWeights.Bold, Foreground = (Brush)Application.Current.FindResource("Muted"), TextAlignment = align };
            Grid.SetColumn(tb, col);
            colHeader.Children.Add(tb);
        }
        AddHeader("类型", 0);
        AddHeader("货品 / 原厂规格", 1);
        AddHeader("颜色", 2);
        AddHeader("建档", 3, TextAlignment.Center);
        AddHeader("入库数量", 4, TextAlignment.Right);

        var listDock = new DockPanel();
        DockPanel.SetDock(colHeader, Dock.Top);
        listDock.Children.Add(colHeader);
        listDock.Children.Add(new Border { Height = 1, Background = (Brush)Application.Current.FindResource("Line"), Margin = new(6, 0, 6, 2) });
        DockPanel.SetDock(listDock.Children[^1], Dock.Top);

        for (var i = 0; i < groups.Count; i++)
        {
            var g = groups[i];
            var rowBorder = new Border
            {
                Background = i % 2 == 1 ? (Brush)Application.Current.FindResource("ZebraSurface") : Brushes.Transparent,
                BorderBrush = new SolidColorBrush(Color.FromRgb(0xED, 0xF1, 0xF7)),
                BorderThickness = new(0, 0, 0, i == groups.Count - 1 ? 0 : 1),
                Padding = new(10, 8, 10, 8)
            };
            var rowGrid = new Grid();
            rowGrid.ColumnDefinitions.Add(new() { Width = new(66) });
            rowGrid.ColumnDefinitions.Add(new() { Width = new(1, GridUnitType.Star) });
            rowGrid.ColumnDefinitions.Add(new() { Width = new(130) });
            rowGrid.ColumnDefinitions.Add(new() { Width = new(56) });
            rowGrid.ColumnDefinitions.Add(new() { Width = new(96) });

            var (tagBg, tagFg) = g.Type switch
            {
                ProductType.Vehicle => ("#EBF5FF", "#1D4ED8"),
                ProductType.Battery => ("#EAF7F0", "#14532D"),
                ProductType.Charger => ("#FFF4DE", "#9A5B00"),
                ProductType.Accessory => ("#F3E8FF", "#6B21A8"),
                _ => ("#E2E8F0", "#475569")
            };
            var tag = new Border
            {
                Background = (Brush)new BrushConverter().ConvertFromString(tagBg)!,
                CornerRadius = new(5),
                Padding = new(6, 2, 6, 2),
                HorizontalAlignment = HorizontalAlignment.Left,
                VerticalAlignment = VerticalAlignment.Center,
                Child = new TextBlock
                {
                    Text = g.Type == ProductType.Unknown ? "其他" : Rules.TypeName(g.Type),
                    FontSize = 13,
                    FontWeight = FontWeights.Bold,
                    Foreground = (Brush)new BrushConverter().ConvertFromString(tagFg)!
                }
            };
            Grid.SetColumn(tag, 0);

            var nameStack = new StackPanel { VerticalAlignment = VerticalAlignment.Center, Margin = new(0, 0, 10, 0) };
            nameStack.Children.Add(new TextBlock
            {
                Text = g.Title,
                FontSize = 15,
                FontWeight = FontWeights.SemiBold,
                TextWrapping = TextWrapping.Wrap
            });
            if (g.Detail.Length > 0)
                nameStack.Children.Add(new TextBlock
                {
                    Text = g.Detail,
                    FontSize = 12.5,
                    Foreground = (Brush)Application.Current.FindResource("Muted"),
                    TextWrapping = TextWrapping.Wrap,
                    Margin = new(0, 2, 0, 0)
                });
            Grid.SetColumn(nameStack, 1);

            var colorText = new TextBlock
            {
                Text = DocumentDisplay.ColorText(g.Color),
                FontSize = 13.5,
                Foreground = DocumentDisplay.HasColor(g.Color)
                    ? (Brush)Application.Current.FindResource("Ink")
                    : (Brush)Application.Current.FindResource("Muted"),
                VerticalAlignment = VerticalAlignment.Center,
                TextWrapping = TextWrapping.Wrap,
                Margin = new(0, 0, 8, 0)
            };
            Grid.SetColumn(colorText, 2);

            var flag = new Border
            {
                Background = g.IsExisting
                    ? (Brush)Application.Current.FindResource("SuccessSurface")
                    : (Brush)Application.Current.FindResource("HoverSurface"),
                CornerRadius = new(5),
                Padding = new(6, 2, 6, 2),
                HorizontalAlignment = HorizontalAlignment.Center,
                VerticalAlignment = VerticalAlignment.Center,
                Child = new TextBlock
                {
                    Text = g.IsExisting ? "已有" : "新建",
                    FontSize = 12,
                    FontWeight = FontWeights.Bold,
                    Foreground = g.IsExisting
                        ? (Brush)Application.Current.FindResource("SuccessInk")
                        : (Brush)Application.Current.FindResource("Accent")
                }
            };
            Grid.SetColumn(flag, 3);

            var qtyText = new TextBlock
            {
                Text = $"+{g.Quantity} {g.Unit}",
                FontSize = 17,
                FontWeight = FontWeights.Bold,
                Foreground = (Brush)Application.Current.FindResource("SuccessInk"),
                TextAlignment = TextAlignment.Right,
                VerticalAlignment = VerticalAlignment.Center
            };
            Grid.SetColumn(qtyText, 4);

            rowGrid.Children.Add(tag);
            rowGrid.Children.Add(nameStack);
            rowGrid.Children.Add(colorText);
            rowGrid.Children.Add(flag);
            rowGrid.Children.Add(qtyText);
            rowBorder.Child = rowGrid;
            listStack.Children.Add(rowBorder);
        }

        listDock.Children.Add(new ScrollViewer
        {
            Content = listStack,
            MaxHeight = 420,
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
            HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled
        });
        listHost.Child = listDock;
        root.Children.Add(listHost);

        var window = new Window
        {
            Title = "确认入库清单",
            Width = 820,
            MaxHeight = 680,
            SizeToContent = SizeToContent.Height,
            Owner = this,
            WindowStartupLocation = WindowStartupLocation.CenterOwner,
            Content = root
        };
        WindowChromeHelper.HideMinimizeButton(window);
        backBtn.Click += (_, _) => window.DialogResult = false;
        okBtn.Click += (_, _) => window.DialogResult = true;
        window.Loaded += (_, _) => backBtn.Focus();
        return window.ShowDialog() == true;
    }

    private void ShowSettings()
    {
        var settings = RecognitionSettings.Load(service.DataDirectory);
        var panel = new StackPanel { Margin = new(18) };
        TextBlock Label(string text) => new() { Text = text, Margin = new(0, 10, 0, 4), FontSize = 17, FontWeight = FontWeights.SemiBold };
        var qwenKey = new PasswordBox { Password = settings.QwenKey };
        var deepSeekKey = new PasswordBox { Password = settings.DeepSeekKey };
        var endpoint = new TextBox { Text = settings.QwenEndpoint };
        var workspace = new TextBox { Text = settings.Workspace };
        var supplement = new CheckBox
        {
            Content = "识别不全时自动再补充一次（会多花一次的钱，默认关）",
            IsChecked = settings.SupplementEnabled, Margin = new(0, 14, 0, 0)
        };
        panel.Children.Add(new TextBlock
        {
            Text = "这里一般由家人预先填好，平时不用动。密钥只加密存在这台电脑上。",
            TextWrapping = TextWrapping.Wrap, FontSize = 17, Foreground = (Brush)Application.Current.FindResource("Muted")
        });
        panel.Children.Add(Label("千问密钥（默认识别，便宜）")); panel.Children.Add(qwenKey);
        panel.Children.Add(Label("DeepSeek 密钥（认不准时再用）")); panel.Children.Add(deepSeekKey);
        panel.Children.Add(Label("千问服务地址")); panel.Children.Add(endpoint);
        panel.Children.Add(Label("千问业务空间（没有就空着）")); panel.Children.Add(workspace);
        panel.Children.Add(supplement);
        var cache = new Shared.RecognitionCache(Path.Combine(service.DataDirectory, "recognition-cache"));
        var clear = new Button { Content = $"清除识别缓存（现在有 {cache.Count} 张，清除后同图要重新花钱识别）", Margin = new(0, 14, 0, 0) };
        clear.Click += (_, _) => { cache.Clear(); clear.Content = "缓存已清除（现在有 0 张）"; };
        panel.Children.Add(clear);
        var window = new Window { Title = "识别设置", Width = 620, MaxHeight = 650, SizeToContent = SizeToContent.Height, Owner = this, WindowStartupLocation = WindowStartupLocation.CenterOwner, Content = new ScrollViewer { Content = panel, VerticalScrollBarVisibility = ScrollBarVisibility.Auto } };
        WindowChromeHelper.HideMinimizeButton(window);
        var save = new Button { Content = "保存", Style = (Style)Application.Current.FindResource("Primary"), IsDefault = true, Margin = new(0, 16, 8, 0) };
        var cancel = new Button { Content = "取消", IsCancel = true, Margin = new(0, 16, 0, 0) };
        save.Click += (_, _) =>
        {
            settings.QwenKey = qwenKey.Password.Trim(); settings.DeepSeekKey = deepSeekKey.Password.Trim();
            settings.QwenEndpoint = endpoint.Text.Trim(); settings.Workspace = workspace.Text.Trim();
            settings.SupplementEnabled = supplement.IsChecked == true;
            try { settings.Save(service.DataDirectory); SyncDefaultRecognizeButton(); window.DialogResult = true; }
            catch (BusinessException ex) { MessageBox.Show(window, ex.Message, "提醒"); }
        };
        var row = new StackPanel { Orientation = Orientation.Horizontal };
        row.Children.Add(save); row.Children.Add(cancel);
        panel.Children.Add(row);
        window.ShowDialog();
    }
}
