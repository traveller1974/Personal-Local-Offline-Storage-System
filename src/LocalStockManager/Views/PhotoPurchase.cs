using System.Collections.ObjectModel;
using System.IO;
using System.Net.Http;
using Path = System.IO.Path;
using System.Security.Cryptography;
using System.Text.Json;
using System.Windows;
using System.Windows.Controls;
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
/// 默认千问（便宜），置信不足只提示、经确认才升级 DeepSeek 并明示预估费用，禁止静默切换。待 Windows 验收。</summary>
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
    partial void OnNameChanged(string value) => Edited = true;
    partial void OnSpecChanged(string value) => Edited = true;
    partial void OnColorChanged(string value) => Edited = true;
    partial void OnCodeChanged(string value) => Edited = true;
    partial void OnQuantityTextChanged(string value) => Edited = true;
    partial void OnTypeIndexChanged(int value) { Edited = true; OnPropertyChanged(nameof(TypeName)); }
}

public sealed class PhotoPurchaseWindow : Window
{
    private readonly StockService service;
    private readonly ObservableCollection<ReviewRow> rows = [];
    private readonly Image image = new() { Stretch = Stretch.Fill };
    private readonly Canvas overlay = new() { Background = Brushes.Transparent };
    private readonly Border imageHost = new() { BorderBrush = Brushes.Gray, BorderThickness = new(1), Background = Brushes.White };
    private readonly CheckBox confirmUpload = new() { Content = "我看过截图，只上传框里的表格", FontSize = 18, Margin = new(0, 8, 0, 8) };
    private readonly TextBlock status = new() { TextWrapping = TextWrapping.Wrap, FontSize = 17, Margin = new(0, 8, 0, 0) };
    private readonly Button recognizeButton = new() { Content = "用千问识别（便宜）" };
    private readonly Button upgradeButton = new() { Content = "换 DeepSeek 再认一次", Visibility = Visibility.Collapsed };
    private readonly Button cancelButton = new() { Content = "停下", Visibility = Visibility.Collapsed };
    private readonly DataGrid grid = new() { IsReadOnly = false };
    private BitmapSource? bitmap;
    private BitmapSource? originalBitmap;
    private string workDirectory = Path.Combine(Path.GetTempPath(), "stock-recognition");
    private readonly List<string> photoPaths = [];
    private readonly HashSet<string> recognizedKeys = [];
    private readonly List<ReviewRow> lastPhotoRows = [];
    private string lastStyle = "";
    private CancellationTokenSource? recognizing;
    private enum CropMode { None, Box, Quad }
    private CropMode cropMode;
    private Point dragStart;
    private readonly List<Point> quadPoints = [];
    private Rectangle? dragRect;

    public PhotoPurchaseWindow(StockService service)
    {
        this.service = service;
        Title = "照片进货"; Width = 1280; Height = 820; MinWidth = 1000; MinHeight = 640;
        WindowStartupLocation = WindowStartupLocation.CenterOwner; AllowDrop = true;
        Drop += OnDrop; DragOver += (_, e) => e.Effects = DragDropEffects.Copy;
        var root = new Grid { Margin = new(14) };
        root.ColumnDefinitions.Add(new() { Width = new(2, GridUnitType.Star) }); // 图片约40%
        root.ColumnDefinitions.Add(new() { Width = new(3, GridUnitType.Star) }); // 填写约60%
        root.Children.Add(BuildLeft()); root.Children.Add(BuildRight());
        Grid.SetColumn(root.Children[1], 1);
        Content = root;
        status.Text = "先选一张送货单照片，或把照片拖到这个窗口里。也可以点“拍照”。";
    }

    private UIElement BuildLeft()
    {
        var panel = new DockPanel { Margin = new(0, 0, 12, 0) };
        var top = new WrapPanel();
        top.Children.Add(Button("选照片", OnPick));
        top.Children.Add(Button("拍照", OnCamera));
        top.Children.Add(Button("识别设置", (_, _) => ShowSettings()));
        DockPanel.SetDock(top, Dock.Top); panel.Children.Add(top);
        var bottom = new StackPanel();
        var crop = new WrapPanel();
        crop.Children.Add(Button("框选裁剪", (_, _) => StartCrop(CropMode.Box, "在照片上拖一个框，只框住表格。")));
        crop.Children.Add(Button("四角校正", (_, _) => StartCrop(CropMode.Quad, "依次点表格的左上、右上、右下、左下四个角。")));
        crop.Children.Add(Button("旋转", (_, _) => { if (bitmap != null) SetBitmap(ImagePrep.Rotate90(bitmap)); }));
        crop.Children.Add(Button("恢复原图", (_, _) => { if (originalBitmap != null) SetBitmap(originalBitmap); }));
        bottom.Children.Add(crop); bottom.Children.Add(confirmUpload);
        var actions = new WrapPanel();
        recognizeButton.Style = (Style)Application.Current.FindResource("Primary");
        recognizeButton.Click += async (_, _) => await RecognizeAsync(Shared.RecognitionProviderKind.Qwen, replaceLast: false);
        upgradeButton.Click += OnUpgrade;
        cancelButton.Click += (_, _) => recognizing?.Cancel();
        actions.Children.Add(recognizeButton);
        actions.Children.Add(Button("本机识别（不花钱）", async (_, _) => await RecognizeOfflineAsync()));
        actions.Children.Add(upgradeButton); actions.Children.Add(cancelButton);
        bottom.Children.Add(actions); bottom.Children.Add(status);
        DockPanel.SetDock(bottom, Dock.Bottom); panel.Children.Add(bottom);
        var canvasHost = new Canvas();
        canvasHost.Children.Add(image); canvasHost.Children.Add(overlay);
        imageHost.Child = canvasHost;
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
        var hint = new TextBlock
        {
            Text = "对照左边照片逐行核对：数量不对直接改，漏了点“补一行”，多余点“删这行”。“已核对”可勾可不勾。重复的货品各占一行。最后点“确认入库”才增加库存。",
            TextWrapping = TextWrapping.Wrap, FontSize = 17, Margin = new(0, 0, 0, 8)
        };
        DockPanel.SetDock(hint, Dock.Top); panel.Children.Add(hint);
        var tools = new WrapPanel();
        tools.Children.Add(Button("补一行", (_, _) => rows.Add(new ReviewRow { PhotoIndex = photoPaths.Count })));
        tools.Children.Add(Button("删这行", (_, _) => { if (grid.SelectedItem is ReviewRow row) rows.Remove(row); }));
        tools.Children.Add(Button("选已有货品", OnPickProduct));
        tools.Children.Add(Button("按这行新建货品", OnCreateProduct));
        DockPanel.SetDock(tools, Dock.Top); panel.Children.Add(tools);
        var bottom = new WrapPanel { Margin = new(0, 10, 0, 0) };
        var commit = Button("确认入库", OnCommit);
        commit.Style = (Style)Application.Current.FindResource("Primary");
        bottom.Children.Add(commit);
        bottom.Children.Add(Button("取消（不入库）", (_, _) => DialogResult = false));
        DockPanel.SetDock(bottom, Dock.Bottom); panel.Children.Add(bottom);
        grid.ItemsSource = rows;
        grid.Columns.Add(new DataGridComboBoxColumn { Header = "类型", ItemsSource = ReviewRow.TypeNames, SelectedItemBinding = new System.Windows.Data.Binding("TypeName"), Width = 100 });
        grid.Columns.Add(TextColumn("名称", "Name", 1.4));
        grid.Columns.Add(TextColumn("规格/型号", "Spec", 1.8));
        grid.Columns.Add(TextColumn("颜色", "Color", 1));
        grid.Columns.Add(TextColumn("编码", "Code", 1.1));
        grid.Columns.Add(TextColumn("数量", "QuantityText", 0.8));
        grid.Columns.Add(new DataGridCheckBoxColumn { Header = "已核对", Binding = new System.Windows.Data.Binding("IsChecked"), Width = 80 });
        grid.Columns.Add(new DataGridTextColumn { Header = "货品", Binding = new System.Windows.Data.Binding("ProductText"), IsReadOnly = true, Width = new(1.4, DataGridLengthUnitType.Star) });
        grid.Columns.Add(new DataGridTextColumn { Header = "提醒", Binding = new System.Windows.Data.Binding("Hint"), IsReadOnly = true, Width = new(1.6, DataGridLengthUnitType.Star) });
        panel.Children.Add(grid);
        return panel;
    }
    private static DataGridTextColumn TextColumn(string header, string path, double star) => new()
    { Header = header, Binding = new System.Windows.Data.Binding(path), Width = new(star, DataGridLengthUnitType.Star) };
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
        catch (Exception) { status.Text = "摄像头没打开。可以改用“选照片”，或先用手机拍好再传到电脑。"; }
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
            status.Text = "照片打开了。把表格框好，勾选“我看过截图”，再点识别。";
        }
        catch (Exception) { status.Text = "这张照片打不开，请换一张。"; }
    }
    private void SetBitmap(BitmapSource source)
    {
        bitmap = source; image.Source = source;
        confirmUpload.IsChecked = false; // 裁剪/旋转后重新确认截图范围
        cropMode = CropMode.None; quadPoints.Clear(); overlay.Children.Clear();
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
        cropMode = mode; quadPoints.Clear(); overlay.Children.Clear(); status.Text = message;
    }
    private void OnOverlayDown(object sender, MouseButtonEventArgs e)
    {
        if (bitmap == null || cropMode == CropMode.None) return;
        var point = e.GetPosition(overlay);
        if (cropMode == CropMode.Box)
        {
            dragStart = point;
            dragRect = new Rectangle { Stroke = Brushes.OrangeRed, StrokeThickness = 3 };
            overlay.Children.Add(dragRect);
        }
        else
        {
            quadPoints.Add(Normalized(point));
            var dot = new Ellipse { Width = 16, Height = 16, Fill = Brushes.OrangeRed };
            Canvas.SetLeft(dot, point.X - 8); Canvas.SetTop(dot, point.Y - 8); overlay.Children.Add(dot);
            status.Text = quadPoints.Count < 4 ? $"已点 {quadPoints.Count} 个角，继续点下一个。" : "四角校正好了，勾选确认后再识别。";
            if (quadPoints.Count == 4) SetBitmap(ImagePrep.WarpQuad(bitmap, quadPoints));
        }
    }
    private void OnOverlayMove(object sender, MouseEventArgs e)
    {
        if (cropMode != CropMode.Box || dragRect == null || e.LeftButton != MouseButtonState.Pressed) return;
        var point = e.GetPosition(overlay);
        Canvas.SetLeft(dragRect, Math.Min(dragStart.X, point.X)); Canvas.SetTop(dragRect, Math.Min(dragStart.Y, point.Y));
        dragRect.Width = Math.Abs(point.X - dragStart.X); dragRect.Height = Math.Abs(point.Y - dragStart.Y);
    }
    private void OnOverlayUp(object sender, MouseButtonEventArgs e)
    {
        if (cropMode != CropMode.Box || dragRect == null || bitmap == null) return;
        var point = e.GetPosition(overlay);
        var rect = new Rect(Normalized(new(Math.Min(dragStart.X, point.X), Math.Min(dragStart.Y, point.Y))),
            Normalized(new(Math.Max(dragStart.X, point.X), Math.Max(dragStart.Y, point.Y))));
        dragRect = null;
        if (rect.Width < 0.02 || rect.Height < 0.02) { status.Text = "框太小了，请重新拖一个大框。"; return; }
        SetBitmap(ImagePrep.CropBox(bitmap, rect));
        status.Text = "裁剪好了，勾选确认后再识别。";
    }

    private async Task RecognizeAsync(Shared.RecognitionProviderKind provider, bool replaceLast)
    {
        if (bitmap == null) { status.Text = "先选照片。"; return; }
        if (confirmUpload.IsChecked != true) { status.Text = "先看一眼截图，勾选“我看过截图”再识别。只会上传框里的表格。"; return; }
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
        var segments = provider == Shared.RecognitionProviderKind.DeepSeek
            ? ImagePrep.Segments(prepared.Bitmap, workDirectory) : [];
        Shared.RecognitionResult? first = null;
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
            AddResultRows(outcome.Result, photoPaths.Count - 1);
            var reasons = Shared.RecognitionPolicy.UpgradeReasons(outcome.Result);
            upgradeButton.Visibility = provider == Shared.RecognitionProviderKind.Qwen && reasons.Count > 0
                ? Visibility.Visible : Visibility.Collapsed;
            upgradeButton.Content = $"换 DeepSeek 再认一次（{Shared.RecognitionPolicy.CostText(Shared.RecognitionProviderKind.DeepSeek, segments.Count)}）";
            status.Text = (outcome.FromCache ? "这张图以前识别过，直接用了旧结果，没花钱。" : "识别好了。")
                + $"共 {outcome.Result.Rows.Count} 行，请对照照片核对。"
                + (reasons.Count > 0 && provider == Shared.RecognitionProviderKind.Qwen
                    ? $"有点没认准：{string.Join("；", reasons)}。可以手动改，或点“换 DeepSeek 再认一次”。"
                    : "")
                + (outcome.Supplemented ? "（已用以前的核对记录补充一次。）" : "");
        }
        catch (OperationCanceledException) { status.Text = "已停下。照片和填写都还在。注意：刚才那次可能已经在服务商那边算费了。"; }
        catch (Exception ex) when (ex is Shared.RecognitionException or BusinessException) { status.Text = ex.Message; }
        catch (Exception) { status.Text = "识别没成功，照片和填写都还在。可以再点一次，或用本机识别、手动填写。"; }
        finally { SetBusy(false, status.Text); recognizing = null; }
    }
    private void OnUpgrade(object sender, RoutedEventArgs e)
    {
        var estimate = Shared.RecognitionPolicy.CostText(Shared.RecognitionProviderKind.DeepSeek);
        if (MessageBox.Show(this, $"换 DeepSeek 再认一次，{estimate}。\n不会自动扣款之外的费用，认完仍要你核对。继续吗？",
                "确认再识别", MessageBoxButton.OKCancel, MessageBoxImage.Question) == MessageBoxResult.OK)
            _ = RecognizeAsync(Shared.RecognitionProviderKind.DeepSeek, replaceLast: true);
    }
    private async Task RecognizeOfflineAsync()
    {
        if (bitmap == null) { status.Text = "先选照片。"; return; }
        var prepared = ImagePrep.PrepareForUpload(bitmap, workDirectory);
        SetBusy(true, "本机识别中…");
        try
        {
            var result = await OfflineOcr.RecognizeAsync(prepared.Path);
            if (result.NeedsColumn)
            { status.Text = "照片里有好几列数量，本机识别分不清用哪列。请裁剪到只剩实发列，或用云端识别。"; return; }
            photoPaths.Add(prepared.Path); lastPhotoRows.Clear();
            foreach (var row in result.Rows)
            {
                var review = new ReviewRow
                {
                    Name = row.Name, Spec = row.Spec, QuantityText = row.RawQuantity,
                    Hint = row.Warning, PhotoIndex = photoPaths.Count - 1,
                    Original = new RecognizedRow("", row.Name, row.Name, "", row.Spec, "", ProductType.Unknown, "", row.RawQuantity, "", "", [row.Warning])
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
            {
                review.ProductId = product.Id; review.ProductText = $"已匹配：{product.Display}";
                review.Name = product.Name; review.Spec = product.Spec;
                review.Color = product.Color ?? ""; review.Code = product.MaterialCode ?? "";
                review.TypeIndex = (int)product.Type - 1;
            }
            else if (match.Candidates.Count > 0)
                review.ProductText = $"有 {match.Candidates.Count} 个相近货品，点“选已有货品”挑一个";
            review.Edited = false;
            rows.Add(review); lastPhotoRows.Add(review);
        }
    }
    private void SetBusy(bool busy, string message)
    {
        recognizeButton.IsEnabled = !busy;
        cancelButton.Visibility = busy ? Visibility.Visible : Visibility.Collapsed;
        status.Text = message;
    }

    private void OnPickProduct(object sender, RoutedEventArgs e)
    {
        if (grid.SelectedItem is not ReviewRow row) { status.Text = "先点选一行。"; return; }
        var search = new TextBox { Text = row.Name.Length > 0 ? row.Name : row.Spec, Margin = new(0, 0, 0, 8) };
        var list = new ListBox { Height = 320, FontSize = 17 };
        void Refresh() => list.ItemsSource = service.Products(search.Text).Select(p => p.Display).ToList();
        search.TextChanged += (_, _) => Refresh(); Refresh();
        var panel = new StackPanel { Margin = new(16) };
        panel.Children.Add(new TextBlock { Text = "搜型号或颜色，选一种货：", Margin = new(0, 0, 0, 8) });
        panel.Children.Add(search); panel.Children.Add(list);
        var window = new Window { Title = "选已有货品", Width = 640, Height = 560, Owner = this, Content = panel };
        var ok = new Button { Content = "就选这个", Margin = new(0, 10, 0, 0) };
        ok.Click += (_, _) => window.DialogResult = list.SelectedIndex >= 0;
        panel.Children.Add(ok);
        if (window.ShowDialog() == true && list.SelectedIndex >= 0)
        {
            var product = service.Products(search.Text)[list.SelectedIndex];
            row.ProductId = product.Id; row.ManuallySelected = true;
            row.ProductText = $"已选：{product.Display}";
            row.Name = product.Name; row.Spec = product.Spec; row.Color = product.Color ?? "";
            row.Code = product.MaterialCode ?? ""; row.TypeIndex = (int)product.Type - 1;
        }
    }
    private void OnCreateProduct(object sender, RoutedEventArgs e)
    {
        if (grid.SelectedItem is not ReviewRow row) { status.Text = "先点选一行。"; return; }
        try { CreateForRow(row); status.Text = "新货品建好了（库存还是 0，确认入库后才增加）。"; }
        catch (BusinessException ex) { status.Text = ex.Message; }
    }
    private void CreateForRow(ReviewRow row)
    {
        if (row.ProductId != null) return;
        var key = Guid.NewGuid().ToString("N");
        if (row.Type == ProductType.Accessory)
        {
            var model = row.Name.Length > 0 ? row.Name : row.Spec; // 配件允许只有型号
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

    private void OnCommit(object sender, RoutedEventArgs e)
    {
        try
        {
            if (rows.Count == 0) { status.Text = "还没有货品行，先识别或点“补一行”。"; return; }
            foreach (var row in rows)
            {
                if (!IntegerInput.TryParse(row.QuantityText.Trim(), 0, out _))
                { status.Text = $"有一行数量“{row.QuantityText}”不对，请填整数（可以填 0）。"; grid.SelectedItem = row; return; }
                if (row.ProductId == null && row.Type == ProductType.Unknown)
                { status.Text = "有一行还没选类型和货品，请先选好。"; grid.SelectedItem = row; return; }
            }
            var summary = string.Join("\n", rows.GroupBy(r => r.ProductId?.ToString() ?? $"{r.Type}{r.Name}{r.Spec}{r.Color}")
                .Select(g => $"· {(g.First().ProductId is { } id ? service.GetProduct(id).Display : $"{ReviewRow.TypeNames[g.First().TypeIndex]} {g.First().Name} {g.First().Spec} {g.First().Color}")} × {g.Sum(r => long.Parse(r.QuantityText.Trim()))}"));
            if (MessageBox.Show(this, $"确认入库吗？库存会增加：\n\n{summary}\n\n点错了之后可以作废这张单。",
                    "最后确认", MessageBoxButton.OKCancel, MessageBoxImage.Question) != MessageBoxResult.OK) return;
            foreach (var row in rows) CreateForRow(row);
            var lines = rows.Select((row, index) => new LineInput(row.ProductId!.Value, long.Parse(row.QuantityText.Trim()),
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
        TextBlock Label(string text) => new() { Text = text, Margin = new(0, 10, 0, 4), FontSize = 17 };
        var qwenKey = new PasswordBox { Password = settings.QwenKey, FontSize = 17, MinHeight = 44 };
        var deepSeekKey = new PasswordBox { Password = settings.DeepSeekKey, FontSize = 17, MinHeight = 44 };
        var endpoint = new TextBox { Text = settings.QwenEndpoint };
        var workspace = new TextBox { Text = settings.Workspace };
        var supplement = new CheckBox
        {
            Content = "识别不全时自动再补充一次（会多花一次的钱，默认关）",
            IsChecked = settings.SupplementEnabled, FontSize = 17, Margin = new(0, 14, 0, 0)
        };
        panel.Children.Add(new TextBlock
        {
            Text = "这里一般由家人预先填好，平时不用动。密钥只加密存在这台电脑上。",
            TextWrapping = TextWrapping.Wrap, FontSize = 17
        });
        panel.Children.Add(Label("千问密钥（默认识别，便宜）")); panel.Children.Add(qwenKey);
        panel.Children.Add(Label("DeepSeek 密钥（认不准时再用）")); panel.Children.Add(deepSeekKey);
        panel.Children.Add(Label("千问服务地址")); panel.Children.Add(endpoint);
        panel.Children.Add(Label("千问业务空间（没有就空着）")); panel.Children.Add(workspace);
        panel.Children.Add(supplement);
        var cache = new Shared.RecognitionCache(Path.Combine(service.DataDirectory, "recognition-cache"));
        var clear = new Button { Content = $"清除识别缓存（现在有 {cache.Count} 张，清除后同图要重新花钱识别）", Margin = new(0, 14, 0, 0) };
        clear.Click += (_, _) => { cache.Clear(); clear.Content = "缓存已清除"; };
        panel.Children.Add(clear);
        var window = new Window { Title = "识别设置", Width = 620, SizeToContent = SizeToContent.Height, Owner = this, Content = panel };
        var save = new Button { Content = "保存", Margin = new(0, 16, 0, 0) };
        save.Style = (Style)Application.Current.FindResource("Primary");
        save.Click += (_, _) =>
        {
            settings.QwenKey = qwenKey.Password.Trim(); settings.DeepSeekKey = deepSeekKey.Password.Trim();
            settings.QwenEndpoint = endpoint.Text.Trim(); settings.Workspace = workspace.Text.Trim();
            settings.SupplementEnabled = supplement.IsChecked == true;
            try { settings.Save(service.DataDirectory); window.DialogResult = true; }
            catch (BusinessException ex) { MessageBox.Show(window, ex.Message, "提醒"); }
        };
        panel.Children.Add(save);
        window.ShowDialog();
    }
}
