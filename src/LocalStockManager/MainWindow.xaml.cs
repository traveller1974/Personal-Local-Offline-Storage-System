using System.Globalization;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Data;
using System.Windows.Input;
using LocalStockManager.Core;
using LocalStockManager.Platform;
using LocalStockManager.ViewModels;
using LocalStockManager.Views;

namespace LocalStockManager;

/// <summary>表格行货品缩略图转换器：按需解码 300px 缩略图并命中内存 LRU 缓存，不锁文件、不串图。</summary>
public sealed class ProductPhotoConverter : IMultiValueConverter
{
    public object Convert(object[] values, Type targetType, object parameter, CultureInfo culture)
    {
        if (values.Length >= 2 && values[1] is StockService service)
        {
            var relativePath = values[0] as string;
            return ProductPhotoLoader.Load(service, relativePath, ProductPhotoLoader.ListThumbnailWidth);
        }
        return ProductPhotoDisplay.Empty;
    }

    public object[] ConvertBack(object value, Type[] targetTypes, object parameter, CultureInfo culture) =>
        throw new NotSupportedException();
}

public sealed class StockAlertConverter : IValueConverter
{
    public object Convert(object value, Type targetType, object parameter, CultureInfo culture) => value switch
    {
        Product p when p.Warehouse < 0 || p.Store < 0 => "Negative",
        Product p when p.IsLowStock() => "Low",
        _ => "Normal"
    };

    public object ConvertBack(object value, Type targetType, object parameter, CultureInfo culture) =>
        throw new NotSupportedException();
}

/// <summary>缺件列文字：有缺件写「缺 N」，没有写 0。</summary>
public sealed class MissingTextConverter : IValueConverter
{
    public object Convert(object value, Type targetType, object parameter, CultureInfo culture) =>
        value is long n && n > 0 ? $"缺 {n}" : "0";

    public object ConvertBack(object value, Type targetType, object parameter, CultureInfo culture) =>
        throw new NotSupportedException();
}

/// <summary>空文本显示淡灰「—」，避免未填位置时表格空洞或乱版。</summary>
public sealed class EmptyDashConverter : IValueConverter
{
    public object Convert(object value, Type targetType, object parameter, CultureInfo culture) =>
        value is string s && !string.IsNullOrWhiteSpace(s) ? s : "—";

    public object ConvertBack(object value, Type targetType, object parameter, CultureInfo culture) =>
        throw new NotSupportedException();
}

/// <summary>日期大按钮的选中状态：当前范围和按钮代表的范围一样时按钮才亮蓝。</summary>
public sealed class EnumEqualsConverter : IValueConverter
{
    public object Convert(object value, Type targetType, object parameter, CultureInfo culture) =>
        value?.ToString() == parameter?.ToString();

    public object ConvertBack(object value, Type targetType, object parameter, CultureInfo culture) =>
        throw new NotSupportedException();
}

public partial class MainWindow : Window
{
    private readonly MainViewModel viewModel = null!;
    private PhotoPurchaseWindow? photoPurchaseWindow;
    private SettingsWindow? settingsWindow;
    private WholesaleOrderWindow? wholesaleOrderWindow;

    public MainWindow()
    {
        InitializeComponent();
        // 数据路径默认与 1.3.0 完全一致，父母零配置；设了 LOCALSTOCKMANAGER_DATA_DIR 时改用该数据根目录。
        var directory = DataPaths.DataDirectoryFromEnvironment();
        StockService service;
        try
        {
            service = new StockService(directory);
            service.Maintain();
            try { service.AutoBackupIfDue(); }
            catch (Exception ex) { service.LogDiagnosticNote($"自动备份失败：{ex.GetType().Name}: {ex.Message}"); }
        }
        catch (BusinessException ex)
        {
            MessageBox.Show(ex.Message, "打不开库存", MessageBoxButton.OK, MessageBoxImage.Warning);
            Application.Current.Shutdown();
            return;
        }
        catch (Exception ex)
        {
            App.TryLogCrash("启动异常", ex);
            MessageBox.Show("打不开库存数据，请关掉其他占用窗口后再试；如果还是打不开，请联系儿子查看。", "打不开库存", MessageBoxButton.OK, MessageBoxImage.Warning);
            Application.Current.Shutdown();
            return;
        }
        viewModel = new MainViewModel(service)
        {
            ConfirmPullFromStore = product => Dialogs.Confirm(this,
                $"仓库没货了，但店面还有 {product.Store} 个",
                $"「{product.Display}」仓库里是 0 件，店面还有 {product.Store} 件。\n\n可以从店面扣 1 个算卖出，账会自动记好，不用先调拨。",
                "好，从店面扣1个", "先不卖了")
        };
        DataContext = viewModel;
        viewModel.Refresh();
        ApplySortSetting(UiSettings.Load(viewModel.Service.DataDirectory).AllowColumnSort);
        UiSettings.AllowColumnSortChanged += OnAllowColumnSortChanged;
        Closed += (_, _) =>
        {
            UiSettings.AllowColumnSortChanged -= OnAllowColumnSortChanged;
            photoPurchaseWindow?.Close();
            settingsWindow?.Close();
            wholesaleOrderWindow?.Close();
        };
    }

    private void OnAllowColumnSortChanged(bool allowSort) =>
        Dispatcher.Invoke(() => ApplySortSetting(allowSort));

    private void ApplySortSetting(bool allowSort)
    {
        ProductGrid.CanUserSortColumns = allowSort;
        if (!allowSort)
        {
            CollectionViewSource.GetDefaultView(ProductGrid.ItemsSource)?.SortDescriptions.Clear();
            foreach (var col in ProductGrid.Columns) col.SortDirection = null;
        }
    }

    private Product? SelectedOrWarn()
    {
        if (viewModel.Selected != null) return viewModel.Selected;
        MessageBox.Show(this, "还没选货，所以这一步没做，账没变。\n\n先在表格里点一行货品，再点刚才的按钮。", "先选一种货", MessageBoxButton.OK, MessageBoxImage.Information);
        return null;
    }

    private void Run(Func<bool> dialog)
    {
        try
        {
            if (dialog())
            {
                viewModel.Refresh();
                viewModel.Query();
            }
        }
        catch (BusinessException ex) { MessageBox.Show(this, ex.Message, "提醒", MessageBoxButton.OK, MessageBoxImage.Warning); }
    }

    private void OnTabChanged(object sender, SelectionChangedEventArgs e)
    {
        if (e.Source is TabControl tabs && tabs.SelectedIndex == 1) viewModel.Query();
    }

    private void OnPhotoPurchase(object sender, RoutedEventArgs e)
    {
        if (photoPurchaseWindow != null)
        {
            if (photoPurchaseWindow.WindowState == WindowState.Minimized)
                photoPurchaseWindow.WindowState = WindowState.Normal;
            photoPurchaseWindow.Activate();
            return;
        }
        var window = new PhotoPurchaseWindow(viewModel.Service);
        photoPurchaseWindow = window;
        window.Closed += (_, _) =>
        {
            photoPurchaseWindow = null;
            if (window.Committed)
            {
                viewModel.Refresh();
                viewModel.Query();
            }
        };
        window.Show();
    }

    private void OnPurchase(object sender, RoutedEventArgs e) { if (SelectedOrWarn() is { } p) Run(() => Dialogs.Purchase(this, viewModel.Service, p)); }
    private void OnSale(object sender, RoutedEventArgs e) { if (SelectedOrWarn() is { } p) Run(() => Dialogs.Sale(this, viewModel.Service, p)); }

    private void OnWholesaleOrder(object sender, RoutedEventArgs e)
    {
        if (wholesaleOrderWindow != null)
        {
            if (wholesaleOrderWindow.WindowState == WindowState.Minimized)
                wholesaleOrderWindow.WindowState = WindowState.Normal;
            wholesaleOrderWindow.Activate();
            return;
        }
        var window = new WholesaleOrderWindow(viewModel.Service, viewModel.Selected);
        wholesaleOrderWindow = window;
        window.Closed += (_, _) =>
        {
            wholesaleOrderWindow = null;
            if (window.Committed)
            {
                viewModel.Refresh();
                viewModel.Query();
            }
        };
        window.Show();
    }

    private void OnCopyWholesaleWeChatText(object sender, RoutedEventArgs e)
    {
        var text = viewModel.GetSelectedWholesaleWeChatText();
        if (string.IsNullOrEmpty(text)) return;
        try
        {
            Clipboard.SetText(text);
            viewModel.QueryStatus = "已复制这张批发单的微信发货清单，去微信粘贴发送就行。";
        }
        catch
        {
            MessageBox.Show(this, text, "发货清单（可手动全选复制）", MessageBoxButton.OK, MessageBoxImage.Information);
        }
    }
    private void OnTransfer(object sender, RoutedEventArgs e) { if (SelectedOrWarn() is { } p) Run(() => Dialogs.Transfer(this, viewModel.Service, p)); }
    private void OnAdjust(object sender, RoutedEventArgs e) { if (SelectedOrWarn() is { } p) Run(() => Dialogs.Adjust(this, viewModel.Service, p)); }
    private void OnMissing(object sender, RoutedEventArgs e) { if (SelectedOrWarn() is { } p) Run(() => Dialogs.MissingMark(this, viewModel.Service, p)); }
    private void OnDetail(object sender, RoutedEventArgs e) { if (SelectedOrWarn() is { } p) Run(() => Dialogs.ProductDetail(this, viewModel.Service, p)); }
    private void OnPickPhoto(object sender, RoutedEventArgs e)
    {
        if (SelectedOrWarn() is not { } p) return;
        if (Dialogs.PickAndSaveProductPhoto(this, viewModel.Service, p))
        {
            viewModel.Refresh();
            viewModel.Status = $"「{p.Display}」的照片已经更新好。";
        }
    }

    private void OnViewPhoto(object sender, RoutedEventArgs e)
    {
        if (SelectedOrWarn() is not { } p) return;
        OpenPhotoOrPick(p);
    }

    private void OnSelectedPhotoClick(object sender, MouseButtonEventArgs e)
    {
        if (viewModel.Selected is not { } p) return;
        e.Handled = true;
        OpenPhotoOrPick(p);
    }

    private void OnGridPhotoClick(object sender, MouseButtonEventArgs e)
    {
        if (sender is not FrameworkElement { DataContext: Product p }) return;
        viewModel.Selected = p;
        e.Handled = true;
        OpenPhotoOrPick(p);
    }

    private void OpenPhotoOrPick(Product product)
    {
        var check = ProductPhotoInfo.Inspect(viewModel.Service, product.PhotoPath);
        if (check.IsReady)
        {
            if (Dialogs.ShowPhotoViewer(this, viewModel.Service, product))
            {
                viewModel.Refresh();
                viewModel.Status = $"「{product.Display}」的照片已经更新好。";
            }
        }
        else if (Dialogs.PickAndSaveProductPhoto(this, viewModel.Service, product))
        {
            viewModel.Refresh();
            viewModel.Status = $"「{product.Display}」的照片已经配好。";
        }
    }

    private void OnProductDoubleClick(object sender, MouseButtonEventArgs e)
    {
        if (viewModel.Selected is { } p) Run(() => Dialogs.ProductDetail(this, viewModel.Service, p));
    }

    private void OnNewProduct(object sender, RoutedEventArgs e) => Run(() => Dialogs.NewProduct(this, viewModel.Service));

    private void OnNewProductMenu(object sender, RoutedEventArgs e)
    {
        if (sender is not Button btn) return;
        var menu = new ContextMenu();
        var itemFull = new MenuItem { Header = "新建货品（成车 / 电池 / 充电器 / 正式配件）" };
        itemFull.Click += (_, _) => Run(() => Dialogs.NewProduct(this, viewModel.Service));
        var itemAcc = new MenuItem { Header = "零散配件建档（只填名字与适配车型）" };
        itemAcc.Click += (_, _) => Run(() => Dialogs.NewAccessory(this, viewModel.Service));
        menu.Items.Add(itemFull);
        menu.Items.Add(itemAcc);
        menu.PlacementTarget = btn;
        menu.Placement = System.Windows.Controls.Primitives.PlacementMode.Bottom;
        menu.IsOpen = true;
    }
    private void OnManualNewPurchase(object sender, RoutedEventArgs e) =>
        Run(() => Dialogs.NewProduct(this, viewModel.Service, "自己填单进货", "1"));
    private void OnNewProductOnly(object sender, RoutedEventArgs e) =>
        Run(() => Dialogs.NewProduct(this, viewModel.Service, "先建货品（只录名字规格）", "0"));
    private void OnNewAccessory(object sender, RoutedEventArgs e) => Run(() => Dialogs.NewAccessory(this, viewModel.Service));
    private void OnVoid(object sender, RoutedEventArgs e) => Run(() => Dialogs.VoidRecent(this, viewModel.Service));

    private void OnVoidSelectedDocument(object sender, RoutedEventArgs e)
    {
        if (viewModel.SelectedDocument is not { } item)
        {
            MessageBox.Show(this, "还没选单据，所以没作废，账没变。\n\n先在左边点选一张进货或出货单，再点「作废选中单据」。", "先选一张单据", MessageBoxButton.OK, MessageBoxImage.Information);
            return;
        }
        Run(() => Dialogs.VoidDocument(this, viewModel.Service, item.Record));
    }

    private void OnViewDocumentAttachments(object sender, RoutedEventArgs e)
    {
        if (viewModel.SelectedDocument is not { } item) return;
        Dialogs.ShowAttachmentViewer(this, viewModel.Service, item.Record);
    }

    private void OnSeedSample(object sender, RoutedEventArgs e)
    {
        try
        {
            var added = viewModel.Service.SeedSampleData();
            viewModel.Refresh();
            viewModel.Status = added > 0
                ? "示例假货放好了！可以随便点「卖出减 1」或「拍照进货」练手，练完去「更多设置」点「清空示例数据」。"
                : "示例假货已经在里面了。";
        }
        catch (BusinessException ex) { MessageBox.Show(this, ex.Message, "提醒"); }
    }

    private void OnSettings(object sender, RoutedEventArgs e)
    {
        if (settingsWindow != null)
        {
            if (settingsWindow.WindowState == WindowState.Minimized)
                settingsWindow.WindowState = WindowState.Normal;
            settingsWindow.Activate();
            return;
        }
        var window = new SettingsWindow(viewModel.Service);
        settingsWindow = window;
        window.Closed += (_, _) =>
        {
            settingsWindow = null;
            if (window.Changed)
            {
                ProductPhotoLoader.ClearCache();
                viewModel.Refresh();
                viewModel.Query();
            }
        };
        window.Show();
    }
}
