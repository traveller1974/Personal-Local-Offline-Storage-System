using System.IO;
using System.Windows;
using LocalStockManager.Core;
using LocalStockManager.ViewModels;
using LocalStockManager.Views;

namespace LocalStockManager;

public partial class MainWindow : Window
{
    private readonly MainViewModel viewModel;

    public MainWindow()
    {
        InitializeComponent();
        // 数据路径与 1.3.0 完全一致，父母零配置。
        var directory = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "LocalStockManager", "Data");
        StockService service;
        try { service = new StockService(directory); service.Maintain(); try { service.AutoBackupIfDue(); } catch { /* 自动备份失败不挡记账，设置里可手动备份 */ } }
        catch (BusinessException ex)
        {
            MessageBox.Show(ex.Message, "打不开库存", MessageBoxButton.OK, MessageBoxImage.Warning);
            throw;
        }
        viewModel = new MainViewModel(service);
        DataContext = viewModel;
        viewModel.Refresh();
    }

    private Product? SelectedOrWarn()
    {
        if (viewModel.Selected != null) return viewModel.Selected;
        MessageBox.Show(this, "先点选一种货。", "提醒");
        return null;
    }

    private void Run(Func<bool> dialog) { try { if (dialog()) viewModel.Refresh(); } catch (BusinessException ex) { MessageBox.Show(this, ex.Message, "提醒"); } }
    private void OnPhotoPurchase(object sender, RoutedEventArgs e) =>
        Run(() => new PhotoPurchaseWindow(viewModel.Service) { Owner = this }.ShowDialog() == true);
    private void OnPurchase(object sender, RoutedEventArgs e) { if (SelectedOrWarn() is { } p) Run(() => Dialogs.Purchase(this, viewModel.Service, p)); }
    private void OnSale(object sender, RoutedEventArgs e) { if (SelectedOrWarn() is { } p) Run(() => Dialogs.Sale(this, viewModel.Service, p)); }
    private void OnTransfer(object sender, RoutedEventArgs e) { if (SelectedOrWarn() is { } p) Run(() => Dialogs.Transfer(this, viewModel.Service, p)); }
    private void OnAdjust(object sender, RoutedEventArgs e) { if (SelectedOrWarn() is { } p) Run(() => Dialogs.Adjust(this, viewModel.Service, p)); }
    private void OnMissing(object sender, RoutedEventArgs e) { if (SelectedOrWarn() is { } p) Run(() => Dialogs.MissingMark(this, viewModel.Service, p)); }
    private void OnNewProduct(object sender, RoutedEventArgs e) => Run(() => Dialogs.NewProduct(this, viewModel.Service));
    private void OnNewAccessory(object sender, RoutedEventArgs e) => Run(() => Dialogs.NewAccessory(this, viewModel.Service));
    private void OnVoid(object sender, RoutedEventArgs e) => Run(() => Dialogs.VoidRecent(this, viewModel.Service));
    private void OnSettings(object sender, RoutedEventArgs e) =>
        Run(() => new SettingsWindow(viewModel.Service) { Owner = this }.ShowDialog() == true);
}
