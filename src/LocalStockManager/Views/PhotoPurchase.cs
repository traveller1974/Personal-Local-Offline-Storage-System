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
    [ObservableProperty] private string _quantityText = "";
    [ObservableProperty] private bool _isChecked;
    [ObservableProperty] private string _hint = "";
    [ObservableProperty] private string _productText = "还没选货品";
    private bool applyingProduct;
    public long? ProductId { get; set; }
    public bool Edited { get; set; }
    public bool ManuallySelected { get; set; }
    public int PhotoIndex { get; set; }
    public RecognizedRow? Original { get; set; }

    public string TypeName
    {
        get => TypeNames[TypeIndex];
        set { var i = Array.IndexOf(TypeNames, value); if (i >= 0) TypeIndex = i; }
    }
    public ProductType Type => TypeIndex is >= 0 and <= 3 ? (ProductType)(TypeIndex + 1) : ProductType.Unknown;

    public bool NeedsAttention =>
        Type == ProductType.Unknown ||
        !IntegerInput.TryParse(QuantityText.Trim(), 0, out _) ||
        (ProductId == null && Name.Trim().Length == 0 && !(Type == ProductType.Accessory && Spec.Trim().Length > 0)) ||
        Hint.Length > 0;

    public void ApplyProduct(Product product, string text)
    {
        applyingProduct = true;
        try
        {
            ProductId = product.Id;
            Name = product.Name;
            Spec = product.Spec;
            Color = product.Color ?? "";
            Code = product.MaterialCode ?? "";
            TypeIndex = product.Type is >= ProductType.Vehicle and <= ProductType.Accessory ? (int)product.Type - 1 : 4;
            ProductText = text;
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
            ManuallySelected = false;
            ProductText = "资料已改，请重选或入库时新建";
        }
    }

    public void StepQuantity(int delta)
    {
        var current = IntegerInput.TryParse(QuantityText.Trim(), 0, out var v) ? v : 0;
        var next = Math.Max(0, current + delta);
        QuantityText = next.ToString(CultureInfo.InvariantCulture);
    }

    partial void OnNameChanged(string value) { InvalidateMatchedProduct(); OnPropertyChanged(nameof(NeedsAttention)); }
    partial void OnSpecChanged(string value) { InvalidateMatchedProduct(); OnPropertyChanged(nameof(NeedsAttention)); }
    partial void OnColorChanged(string value) { InvalidateMatchedProduct(); }
    partial void OnCodeChanged(string value) { InvalidateMatchedProduct(); }
    partial void OnQuantityTextChanged(string value) { if (!applyingProduct) Edited = true; OnPropertyChanged(nameof(NeedsAttention)); }
    partial void OnHintChanged(string value) { OnPropertyChanged(nameof(NeedsAttention)); }
    partial void OnProductTextChanged(string value) { OnPropertyChanged(nameof(NeedsAttention)); }
    partial void OnTypeIndexChanged(int value)
    {
        InvalidateMatchedProduct();
        OnPropertyChanged(nameof(TypeName));
        OnPropertyChanged(nameof(NeedsAttention));
    }
}

public sealed class PhotoPurchaseWindow : Window
{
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
    private BitmapSource? bitmap;
    private BitmapSource? originalBitmap;
    private readonly string workDirectory = Path.Combine(DataPaths.TempDirectoryFromEnvironment(), "stock-recognition", Guid.NewGuid().ToString("N"));
    private readonly List<string> photoPaths = [];
    private readonly HashSet<string> recognizedKeys = [];
    private readonly List<ReviewRow> lastPhotoRows = [];
    private string lastStyle = "";
    private int lastPreparedSegmentCount;
    private CancellationTokenSource? recognizing;
    private enum CropMode { None, Box, Quad }
    private CropMode cropMode;
    private Point dragStart;
    private readonly List<Point> quadPoints = [];
    private Rectangle? dragRect;

    public PhotoPurchaseWindow(StockService service)
    {
        this.service = service;
        Title = "拍照进货"; Width = 1220; Height = 700; MinWidth = 960; MinHeight = 560;
        WindowStartupLocation = WindowStartupLocation.CenterOwner; AllowDrop = true;
        Drop += OnDrop; DragOver += (_, e) => e.Effects = DragDropEffects.Copy;
        Closed += (_, _) =>
        {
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
        root.ColumnDefinitions.Add(new() { Width = new(2, GridUnitType.Star) }); // 图片约40%
        root.ColumnDefinitions.Add(new() { Width = new(3, GridUnitType.Star) }); // 填写约60%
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
        var cancelWin = Button("取消（不入库）", (_, _) => DialogResult = false);
        cancelWin.Margin = new(0);
        actionButtons.Children.Add(commit);
        actionButtons.Children.Add(cancelWin);
        DockPanel.SetDock(actionButtons, Dock.Right);
        bottomDock.Children.Add(actionButtons);
        bottomDock.Children.Add(rowsSummary);
        bottomCard.Child = bottomDock;
        DockPanel.SetDock(bottomCard, Dock.Bottom); panel.Children.Add(bottomCard);

        ConfigureGrid();
        panel.Children.Add(grid);
        return panel;
    }

    private void ConfigureGrid()
    {
        grid.ItemsSource = rows;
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
            if (FindVisualParent<DataGridCell>(e.OriginalSource as DependencyObject) is { Column.Header: "货品" or "提醒" })
                OnPickProduct(this, new RoutedEventArgs());
        };

        grid.Columns.Add(new DataGridComboBoxColumn
        {
            Header = "类型",
            ItemsSource = ReviewRow.TypeNames,
            SelectedItemBinding = new Binding("TypeName") { UpdateSourceTrigger = UpdateSourceTrigger.PropertyChanged },
            // 下拉框统一美化后箭头区变宽，列宽跟着放宽，「充电器」三个字不被箭头挤掉
            Width = 124
        });
        grid.Columns.Add(TextColumn("名称", "Name", 1.3));
        grid.Columns.Add(TextColumn("规格/型号", "Spec", 1.7));
        grid.Columns.Add(TextColumn("颜色", "Color", 0.9));
        grid.Columns.Add(TextColumn("编码", "Code", 1.0));
        grid.Columns.Add(BuildQuantityColumn());
        grid.Columns.Add(new DataGridCheckBoxColumn { Header = "已核对", Binding = new Binding("IsChecked"), Width = 76 });
        grid.Columns.Add(new DataGridTextColumn { Header = "货品", Binding = new Binding("ProductText"), IsReadOnly = true, Width = new(1.4, DataGridLengthUnitType.Star) });
        grid.Columns.Add(new DataGridTextColumn { Header = "提醒", Binding = new Binding("Hint"), IsReadOnly = true, Width = new(1.5, DataGridLengthUnitType.Star) });
    }

    private DataGridTemplateColumn BuildQuantityColumn()
    {
        var panelFactory = new FrameworkElementFactory(typeof(StackPanel));
        panelFactory.SetValue(StackPanel.OrientationProperty, Orientation.Horizontal);
        panelFactory.SetValue(HorizontalAlignmentProperty, HorizontalAlignment.Center);
        panelFactory.SetValue(VerticalAlignmentProperty, VerticalAlignment.Center);

        var minusFactory = new FrameworkElementFactory(typeof(Button));
        minusFactory.SetValue(ContentProperty, "-");
        minusFactory.SetValue(WidthProperty, 34.0);
        minusFactory.SetValue(MinHeightProperty, 36.0);
        minusFactory.SetValue(PaddingProperty, new Thickness(0));
        minusFactory.SetValue(MarginProperty, new Thickness(0, 0, 4, 0));
        minusFactory.SetValue(FontWeightProperty, FontWeights.Bold);
        minusFactory.AddHandler(System.Windows.Controls.Primitives.ButtonBase.ClickEvent,
            new RoutedEventHandler((s, _) => { if ((s as FrameworkElement)?.DataContext is ReviewRow r) r.StepQuantity(-1); }));

        var boxFactory = new FrameworkElementFactory(typeof(TextBox));
        boxFactory.SetBinding(TextBox.TextProperty, new Binding("QuantityText") { UpdateSourceTrigger = UpdateSourceTrigger.PropertyChanged });
        boxFactory.SetValue(WidthProperty, 64.0);
        boxFactory.SetValue(MinHeightProperty, 36.0);
        boxFactory.SetValue(PaddingProperty, new Thickness(4, 2, 4, 2));
        boxFactory.SetValue(TextBox.TextAlignmentProperty, TextAlignment.Center);
        boxFactory.SetValue(FontSizeProperty, 18.0);
        boxFactory.SetValue(FontWeightProperty, FontWeights.Bold);

        var plusFactory = new FrameworkElementFactory(typeof(Button));
        plusFactory.SetValue(ContentProperty, "+");
        plusFactory.SetValue(WidthProperty, 34.0);
        plusFactory.SetValue(MinHeightProperty, 36.0);
        plusFactory.SetValue(PaddingProperty, new Thickness(0));
        plusFactory.SetValue(MarginProperty, new Thickness(4, 0, 0, 0));
        plusFactory.SetValue(FontWeightProperty, FontWeights.Bold);
        plusFactory.AddHandler(System.Windows.Controls.Primitives.ButtonBase.ClickEvent,
            new RoutedEventHandler((s, _) => { if ((s as FrameworkElement)?.DataContext is ReviewRow r) r.StepQuantity(1); }));

        panelFactory.AppendChild(minusFactory);
        panelFactory.AppendChild(boxFactory);
        panelFactory.AppendChild(plusFactory);

        return new DataGridTemplateColumn
        {
            Header = "数量",
            Width = 152,
            CellTemplate = new DataTemplate { VisualTree = panelFactory }
        };
    }

    private void OnGridSingleClickEdit(object sender, MouseButtonEventArgs e)
    {
        if (FindVisualParent<System.Windows.Controls.Primitives.ButtonBase>(e.OriginalSource as DependencyObject) != null) return;
        if (FindVisualParent<TextBox>(e.OriginalSource as DependencyObject) != null) return;
        var cell = FindVisualParent<DataGridCell>(e.OriginalSource as DependencyObject);
        if (cell == null || cell.IsEditing || cell.IsReadOnly) return;
        if (cell.Column is DataGridTemplateColumn) return;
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

    private static DataGridTextColumn TextColumn(string header, string path, double star) => new()
    { Header = header, Binding = new Binding(path) { UpdateSourceTrigger = UpdateSourceTrigger.PropertyChanged }, Width = new(star, DataGridLengthUnitType.Star) };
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
        catch (Exception) { status.Text = "这张照片打不开，请换一张。"; }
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
                using var client = new HttpClient();
                var serviceProvider = Shared.RecognitionProviderFactory.Create(client, configuration,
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
            var review = new ReviewRow
            {
                TypeIndex = row.Type == ProductType.Unknown ? 4 : (int)row.Type - 1,
                Name = row.Name, Spec = row.Spec, Color = row.Color, Code = row.MaterialCode,
                QuantityText = row.RawQuantity, PhotoIndex = photoIndex, Original = row,
                Hint = string.Join("；", row.Issues.Concat(
                    Shared.RecognitionPolicy.QuantityWarnings(shared, result.ActualQuantityColumn)).Distinct())
            };
            if (match.Selected is { } product)
                review.ApplyProduct(product, $"已匹配：{product.Display}");
            else if (match.Candidates.Count > 0)
                review.ProductText = $"有 {match.Candidates.Count} 个相近货品，点“选已有货品”挑一个";
            review.Edited = false;
            rows.Add(review); lastPhotoRows.Add(review);
        }
        UpdateRowsSummary();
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
        public string Title => product.Display;
        public string StockLine =>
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
        }
    }

    private void OnCreateProduct(object sender, RoutedEventArgs e)
    {
        if (grid.SelectedItem is not ReviewRow row) { status.Text = "先点选右边表格里的一行。"; return; }
        try { CreateForRow(row); status.Text = "新货品建好了（库存还是 0，点“确认入库”后才增加）。"; }
        catch (BusinessException ex) { status.Text = ex.Message; }
    }

    private Product? FindExistingMatch(ReviewRow row)
    {
        if (row.Type == ProductType.Accessory)
        {
            var model = row.Name.Trim().Length > 0 ? row.Name.Trim() : row.Spec.Trim();
            if (model.Length == 0) return null;
            var key = Rules.Identity(model);
            return service.Products().FirstOrDefault(p => p.Type == ProductType.Accessory &&
                (Rules.Identity(p.Name) == key || Rules.Identity(p.Spec) == key));
        }
        var exact = service.MatchRecognitionProducts(row.Type, row.Name.Trim(), row.Spec.Trim(), row.Color.Trim(), row.Code.Trim());
        return exact.Count == 1 ? exact[0] : null;
    }

    private void CreateForRow(ReviewRow row)
    {
        if (row.ProductId != null) return;
        if (FindExistingMatch(row) is { } existing)
        {
            row.ApplyProduct(existing, $"已有：{existing.Display}");
            return;
        }
        var key = Guid.NewGuid().ToString("N");
        if (row.Type == ProductType.Accessory)
        {
            var model = row.Name.Trim().Length > 0 ? row.Name.Trim() : row.Spec.Trim(); // 配件允许只有型号
            row.ProductId = service.CreateAccessory(model, key: key);
        }
        else
        {
            if (row.Type == ProductType.Unknown) throw new BusinessException("有一行还没选类型，请先选成车、电池、充电器或配件。");
            if (row.Name.Trim().Length == 0) throw new BusinessException("有一行还没填名称，请对照照片补上。");
            row.ProductId = service.CreateProduct(row.Type, row.Name.Trim(), row.Spec.Trim(),
                row.Color.Trim(), row.Code.Trim(), 0, 0, key);
        }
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
            var summary = string.Join("\n", rows.GroupBy(r => r.ProductId?.ToString() ?? $"{r.Type}|{r.Name.Trim()}|{r.Spec.Trim()}|{r.Color.Trim()}|{r.Code.Trim()}")
                .Select(g => $"· {(g.First().ProductId is { } id ? service.GetProduct(id).Display : $"{ReviewRow.TypeNames[g.First().TypeIndex]} {g.First().Name} {g.First().Spec} {g.First().Color}")} × {g.Sum(r => long.Parse(r.QuantityText.Trim(), CultureInfo.InvariantCulture))}"));
            if (!Dialogs.Confirm(this, "最后确认：把这些货记进库存？",
                    $"确认入库吗？库存会增加：\n\n{summary}\n\n点错了之后可以作废这张单。",
                    "确认入库", "再检查一下")) return;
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
            DialogResult = true;
        }
        catch (BusinessException ex) { status.Text = ex.Message; }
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
