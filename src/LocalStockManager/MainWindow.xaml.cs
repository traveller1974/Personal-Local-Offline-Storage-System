using System.Globalization;
using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Data;
using System.Windows.Input;
using LocalStockManager.Core;
using LocalStockManager.ViewModels;
using LocalStockManager.Views;

namespace LocalStockManager;

public sealed class StockAlertConverter : IValueConverter
{
    public object Convert(object value, Type targetType, object parameter, CultureInfo culture) => value switch
    {
        Product p when p.Warehouse < 0 || p.Store < 0 => "Negative",
        Product p when p.Total <= 1 => "Low",
        _ => "Normal"
    };

    public object ConvertBack(object value, Type targetType, object parameter, CultureInfo culture) =>
        throw new NotSupportedException();
}

public partial class MainWindow : Window
{
    private readonly MainViewModel viewModel = null!;

    public MainWindow()
    {
        InitializeComponent();
        // 数据路径与 1.3.0 完全一致，父母零配置。
        var directory = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "LocalStockManager", "Data");
        StockService service;
        try
        {
            service = new StockService(directory);
            service.Maintain();
            try { service.AutoBackupIfDue(); } catch { /* 自动备份失败不挡记账，设置里可手动备份 */ }
        }
        catch (BusinessException ex)
        {
            MessageBox.Show(ex.Message, "打不开库存", MessageBoxButton.OK, MessageBoxImage.Warning);
            Application.Current.Shutdown();
            return;
        }
        viewModel = new MainViewModel(service)
        {
            ConfirmPullFromStore = product => MessageBox.Show(this,
                $"「{product.Display}」仓库里没有了（0 件），但店面还有 {product.Store} 件。\n\n要直接从店面拿 1 件来卖吗？",
                "仓库没货了", MessageBoxButton.YesNo, MessageBoxImage.Question) == MessageBoxResult.Yes
        };
        DataContext = viewModel;
        viewModel.Refresh();
    }

    private Product? SelectedOrWarn()
    {
        if (viewModel.Selected != null) return viewModel.Selected;
        MessageBox.Show(this, "请先在列表里点选一种货。", "提醒", MessageBoxButton.OK, MessageBoxImage.Information);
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

    private void OnPhotoPurchase(object sender, RoutedEventArgs e) =>
        Run(() => new PhotoPurchaseWindow(viewModel.Service) { Owner = this }.ShowDialog() == true);

    private void OnPurchase(object sender, RoutedEventArgs e) { if (SelectedOrWarn() is { } p) Run(() => Dialogs.Purchase(this, viewModel.Service, p)); }
    private void OnSale(object sender, RoutedEventArgs e) { if (SelectedOrWarn() is { } p) Run(() => Dialogs.Sale(this, viewModel.Service, p)); }
    private void OnTransfer(object sender, RoutedEventArgs e) { if (SelectedOrWarn() is { } p) Run(() => Dialogs.Transfer(this, viewModel.Service, p)); }
    private void OnAdjust(object sender, RoutedEventArgs e) { if (SelectedOrWarn() is { } p) Run(() => Dialogs.Adjust(this, viewModel.Service, p)); }
    private void OnMissing(object sender, RoutedEventArgs e) { if (SelectedOrWarn() is { } p) Run(() => Dialogs.MissingMark(this, viewModel.Service, p)); }
    private void OnDetail(object sender, RoutedEventArgs e) { if (SelectedOrWarn() is { } p) Run(() => Dialogs.ProductDetail(this, viewModel.Service, p)); }
    private void OnProductDoubleClick(object sender, MouseButtonEventArgs e)
    {
        if (viewModel.Selected is { } p) Run(() => Dialogs.ProductDetail(this, viewModel.Service, p));
    }

    private void OnNewProduct(object sender, RoutedEventArgs e) => Run(() => Dialogs.NewProduct(this, viewModel.Service));
    private void OnNewAccessory(object sender, RoutedEventArgs e) => Run(() => Dialogs.NewAccessory(this, viewModel.Service));
    private void OnVoid(object sender, RoutedEventArgs e) => Run(() => Dialogs.VoidRecent(this, viewModel.Service));

    private void OnVoidSelectedDocument(object sender, RoutedEventArgs e)
    {
        if (viewModel.SelectedDocument is not { } item)
        {
            MessageBox.Show(this, "请先在左边点选一张要作废的单据。", "提醒", MessageBoxButton.OK, MessageBoxImage.Information);
            return;
        }
        Run(() => Dialogs.VoidDocument(this, viewModel.Service, item.Record));
    }

    private void OnSeedSample(object sender, RoutedEventArgs e)
    {
        try
        {
            var added = viewModel.Service.SeedSampleData();
            viewModel.Refresh();
            viewModel.Status = added > 0
                ? "示例假货放好了！可以随便点“卖出减 1”或“照片进货”练手，练完去“更多设置”点“清空示例数据”。"
                : "示例假货已经在里面了。";
        }
        catch (BusinessException ex) { MessageBox.Show(this, ex.Message, "提醒"); }
    }

    private void OnSettings(object sender, RoutedEventArgs e)
    {
        var window = new SettingsWindow(viewModel.Service) { Owner = this };
        window.ShowDialog();
        if (window.Changed)
        {
            viewModel.Refresh();
            viewModel.Query();
        }
    }
}
