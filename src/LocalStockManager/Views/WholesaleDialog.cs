using System.Collections.ObjectModel;
using System.Globalization;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Data;
using System.Windows.Input;
using System.Windows.Media;
using CommunityToolkit.Mvvm.ComponentModel;
using LocalStockManager.Core;
using LocalStockManager.Platform;

namespace LocalStockManager.Views;

/// <summary>乡镇批发门店快速建档、管理弹窗，以及多行混批开单独立窗口。</summary>
public static class WholesaleDialog
{
    public static WholesalePartner? QuickCreatePartner(Window owner, StockService service, string initialTownship = "")
        => EditPartnerDialog(owner, service, existing: null, initialTownship);

    public static WholesalePartner? EditPartnerDialog(Window owner, StockService service, WholesalePartner? existing, string initialTownship = "")
    {
        var window = new Window
        {
            Title = existing == null ? "新建乡镇门店" : "编辑乡镇门店",
            Width = 520,
            SizeToContent = SizeToContent.Height,
            WindowStartupLocation = WindowStartupLocation.CenterOwner,
            Owner = owner,
            FontSize = 18,
            ResizeMode = ResizeMode.NoResize
        };

        var panel = new StackPanel();
        TextBox AddField(string label, string value)
        {
            panel.Children.Add(new TextBlock
            {
                Text = label,
                FontWeight = FontWeights.SemiBold,
                Margin = new Thickness(0, 10, 0, 4)
            });
            var tb = new TextBox { Text = value };
            panel.Children.Add(tb);
            return tb;
        }

        panel.Children.Add(new TextBlock
        {
            Text = existing == null
                ? "只需填所属乡镇（如“王集镇”），门店名/老板电话可按需填，建好就能重复选用。"
                : "修改档案只影响以后的新批发单，历史单据会保留当时记录的乡镇和门店名。",
            TextWrapping = TextWrapping.Wrap,
            FontSize = 15,
            Foreground = (Brush)Application.Current.FindResource("Muted")
        });

        var townshipBox = AddField("所属乡镇（必填，如：王集镇）", existing?.Township ?? initialTownship);
        var storeBox = AddField("门店 / 老板称呼（选填，如：老李车行）", existing?.StoreName ?? "");
        var contactBox = AddField("联系电话（选填）", existing?.Contact ?? "");
        var noteBox = AddField("备注 / 送货路线（选填）", existing?.Note ?? "");

        CheckBox? activeBox = null;
        if (existing != null)
        {
            activeBox = new CheckBox
            {
                Content = "在用（取消勾选代表停用，不删历史单据）",
                IsChecked = existing.Active,
                Margin = new Thickness(0, 12, 0, 0),
                FontSize = 16
            };
            panel.Children.Add(activeBox);
        }

        var error = new TextBlock
        {
            Foreground = (Brush)Application.Current.FindResource("DangerInk"),
            FontWeight = FontWeights.SemiBold,
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 10, 0, 0)
        };
        panel.Children.Add(error);

        WholesalePartner? result = null;
        var ok = new Button
        {
            Content = existing == null ? "保存并选用" : "保存修改",
            Style = (Style)Application.Current.FindResource("Primary"),
            IsDefault = true,
            Margin = new Thickness(0, 14, 12, 0)
        };
        var cancel = new Button
        {
            Content = "取消",
            IsCancel = true,
            Margin = new Thickness(0, 14, 0, 0)
        };
        ok.Click += (_, _) =>
        {
            try
            {
                if (existing == null)
                {
                    var id = service.CreatePartner(townshipBox.Text, storeBox.Text, contactBox.Text, noteBox.Text);
                    result = service.GetPartner(id);
                }
                else
                {
                    service.UpdatePartner(existing.Id, townshipBox.Text, storeBox.Text, contactBox.Text, noteBox.Text, activeBox?.IsChecked == true);
                    result = service.GetPartner(existing.Id);
                }
                window.DialogResult = true;
            }
            catch (BusinessException ex) { error.Text = ex.Message; }
        };
        cancel.Click += (_, _) => window.DialogResult = false;

        var row = new StackPanel { Orientation = Orientation.Horizontal };
        row.Children.Add(ok);
        row.Children.Add(cancel);
        panel.Children.Add(row);

        window.Content = new Border
        {
            Style = (Style)Application.Current.FindResource("Card"),
            Margin = new Thickness(16),
            Padding = new Thickness(18),
            Child = panel
        };
        window.Loaded += (_, _) => { townshipBox.Focus(); townshipBox.SelectAll(); };
        return window.ShowDialog() == true ? result : null;
    }

    public static bool ManagePartners(Window owner, StockService service)
    {
        var changed = false;
        var window = new Window
        {
            Title = "乡镇批发门店管理",
            Width = 820,
            Height = 600,
            MinWidth = 660,
            MinHeight = 460,
            Owner = owner,
            WindowStartupLocation = WindowStartupLocation.CenterOwner,
            FontSize = 17
        };

        var outer = new DockPanel { Margin = new Thickness(14) };
        var topBar = new DockPanel { Margin = new Thickness(0, 0, 0, 10) };
        var searchBox = new TextBox { MinHeight = 44, Padding = new Thickness(10, 6, 10, 6), VerticalContentAlignment = VerticalAlignment.Center };
        var includeInactive = new CheckBox { Content = "显示已停用", VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(12, 0, 12, 0) };
        var addBtn = new Button { Content = "新建门店", Style = (Style)Application.Current.FindResource("Primary"), Margin = new Thickness(0) };

        DockPanel.SetDock(addBtn, Dock.Right);
        DockPanel.SetDock(includeInactive, Dock.Right);
        topBar.Children.Add(addBtn);
        topBar.Children.Add(includeInactive);
        topBar.Children.Add(searchBox);
        DockPanel.SetDock(topBar, Dock.Top);
        outer.Children.Add(topBar);

        var tip = new TextBlock
        {
            Text = "提示：不合作的门店点「停用」即可，不会删除历史批发单；修改门店名或所属乡镇也不会改变历史统计。",
            FontSize = 14,
            Foreground = (Brush)Application.Current.FindResource("Muted"),
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 0, 0, 8)
        };
        DockPanel.SetDock(tip, Dock.Top);
        outer.Children.Add(tip);

        var list = new ListBox
        {
            BorderBrush = (Brush)Application.Current.FindResource("Line"),
            BorderThickness = new Thickness(1),
            Background = (Brush)Application.Current.FindResource("Surface"),
            HorizontalContentAlignment = HorizontalAlignment.Stretch
        };

        var bottom = new DockPanel { Margin = new Thickness(0, 10, 0, 0) };
        var closeBtn = new Button { Content = "关闭", IsCancel = true, Margin = new Thickness(0) };
        var editBtn = new Button { Content = "编辑选中", Margin = new Thickness(0, 0, 10, 0) };
        var toggleBtn = new Button { Content = "停用 / 启用", Margin = new Thickness(0, 0, 10, 0) };
        var status = new TextBlock
        {
            VerticalAlignment = VerticalAlignment.Center,
            Foreground = (Brush)Application.Current.FindResource("Accent"),
            FontWeight = FontWeights.SemiBold,
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 0, 12, 0)
        };
        DockPanel.SetDock(closeBtn, Dock.Right);
        DockPanel.SetDock(editBtn, Dock.Left);
        DockPanel.SetDock(toggleBtn, Dock.Left);
        bottom.Children.Add(closeBtn);
        bottom.Children.Add(editBtn);
        bottom.Children.Add(toggleBtn);
        bottom.Children.Add(status);
        DockPanel.SetDock(bottom, Dock.Bottom);
        outer.Children.Add(bottom);
        outer.Children.Add(list);

        void Reload(long? keepId = null)
        {
            var items = service.ListPartners(searchBox.Text, includeInactive.IsChecked == true);
            list.Items.Clear();
            foreach (var p in items)
            {
                var line1 = p.Display + (p.Active ? "" : "（已停用）");
                var extras = new List<string>();
                if (p.Contact.Length > 0) extras.Add($"电话：{p.Contact}");
                if (p.LastUsed.Length > 0) extras.Add($"上次批货：{p.LastUsed}");
                else extras.Add("还没批过货");
                if (p.Note.Length > 0) extras.Add($"备注：{p.Note}");
                var stack = new StackPanel { Margin = new Thickness(8, 6, 8, 6) };
                stack.Children.Add(new TextBlock
                {
                    Text = line1,
                    FontSize = 17,
                    FontWeight = FontWeights.SemiBold,
                    Foreground = (Brush)Application.Current.FindResource(p.Active ? "Ink" : "Muted")
                });
                stack.Children.Add(new TextBlock
                {
                    Text = string.Join(" · ", extras),
                    FontSize = 14,
                    Foreground = (Brush)Application.Current.FindResource("Muted"),
                    TextWrapping = TextWrapping.Wrap,
                    Margin = new Thickness(0, 2, 0, 0)
                });
                var lbi = new ListBoxItem { Content = stack, Tag = p, HorizontalContentAlignment = HorizontalAlignment.Stretch };
                list.Items.Add(lbi);
                if (keepId != null && p.Id == keepId) list.SelectedItem = lbi;
            }
            if (list.SelectedItem == null && list.Items.Count > 0) list.SelectedIndex = 0;
            status.Text = $"共 {items.Count} 家乡镇门店。";
        }

        WholesalePartner? Selected() => (list.SelectedItem as ListBoxItem)?.Tag as WholesalePartner;

        addBtn.Click += (_, _) =>
        {
            if (QuickCreatePartner(window, service) is { } p)
            {
                changed = true;
                Reload(p.Id);
                status.Text = $"已新增：{p.Display}";
            }
        };
        editBtn.Click += (_, _) =>
        {
            if (Selected() is not { } p) { status.Text = "先在列表里点选一家门店。"; return; }
            if (EditPartnerDialog(window, service, p) is { } updated)
            {
                changed = true;
                Reload(updated.Id);
                status.Text = $"已更新：{updated.Display}";
            }
        };
        toggleBtn.Click += (_, _) =>
        {
            if (Selected() is not { } p) { status.Text = "先在列表里点选一家门店。"; return; }
            service.UpdatePartner(p.Id, p.Township, p.StoreName, p.Contact, p.Note, !p.Active);
            changed = true;
            Reload(p.Id);
            status.Text = p.Active ? $"已停用：{p.Display}" : $"已重新启用：{p.Display}";
        };
        list.MouseDoubleClick += (_, _) => editBtn.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
        searchBox.TextChanged += (_, _) => Reload(Selected()?.Id);
        includeInactive.Checked += (_, _) => Reload(Selected()?.Id);
        includeInactive.Unchecked += (_, _) => Reload(Selected()?.Id);
        closeBtn.Click += (_, _) => window.Close();

        window.Content = outer;
        Reload();
        WindowChromeHelper.HideMinimizeButton(window);
        window.ShowDialog();
        return changed;
    }
}

public sealed partial class WholesaleLineItem : ObservableObject
{
    public Product Product { get; private set; }
    [ObservableProperty] private string _quantityText = "1";

    public WholesaleLineItem(Product product, long initialQty = 1)
    {
        Product = product;
        _quantityText = Math.Max(1, initialQty).ToString(CultureInfo.InvariantCulture);
    }

    public void RefreshProduct(Product latest)
    {
        Product = latest;
        OnPropertyChanged(nameof(TitleText));
        OnPropertyChanged(nameof(SpecColorText));
        OnPropertyChanged(nameof(StockText));
        OnPropertyChanged(nameof(HintText));
        OnPropertyChanged(nameof(HasHint));
    }

    public string TypeText => Product.TypeText;
    public string TitleText => Product.ShortTitle;
    public string SpecColorText => Product.FactorySummary;
    public string StockText => $"仓 {Product.Warehouse} / 店 {Product.Store}";

    public long ParsedQuantity => long.TryParse(QuantityText.Trim(), NumberStyles.Integer, CultureInfo.InvariantCulture, out var q) ? q : 0;

    public string HintText
    {
        get
        {
            var q = ParsedQuantity;
            if (q <= 0) return "请填大于0的整数";
            if (q <= Product.Warehouse) return "";
            if (Product.AllowNegative) return $"配件将记为 {Product.Warehouse - q}";
            if (q <= Product.Total) return $"需从店面拿 {q - Product.Warehouse} {Product.Unit}";
            return $"库存不够（共 {Product.Total}）";
        }
    }

    public bool HasHint => HintText.Length > 0;

    partial void OnQuantityTextChanged(string value)
    {
        OnPropertyChanged(nameof(ParsedQuantity));
        OnPropertyChanged(nameof(HintText));
        OnPropertyChanged(nameof(HasHint));
    }
}

/// <summary>独立非模态「乡镇批发开单」窗口：一次给某个乡镇门店混批成车、电池、充电器和配件。</summary>
public sealed class WholesaleOrderWindow : Window
{
    private readonly StockService service;
    private readonly ObservableCollection<Product> catalog = [];
    private readonly ObservableCollection<WholesaleLineItem> lines = [];
    private readonly ComboBox partnerCombo = new() { MinHeight = 46, FontSize = 17, MinWidth = 260 };
    private readonly TextBox reasonBox = new() { MinHeight = 46, Padding = new Thickness(10, 6, 10, 6), VerticalContentAlignment = VerticalAlignment.Center };
    private readonly TextBox searchBox = new() { MinHeight = 44, Padding = new Thickness(10, 6, 10, 6), VerticalContentAlignment = VerticalAlignment.Center };
    private readonly DataGrid catalogGrid;
    private readonly DataGrid lineGrid;
    private readonly TextBlock summaryText = new() { FontSize = 17, FontWeight = FontWeights.Bold, VerticalAlignment = VerticalAlignment.Center, TextWrapping = TextWrapping.Wrap };
    private readonly TextBlock statusText = new() { FontSize = 15, Foreground = (Brush)Application.Current.FindResource("Muted"), VerticalAlignment = VerticalAlignment.Center, TextWrapping = TextWrapping.Wrap };

    public bool Committed { get; private set; }

    public WholesaleOrderWindow(StockService service, Product? initialSelectedProduct = null)
    {
        this.service = service;
        Title = "乡镇批发开单";
        Width = 1120;
        Height = 700;
        MinWidth = 900;
        MinHeight = 560;
        WindowStartupLocation = WindowStartupLocation.CenterScreen;

        var outer = new DockPanel { Margin = new Thickness(14) };

        // 顶部卡片：选择乡镇门店 + 备注
        var topCard = new Border
        {
            Style = (Style)Application.Current.FindResource("Card"),
            Padding = new Thickness(14, 12, 14, 12),
            Margin = new Thickness(0, 0, 0, 10)
        };
        var topGrid = new Grid();
        topGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        topGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1.2, GridUnitType.Star) });
        topGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        topGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        topGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });

        var partnerLabel = new TextBlock { Text = "批给哪个乡镇门店：", FontWeight = FontWeights.Bold, VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(0, 0, 8, 0) };
        Grid.SetColumn(partnerLabel, 0);
        Grid.SetColumn(partnerCombo, 1);

        var newPartnerBtn = new Button { Content = "+ 新建门店", Margin = new Thickness(10, 0, 18, 0), MinHeight = 46, Padding = new Thickness(14, 0, 14, 0) };
        newPartnerBtn.Click += (_, _) =>
        {
            if (WholesaleDialog.QuickCreatePartner(this, service) is { } created)
                ReloadPartners(created.Id);
        };
        Grid.SetColumn(newPartnerBtn, 2);

        var reasonLabel = new TextBlock { Text = "备注 / 收据号：", FontWeight = FontWeights.Bold, VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(0, 0, 8, 0) };
        Grid.SetColumn(reasonLabel, 3);
        Grid.SetColumn(reasonBox, 4);

        topGrid.Children.Add(partnerLabel);
        topGrid.Children.Add(partnerCombo);
        topGrid.Children.Add(newPartnerBtn);
        topGrid.Children.Add(reasonLabel);
        topGrid.Children.Add(reasonBox);
        topCard.Child = topGrid;
        DockPanel.SetDock(topCard, Dock.Top);
        outer.Children.Add(topCard);

        // 底部汇总与提交栏
        var bottomCard = new Border
        {
            Style = (Style)Application.Current.FindResource("Card"),
            Background = (Brush)Application.Current.FindResource("SubtleSurface"),
            Padding = new Thickness(14, 10, 14, 10),
            Margin = new Thickness(0, 10, 0, 0)
        };
        var bottomDock = new DockPanel();
        var btnRow = new StackPanel { Orientation = Orientation.Horizontal };
        var cancelBtn = new Button { Content = "关闭", IsCancel = true, Margin = new Thickness(0, 0, 10, 0) };
        var submitBtn = new Button { Content = "确认批发出货", Style = (Style)Application.Current.FindResource("Primary"), Margin = new Thickness(0) };
        cancelBtn.Click += (_, _) => Close();
        submitBtn.Click += (_, _) => SubmitOrder();
        btnRow.Children.Add(cancelBtn);
        btnRow.Children.Add(submitBtn);
        DockPanel.SetDock(btnRow, Dock.Right);
        bottomDock.Children.Add(btnRow);

        var summaryStack = new StackPanel { VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(0, 0, 12, 0) };
        summaryStack.Children.Add(summaryText);
        summaryStack.Children.Add(statusText);
        bottomDock.Children.Add(summaryStack);
        bottomCard.Child = bottomDock;
        DockPanel.SetDock(bottomCard, Dock.Bottom);
        outer.Children.Add(bottomCard);

        // 中部：左选货区 + 右待批清单
        var split = new Grid();
        split.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1.0, GridUnitType.Star) });
        split.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(12) });
        split.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1.25, GridUnitType.Star) });

        // 左：选货
        var leftCard = new Border { Style = (Style)Application.Current.FindResource("Card"), Padding = new Thickness(10) };
        var leftDock = new DockPanel();
        var leftHeader = new DockPanel { Margin = new Thickness(0, 0, 0, 8) };
        leftHeader.Children.Add(new TextBlock { Text = "1. 搜索并点选货品", FontSize = 18, FontWeight = FontWeights.Bold, Margin = new Thickness(0, 0, 10, 0), VerticalAlignment = VerticalAlignment.Center });
        leftHeader.Children.Add(searchBox);
        DockPanel.SetDock(leftHeader, Dock.Top);
        leftDock.Children.Add(leftHeader);

        if (initialSelectedProduct != null)
        {
            var quickBar = new Border
            {
                Background = (Brush)Application.Current.FindResource("HoverSurface"),
                BorderBrush = (Brush)Application.Current.FindResource("Line"),
                BorderThickness = new Thickness(1),
                CornerRadius = new CornerRadius(8),
                Padding = new Thickness(10, 6, 8, 6),
                Margin = new Thickness(0, 0, 0, 8)
            };
            var quickDock = new DockPanel();
            var quickBtn = new Button
            {
                Content = "一键加入批发单",
                Style = (Style)Application.Current.FindResource("Primary"),
                MinHeight = 36,
                MinWidth = 112,
                Padding = new Thickness(10, 2, 10, 2),
                Margin = new Thickness(8, 0, 0, 0),
                FontSize = 14
            };
            quickBtn.Click += (_, _) =>
            {
                var latest = service.GetProduct(initialSelectedProduct.Id);
                AddProduct(latest);
            };
            DockPanel.SetDock(quickBtn, Dock.Right);
            quickDock.Children.Add(quickBtn);
            quickDock.Children.Add(new TextBlock
            {
                Text = $"首页刚选了：{initialSelectedProduct.ShortTitle}",
                FontSize = 14.5,
                FontWeight = FontWeights.SemiBold,
                VerticalAlignment = VerticalAlignment.Center,
                TextWrapping = TextWrapping.Wrap
            });
            quickBar.Child = quickDock;
            DockPanel.SetDock(quickBar, Dock.Top);
            leftDock.Children.Add(quickBar);
        }

        catalogGrid = new DataGrid
        {
            ItemsSource = catalog,
            AutoGenerateColumns = false,
            IsReadOnly = true,
            SelectionMode = DataGridSelectionMode.Single,
            MinRowHeight = 52
        };
        catalogGrid.Columns.Add(new DataGridTextColumn { Header = "类型", Binding = new Binding("TypeText"), Width = 68, SortMemberPath = "Type" });
        catalogGrid.Columns.Add(new DataGridTemplateColumn
        {
            Header = "货品（俗名 / 原厂）",
            Width = new DataGridLength(1, DataGridLengthUnitType.Star),
            SortMemberPath = "ShortTitle",
            CellTemplate = BuildProductCellTemplate()
        });
        catalogGrid.Columns.Add(new DataGridTextColumn { Header = "仓/店", Binding = new Binding("Total"), Width = 68, SortMemberPath = "Total" });
        var addCol = new DataGridTemplateColumn { Header = "加入", Width = 80 };
        var addBtnFactory = new FrameworkElementFactory(typeof(Button));
        addBtnFactory.SetValue(Button.ContentProperty, "加入 +");
        addBtnFactory.SetValue(FrameworkElement.MinWidthProperty, 64.0);
        addBtnFactory.SetValue(FrameworkElement.MinHeightProperty, 36.0);
        addBtnFactory.SetValue(Control.PaddingProperty, new Thickness(6, 2, 6, 2));
        addBtnFactory.SetValue(FrameworkElement.MarginProperty, new Thickness(4, 2, 4, 2));
        addBtnFactory.SetValue(Control.FontSizeProperty, 14.0);
        addBtnFactory.AddHandler(Button.ClickEvent, new RoutedEventHandler((s, _) =>
        {
            if (s is FrameworkElement { DataContext: Product p }) AddProduct(p);
        }));
        addCol.CellTemplate = new DataTemplate { VisualTree = addBtnFactory };
        catalogGrid.Columns.Add(addCol);
        catalogGrid.MouseDoubleClick += (_, _) =>
        {
            if (catalogGrid.SelectedItem is Product p) AddProduct(p);
        };
        leftDock.Children.Add(catalogGrid);
        leftCard.Child = leftDock;
        Grid.SetColumn(leftCard, 0);
        split.Children.Add(leftCard);

        // 右：待批清单
        var rightCard = new Border { Style = (Style)Application.Current.FindResource("Card"), Padding = new Thickness(10) };
        var rightDock = new DockPanel();
        var rightHeader = new TextBlock { Text = "2. 这张批发单明细（可混批多车、电池、充电器和配件）", FontSize = 18, FontWeight = FontWeights.Bold, Margin = new Thickness(0, 0, 0, 8) };
        DockPanel.SetDock(rightHeader, Dock.Top);
        rightDock.Children.Add(rightHeader);

        lineGrid = new DataGrid
        {
            ItemsSource = lines,
            AutoGenerateColumns = false,
            CanUserAddRows = false,
            MinRowHeight = 58
        };
        lineGrid.Columns.Add(new DataGridTextColumn { Header = "类型", Binding = new Binding("TypeText"), IsReadOnly = true, Width = 64, SortMemberPath = "TypeText" });
        lineGrid.Columns.Add(new DataGridTemplateColumn
        {
            Header = "货品与库存提醒",
            IsReadOnly = true,
            Width = new DataGridLength(1, DataGridLengthUnitType.Star),
            SortMemberPath = "TitleText",
            CellTemplate = BuildLineTitleTemplate()
        });
        lineGrid.Columns.Add(new DataGridTemplateColumn
        {
            Header = "数量",
            Width = 148,
            SortMemberPath = "ParsedQuantity",
            CellTemplate = BuildQtyCellTemplate()
        });
        var rmCol = new DataGridTemplateColumn { Header = "移除", Width = 68 };
        var rmFactory = new FrameworkElementFactory(typeof(Button));
        rmFactory.SetValue(Button.ContentProperty, "删");
        rmFactory.SetValue(FrameworkElement.MinWidthProperty, 44.0);
        rmFactory.SetValue(FrameworkElement.WidthProperty, 48.0);
        rmFactory.SetValue(FrameworkElement.MinHeightProperty, 36.0);
        rmFactory.SetValue(Control.PaddingProperty, new Thickness(4, 2, 4, 2));
        rmFactory.SetValue(FrameworkElement.MarginProperty, new Thickness(4, 2, 4, 2));
        rmFactory.SetValue(Control.FontSizeProperty, 14.0);
        rmFactory.AddHandler(Button.ClickEvent, new RoutedEventHandler((s, _) =>
        {
            if (s is FrameworkElement { DataContext: WholesaleLineItem item })
            {
                item.PropertyChanged -= OnLineChanged;
                lines.Remove(item);
                UpdateSummary();
            }
        }));
        rmCol.CellTemplate = new DataTemplate { VisualTree = rmFactory };
        lineGrid.Columns.Add(rmCol);

        rightDock.Children.Add(lineGrid);
        rightCard.Child = rightDock;
        Grid.SetColumn(rightCard, 2);
        split.Children.Add(rightCard);

        outer.Children.Add(split);
        Content = outer;

        searchBox.TextChanged += (_, _) => ReloadCatalog();
        ReloadPartners();
        ReloadCatalog();
        UpdateSummary();

        ApplySortSetting(UiSettings.Load(service.DataDirectory).AllowColumnSort);
        UiSettings.AllowColumnSortChanged += OnAllowColumnSortChanged;
        Closed += (_, _) => UiSettings.AllowColumnSortChanged -= OnAllowColumnSortChanged;
    }

    private void OnAllowColumnSortChanged(bool allowSort) =>
        Dispatcher.Invoke(() => ApplySortSetting(allowSort));

    private void ApplySortSetting(bool allowSort)
    {
        catalogGrid.CanUserSortColumns = allowSort;
        lineGrid.CanUserSortColumns = allowSort;
        if (!allowSort)
        {
            CollectionViewSource.GetDefaultView(catalogGrid.ItemsSource)?.SortDescriptions.Clear();
            CollectionViewSource.GetDefaultView(lineGrid.ItemsSource)?.SortDescriptions.Clear();
            foreach (var c in catalogGrid.Columns) c.SortDirection = null;
            foreach (var c in lineGrid.Columns) c.SortDirection = null;
        }
    }

    private DataTemplate BuildProductCellTemplate()
    {
        var stack = new FrameworkElementFactory(typeof(StackPanel));
        stack.SetValue(FrameworkElement.MarginProperty, new Thickness(6, 4, 6, 4));
        stack.SetValue(FrameworkElement.VerticalAlignmentProperty, VerticalAlignment.Center);

        var t1 = new FrameworkElementFactory(typeof(TextBlock));
        t1.SetBinding(TextBlock.TextProperty, new Binding("ShortTitle"));
        t1.SetValue(TextBlock.FontSizeProperty, 15.0);
        t1.SetValue(TextBlock.FontWeightProperty, FontWeights.SemiBold);
        t1.SetValue(TextBlock.TextWrappingProperty, TextWrapping.Wrap);

        var t2 = new FrameworkElementFactory(typeof(TextBlock));
        t2.SetBinding(TextBlock.TextProperty, new Binding("FactorySummary"));
        t2.SetValue(TextBlock.FontSizeProperty, 12.5);
        t2.SetValue(TextBlock.ForegroundProperty, (Brush)Application.Current.FindResource("Muted"));
        t2.SetValue(TextBlock.TextWrappingProperty, TextWrapping.Wrap);

        stack.AppendChild(t1);
        stack.AppendChild(t2);
        return new DataTemplate { VisualTree = stack };
    }

    private DataTemplate BuildLineTitleTemplate()
    {
        var stack = new FrameworkElementFactory(typeof(StackPanel));
        stack.SetValue(FrameworkElement.MarginProperty, new Thickness(6, 4, 6, 4));
        stack.SetValue(FrameworkElement.VerticalAlignmentProperty, VerticalAlignment.Center);

        var t1 = new FrameworkElementFactory(typeof(TextBlock));
        t1.SetBinding(TextBlock.TextProperty, new Binding("TitleText"));
        t1.SetValue(TextBlock.FontSizeProperty, 15.5);
        t1.SetValue(TextBlock.FontWeightProperty, FontWeights.SemiBold);
        t1.SetValue(TextBlock.TextWrappingProperty, TextWrapping.Wrap);

        var t2 = new FrameworkElementFactory(typeof(TextBlock));
        t2.SetBinding(TextBlock.TextProperty, new Binding("StockText"));
        t2.SetValue(TextBlock.FontSizeProperty, 12.5);
        t2.SetValue(TextBlock.ForegroundProperty, (Brush)Application.Current.FindResource("Muted"));

        var t3 = new FrameworkElementFactory(typeof(TextBlock));
        t3.SetBinding(TextBlock.TextProperty, new Binding("HintText"));
        t3.SetValue(TextBlock.FontSizeProperty, 12.5);
        t3.SetValue(TextBlock.FontWeightProperty, FontWeights.Bold);
        t3.SetValue(TextBlock.ForegroundProperty, (Brush)Application.Current.FindResource("WarningInk"));
        t3.SetValue(TextBlock.TextWrappingProperty, TextWrapping.Wrap);

        stack.AppendChild(t1);
        stack.AppendChild(t2);
        stack.AppendChild(t3);
        return new DataTemplate { VisualTree = stack };
    }

    private DataTemplate BuildQtyCellTemplate()
    {
        var row = new FrameworkElementFactory(typeof(StackPanel));
        row.SetValue(StackPanel.OrientationProperty, Orientation.Horizontal);
        row.SetValue(FrameworkElement.HorizontalAlignmentProperty, HorizontalAlignment.Center);
        row.SetValue(FrameworkElement.VerticalAlignmentProperty, VerticalAlignment.Center);

        var minus = new FrameworkElementFactory(typeof(Button));
        minus.SetValue(Button.ContentProperty, "−");
        minus.SetValue(FrameworkElement.WidthProperty, 34.0);
        minus.SetValue(FrameworkElement.MinWidthProperty, 34.0);
        minus.SetValue(FrameworkElement.HeightProperty, 36.0);
        minus.SetValue(FrameworkElement.MinHeightProperty, 36.0);
        minus.SetValue(Control.PaddingProperty, new Thickness(0));
        minus.SetValue(FrameworkElement.MarginProperty, new Thickness(0, 0, 4, 0));
        minus.AddHandler(Button.ClickEvent, new RoutedEventHandler((s, _) =>
        {
            if (s is FrameworkElement { DataContext: WholesaleLineItem item })
            {
                var q = Math.Max(1, item.ParsedQuantity - 1);
                item.QuantityText = q.ToString(CultureInfo.InvariantCulture);
            }
        }));

        var box = new FrameworkElementFactory(typeof(TextBox));
        box.SetBinding(TextBox.TextProperty, new Binding("QuantityText") { UpdateSourceTrigger = UpdateSourceTrigger.PropertyChanged });
        box.SetValue(FrameworkElement.WidthProperty, 54.0);
        box.SetValue(FrameworkElement.MinHeightProperty, 36.0);
        box.SetValue(TextBox.TextAlignmentProperty, TextAlignment.Center);
        box.SetValue(Control.VerticalContentAlignmentProperty, VerticalAlignment.Center);
        box.SetValue(Control.PaddingProperty, new Thickness(2));

        var plus = new FrameworkElementFactory(typeof(Button));
        plus.SetValue(Button.ContentProperty, "+");
        plus.SetValue(FrameworkElement.WidthProperty, 34.0);
        plus.SetValue(FrameworkElement.MinWidthProperty, 34.0);
        plus.SetValue(FrameworkElement.HeightProperty, 36.0);
        plus.SetValue(FrameworkElement.MinHeightProperty, 36.0);
        plus.SetValue(Control.PaddingProperty, new Thickness(0));
        plus.SetValue(FrameworkElement.MarginProperty, new Thickness(4, 0, 0, 0));
        plus.AddHandler(Button.ClickEvent, new RoutedEventHandler((s, _) =>
        {
            if (s is FrameworkElement { DataContext: WholesaleLineItem item })
            {
                var q = Math.Max(0, item.ParsedQuantity) + 1;
                item.QuantityText = q.ToString(CultureInfo.InvariantCulture);
            }
        }));

        row.AppendChild(minus);
        row.AppendChild(box);
        row.AppendChild(plus);
        return new DataTemplate { VisualTree = row };
    }

    private sealed record PartnerChoice(WholesalePartner? Partner, string Label)
    {
        public override string ToString() => Label;
    }

    private void ReloadPartners(long? selectId = null)
    {
        var prevId = selectId ?? (partnerCombo.SelectedItem as PartnerChoice)?.Partner?.Id;
        partnerCombo.Items.Clear();
        partnerCombo.Items.Add(new PartnerChoice(null, "不记具体乡镇（散批）"));
        var partners = service.ListPartners(includeInactive: false);
        foreach (var p in partners)
            partnerCombo.Items.Add(new PartnerChoice(p, p.Display));
        var match = partnerCombo.Items.Cast<PartnerChoice>().FirstOrDefault(x => x.Partner?.Id == prevId);
        partnerCombo.SelectedItem = match ?? partnerCombo.Items[0];
    }

    private void ReloadCatalog()
    {
        catalog.Clear();
        foreach (var p in service.QuickProducts(searchBox.Text, limit: 200))
            catalog.Add(p);
    }

    private void AddProduct(Product product)
    {
        var existing = lines.FirstOrDefault(l => l.Product.Id == product.Id);
        if (existing != null)
        {
            existing.QuantityText = (Math.Max(0, existing.ParsedQuantity) + 1).ToString(CultureInfo.InvariantCulture);
            lineGrid.SelectedItem = existing;
            UpdateSummary();
            return;
        }
        var item = new WholesaleLineItem(product, 1);
        item.PropertyChanged += OnLineChanged;
        lines.Add(item);
        lineGrid.SelectedItem = item;
        UpdateSummary();
    }

    private void OnLineChanged(object? sender, System.ComponentModel.PropertyChangedEventArgs e) => UpdateSummary();

    private void UpdateSummary()
    {
        if (lines.Count == 0)
        {
            summaryText.Text = "还没选货品：在左边点「加入 +」添加要批发的车、电池、充电器或配件。";
            statusText.Text = "可以一次给同一家乡镇门店开多行混批单。";
            return;
        }
        var v = lines.Where(l => l.Product.Type == ProductType.Vehicle && l.ParsedQuantity > 0).Sum(l => l.ParsedQuantity);
        var b = lines.Where(l => l.Product.Type == ProductType.Battery && l.ParsedQuantity > 0).Sum(l => l.ParsedQuantity);
        var c = lines.Where(l => l.Product.Type == ProductType.Charger && l.ParsedQuantity > 0).Sum(l => l.ParsedQuantity);
        var a = lines.Where(l => l.Product.Type is ProductType.Accessory or ProductType.Unknown && l.ParsedQuantity > 0).Sum(l => l.ParsedQuantity);
        var total = v + b + c + a;
        summaryText.Text = $"共 {lines.Count} 项：{DocumentDisplay.FormatTownshipCategorySummary(v, b, c, a, total)}";
        statusText.Text = lines.Any(l => l.HasHint)
            ? "部分货品有提醒（见右侧黄字），确认时会提示从店面补调或配件记负。"
            : "库存充足，核对乡镇门店后即可点「确认批发出货」。";
    }

    private void SubmitOrder()
    {
        if (lines.Count == 0)
        {
            MessageBox.Show(this, "还没添加任何货品，请先在左边点「加入 +」。", "提示", MessageBoxButton.OK, MessageBoxImage.Information);
            return;
        }

        var selectedPartner = (partnerCombo.SelectedItem as PartnerChoice)?.Partner;
        var inputs = new List<LineInput>();
        var transfersNeeded = new List<(Product Product, long Need)>();

        foreach (var l in lines)
        {
            var q = l.ParsedQuantity;
            if (q <= 0)
            {
                MessageBox.Show(this, $"「{l.TitleText}」的数量必须填大于 0 的整数。", "检查数量", MessageBoxButton.OK, MessageBoxImage.Warning);
                return;
            }
            var latest = service.GetProduct(l.Product.Id);
            l.RefreshProduct(latest);
            if (!latest.AllowNegative && latest.Warehouse < q)
            {
                if (latest.Total < q)
                {
                    MessageBox.Show(this, $"「{latest.Display}」需要 {q} {latest.Unit}，仓库加店面一共只有 {latest.Total} {latest.Unit}，不够出货。", "库存不够", MessageBoxButton.OK, MessageBoxImage.Warning);
                    return;
                }
                transfersNeeded.Add((latest, q - latest.Warehouse));
            }
            inputs.Add(new LineInput(latest.Id, q));
        }

        if (transfersNeeded.Count > 0)
        {
            var desc = string.Join("\n", transfersNeeded.Select(t => $"· {t.Product.ShortTitle}：从店面拿 {t.Need} {t.Product.Unit}（仓库现 {t.Product.Warehouse}）"));
            if (!Dialogs.Confirm(this, "仓库不够，从店面一起出？",
                    $"以下货品仓库不够，但店面有货：\n\n{desc}\n\n确认后会先自动调回仓库，再整单批发出货。",
                    "好，自动调拨并出货", "先不出货"))
                return;
            foreach (var (p, need) in transfersNeeded)
                service.Transfer(p.Id, need, warehouseToStore: false, Guid.NewGuid().ToString("N"));
        }

        try
        {
            var docId = service.Commit(DocumentKind.Sale, "批发", inputs, Guid.NewGuid().ToString("N"),
                partnerId: selectedPartner?.Id, reason: reasonBox.Text.Trim());
            Committed = true;

            var doc = service.GetDocument(docId);
            var aliasMap = service.Products(includeInactive: true).ToDictionary(p => p.Id, p => p.Alias);
            var wechatText = DocumentDisplay.FormatWholesaleWeChatText(doc, id => aliasMap.GetValueOrDefault(id));
            var negativeWarnings = inputs
                .Select(i => service.GetProduct(i.ProductId))
                .Where(p => p.Warehouse < 0)
                .Select(p => $"{p.ShortTitle}（现 {p.Warehouse} {p.Unit}）")
                .ToList();

            var extra = negativeWarnings.Count > 0
                ? $"\n\n配件负库存提醒：{string.Join("、", negativeWarnings)}，记得补录进货或盘点。"
                : "";

            if (Dialogs.Confirm(this, "批发单已记好！",
                    $"已出货给：{(doc.PartnerDisplay.Length > 0 ? doc.PartnerDisplay : "未写乡镇")}\n{DocumentDisplay.FormatCategorySummary(doc.Lines)}{extra}\n\n要顺手复制微信发货清单吗？",
                    "复制微信清单", "不用了"))
            {
                try { Clipboard.SetText(wechatText); } catch { }
                statusText.Text = "微信发货清单已复制到剪贴板，去微信粘贴发送就行。";
            }

            foreach (var l in lines) l.PropertyChanged -= OnLineChanged;
            lines.Clear();
            reasonBox.Text = "";
            ReloadCatalog();
            ReloadPartners(selectedPartner?.Id);
            UpdateSummary();
            if (doc.PartnerDisplay.Length > 0)
                statusText.Text = $"刚才已批给「{doc.PartnerDisplay}」，可继续开下一单，或关闭窗口。";
        }
        catch (BusinessException ex)
        {
            MessageBox.Show(this, ex.Message, "未出货", MessageBoxButton.OK, MessageBoxImage.Warning);
        }
    }
}
