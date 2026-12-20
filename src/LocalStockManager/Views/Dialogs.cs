using System.Globalization;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using LocalStockManager.Core;
using LocalStockManager.Platform;
using Microsoft.Win32;

namespace LocalStockManager.Views;

/// <summary>手工业务弹窗：大字、少步骤、全中文大白话，适配高分屏不超界。</summary>
public static class Dialogs
{
    private static string Key() => Guid.NewGuid().ToString("N");

    /// <summary>大白话确认弹窗：按钮写清点了会发生什么，不用「确定/取消」；
    /// 默认焦点和回车都落在取消侧，危险确认必须亲手点右边按钮。</summary>
    public static bool Confirm(Window owner, string title, string message, string confirmText, string cancelText, bool danger = false)
    {
        var window = new Window
        {
            Title = title,
            Width = 560,
            SizeToContent = SizeToContent.Height,
            WindowStartupLocation = WindowStartupLocation.CenterOwner,
            Owner = owner,
            FontSize = 18,
            ResizeMode = ResizeMode.NoResize
        };
        var panel = new StackPanel();
        panel.Children.Add(new TextBlock { Text = message, TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0, 0, 0, 8) });
        var cancel = new Button { Content = cancelText, IsCancel = true, IsDefault = true, Margin = new Thickness(0, 16, 0, 0) };
        var confirm = new Button
        {
            Content = confirmText,
            Style = (Style)Application.Current.FindResource(danger ? "DangerButton" : "Primary"),
            IsDefault = false,
            Margin = new Thickness(24, 16, 0, 0)
        };
        cancel.Click += (_, _) => window.DialogResult = false;
        confirm.Click += (_, _) => window.DialogResult = true;
        var row = new StackPanel { Orientation = Orientation.Horizontal };
        row.Children.Add(cancel);
        row.Children.Add(confirm);
        panel.Children.Add(row);
        window.Content = new Border
        {
            Style = (Style)Application.Current.FindResource("Card"),
            Margin = new Thickness(16),
            Padding = new Thickness(20),
            Child = panel
        };
        window.Loaded += (_, _) => cancel.Focus();
        return window.ShowDialog() == true;
    }

    /// <summary>弹窗里一组固定选项的当前选择，按钮组和下拉框共用同一个出口。</summary>
    public sealed class ChoiceInput(string[] items)
    {
        public int SelectedIndex { get; private set; }
        public string SelectedItem => items[SelectedIndex];
        public event EventHandler? SelectionChanged;

        internal void Set(int index)
        {
            if (index == SelectedIndex) return;
            SelectedIndex = index;
            SelectionChanged?.Invoke(this, EventArgs.Empty);
        }
    }

    private sealed class Form(string title)
    {
        public Window Window { get; } = new()
        {
            Title = title,
            Width = 560,
            MaxHeight = 650,
            SizeToContent = SizeToContent.Height,
            WindowStartupLocation = WindowStartupLocation.CenterOwner,
            FontSize = 18,
            ResizeMode = ResizeMode.NoResize
        };
        private readonly StackPanel panel = new();
        private Control? firstInput;

        public Form Build()
        {
            var card = new Border
            {
                Style = (Style)Application.Current.FindResource("Card"),
                Margin = new Thickness(16),
                Padding = new Thickness(20),
                Child = panel
            };
            Window.Content = new ScrollViewer
            {
                Content = card,
                VerticalScrollBarVisibility = ScrollBarVisibility.Auto
            };
            return this;
        }

        public void AddElement(UIElement element) => panel.Children.Add(element);

        public TextBox Field(string label, string value = "")
        {
            panel.Children.Add(new TextBlock
            {
                Text = label,
                FontWeight = FontWeights.SemiBold,
                Margin = new Thickness(0, 12, 0, 4)
            });
            var box = new TextBox { Text = value };
            firstInput ??= box;
            panel.Children.Add(box);
            return box;
        }

        /// <summary>固定选项：4 个以内摆成一排大按钮单选（卖给谁、是什么货），
        /// 点一下就选好，不用先点开下拉再找；选项多的（选要作废的那一单）保留下拉框。</summary>
        public ChoiceInput Choice(string label, params string[] items)
        {
            panel.Children.Add(new TextBlock
            {
                Text = label,
                FontWeight = FontWeights.SemiBold,
                Margin = new Thickness(0, 12, 0, 4)
            });
            var input = new ChoiceInput(items);
            // 标签太长的（选要作废的那一单）就算只有几项也保留下拉，大按钮装不下长句
            if (items.Length <= 4 && items.All(item => item.Length <= 8))
            {
                var row = new WrapPanel();
                var group = Guid.NewGuid().ToString("N");
                for (var i = 0; i < items.Length; i++)
                {
                    var index = i;
                    var button = new RadioButton
                    {
                        Content = items[i],
                        GroupName = group,
                        IsChecked = i == 0,
                        Style = (Style)Application.Current.FindResource("ChoiceButton")
                    };
                    button.Checked += (_, _) => input.Set(index);
                    row.Children.Add(button);
                    firstInput ??= button;
                }
                panel.Children.Add(row);
            }
            else
            {
                var box = new ComboBox { ItemsSource = items, SelectedIndex = 0 };
                box.SelectionChanged += (_, _) => { if (box.SelectedIndex >= 0) input.Set(box.SelectedIndex); };
                firstInput ??= box;
                panel.Children.Add(box);
            }
            return input;
        }

        public TextBlock Note(string text, bool muted = false)
        {
            var block = new TextBlock
            {
                Text = text,
                TextWrapping = TextWrapping.Wrap,
                Foreground = muted
                    ? (Brush)Application.Current.FindResource("Muted")
                    : (Brush)Application.Current.FindResource("Ink"),
                Margin = new Thickness(0, 4, 0, 4)
            };
            panel.Children.Add(block);
            return block;
        }

        public bool Show(Window owner, Func<string?> submit, string okText = "确定记账", string cancelText = "取消，不记账", bool danger = false)
        {
            var error = new TextBlock
            {
                TextWrapping = TextWrapping.Wrap,
                Foreground = (Brush)Application.Current.FindResource("DangerInk"),
                FontWeight = FontWeights.SemiBold,
                Margin = new Thickness(0, 12, 0, 0)
            };
            panel.Children.Add(error);
            var ok = new Button
            {
                Content = okText,
                Style = (Style)Application.Current.FindResource(danger ? "DangerButton" : "Primary"),
                // 危险操作：回车不触发确认，默认焦点放取消侧
                IsDefault = !danger,
                Margin = danger ? new Thickness(24, 16, 0, 0) : new Thickness(0, 16, 12, 0)
            };
            var cancel = new Button
            {
                Content = cancelText,
                IsCancel = true,
                IsDefault = danger,
                Margin = new Thickness(0, 16, 0, 0)
            };
            ok.Click += (_, _) =>
            {
                try
                {
                    var message = submit();
                    if (message != null)
                        MessageBox.Show(Window, message, "提醒", MessageBoxButton.OK, MessageBoxImage.Warning);
                    Window.DialogResult = true;
                }
                catch (BusinessException ex) { error.Text = $"{ex.Message} 改好后点「{okText}」；不想继续就点「{cancelText}」。"; }
                catch (FormatException) { error.Text = $"数量请填整数（比如 1、2、5），不要带小数点。改好后点「{okText}」。"; }
                catch (OverflowException) { error.Text = $"数量太大了，请检查是不是多打了数字，改小后点「{okText}」。"; }
            };
            cancel.Click += (_, _) => Window.DialogResult = false;
            var row = new StackPanel { Orientation = Orientation.Horizontal };
            if (danger) { row.Children.Add(cancel); row.Children.Add(ok); }
            else { row.Children.Add(ok); row.Children.Add(cancel); }
            panel.Children.Add(row);
            Window.Owner = owner;
            if (danger)
                Window.Loaded += (_, _) => cancel.Focus();
            else if (firstInput != null)
                Window.Loaded += (_, _) =>
                {
                    firstInput.Focus();
                    if (firstInput is TextBox tb) tb.SelectAll();
                };
            return Window.ShowDialog() == true;
        }
    }

    private static long Quantity(TextBox box) => long.Parse(box.Text.Trim(), CultureInfo.InvariantCulture);

    private static Brush PhotoForegroundBrush(ProductPhotoDisplay display) =>
        (Brush)Application.Current.FindResource(display.IsMissing ? "WarningInk" : display.IsCorrupted ? "DangerInk" : "Muted");

    private static Brush PhotoBackgroundBrush(ProductPhotoDisplay display) =>
        (Brush)Application.Current.FindResource(display.IsMissing ? "WarningSurface" : display.IsCorrupted ? "DangerSurface" : "SubtleSurface");

    /// <summary>直接弹出选照片窗口并保存到当前货品（选完校验可读再入库，避免误选损坏文件覆盖原图）。</summary>
    public static bool PickAndSaveProductPhoto(Window owner, StockService service, Product product)
    {
        var dlg = new OpenFileDialog
        {
            Filter = "图片文件|*.jpg;*.jpeg;*.png",
            Title = $"给「{product.Display}」选一张照片"
        };
        if (dlg.ShowDialog(owner) != true) return false;
        var preview = ProductPhotoLoader.LoadLocalPreview(dlg.FileName, ProductPhotoLoader.PreviewWidth);
        if (preview.IsProblem)
        {
            MessageBox.Show(owner, preview.DetailMessage, "照片打不开", MessageBoxButton.OK, MessageBoxImage.Warning);
            return false;
        }
        try
        {
            service.SetProductPhoto(product.Id, dlg.FileName);
            return true;
        }
        catch (BusinessException ex)
        {
            MessageBox.Show(owner, ex.Message, "提醒", MessageBoxButton.OK, MessageBoxImage.Warning);
            return false;
        }
    }

    /// <summary>查看大图弹窗：看清车的外形和颜色，也可直接在弹窗里换一张照片。</summary>
    public static bool ShowPhotoViewer(Window owner, StockService service, Product product)
    {
        var current = product;
        var changed = false;

        var titleText = new TextBlock
        {
            FontSize = 20,
            FontWeight = FontWeights.Bold,
            TextWrapping = TextWrapping.Wrap
        };
        var subText = new TextBlock
        {
            FontSize = 16,
            Foreground = (Brush)Application.Current.FindResource("Muted"),
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 4, 0, 12)
        };
        var img = new Image
        {
            Stretch = Stretch.Uniform,
            HorizontalAlignment = HorizontalAlignment.Center,
            VerticalAlignment = VerticalAlignment.Center
        };
        var placeholder = new TextBlock
        {
            FontSize = 18,
            TextWrapping = TextWrapping.Wrap,
            TextAlignment = TextAlignment.Center,
            HorizontalAlignment = HorizontalAlignment.Center,
            VerticalAlignment = VerticalAlignment.Center,
            Margin = new Thickness(24)
        };
        var imageHost = new Border
        {
            Background = (Brush)Application.Current.FindResource("SubtleSurface"),
            BorderBrush = (Brush)Application.Current.FindResource("Line"),
            BorderThickness = new Thickness(1),
            CornerRadius = new CornerRadius(10),
            Padding = new Thickness(12),
            MinHeight = 360
        };
        var pickButton = new Button
        {
            Style = (Style)Application.Current.FindResource("Primary"),
            Margin = new Thickness(0, 14, 12, 0)
        };
        var closeButton = new Button
        {
            Content = "关闭",
            IsCancel = true,
            Margin = new Thickness(0, 14, 0, 0)
        };

        void RefreshView()
        {
            titleText.Text = current.Display;
            subText.Text = $"仓库 {current.Warehouse} · 店面 {current.Store} · 一共 {current.Total}{current.Unit}";
            var display = ProductPhotoLoader.Load(service, current.PhotoPath, ProductPhotoLoader.ViewerWidth);
            if (display.HasImage)
            {
                img.Source = display.Image;
                imageHost.Child = img;
                imageHost.Background = (Brush)Application.Current.FindResource("SubtleSurface");
                imageHost.BorderBrush = (Brush)Application.Current.FindResource("Line");
                pickButton.Content = "换一张照片";
            }
            else
            {
                placeholder.Text = display.DetailMessage;
                placeholder.Foreground = PhotoForegroundBrush(display);
                imageHost.Background = PhotoBackgroundBrush(display);
                imageHost.BorderBrush = (Brush)Application.Current.FindResource("Line");
                imageHost.Child = placeholder;
                pickButton.Content = display.IsNone ? "添加照片" : "重选照片";
            }
        }

        var root = new Grid { Margin = new Thickness(18) };
        root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        root.RowDefinitions.Add(new RowDefinition { Height = new GridLength(1, GridUnitType.Star) });
        root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });

        var header = new StackPanel();
        header.Children.Add(titleText);
        header.Children.Add(subText);
        Grid.SetRow(header, 0);
        Grid.SetRow(imageHost, 1);

        var footer = new StackPanel { Orientation = Orientation.Horizontal, HorizontalAlignment = HorizontalAlignment.Right };
        footer.Children.Add(pickButton);
        footer.Children.Add(closeButton);
        Grid.SetRow(footer, 2);

        root.Children.Add(header);
        root.Children.Add(imageHost);
        root.Children.Add(footer);

        var window = new Window
        {
            Title = "查看货品照片",
            Width = 820,
            Height = 640,
            MinWidth = 600,
            MinHeight = 480,
            Owner = owner,
            WindowStartupLocation = WindowStartupLocation.CenterOwner,
            FontSize = 18,
            Content = root
        };

        pickButton.Click += (_, _) =>
        {
            if (!PickAndSaveProductPhoto(window, service, current)) return;
            current = service.GetProduct(current.Id);
            changed = true;
            RefreshView();
        };
        closeButton.Click += (_, _) => window.Close();

        RefreshView();
        WindowChromeHelper.HideMinimizeButton(window);
        window.ShowDialog();
        return changed;
    }

    private static Border BuildPhotoBox(ProductPhotoDisplay display, double width, double height, Action? onClick = null)
    {
        var border = new Border
        {
            Width = width,
            Height = height,
            CornerRadius = new CornerRadius(8),
            BorderThickness = new Thickness(1),
            Padding = new Thickness(4),
            SnapsToDevicePixels = true
        };

        if (display.HasImage)
        {
            border.Background = (Brush)Application.Current.FindResource("SubtleSurface");
            border.BorderBrush = (Brush)Application.Current.FindResource("Line");
            border.Child = new Image
            {
                Source = display.Image,
                Stretch = Stretch.Uniform,
                HorizontalAlignment = HorizontalAlignment.Center,
                VerticalAlignment = VerticalAlignment.Center
            };
        }
        else
        {
            border.Background = PhotoBackgroundBrush(display);
            border.BorderBrush = (Brush)Application.Current.FindResource("Line");
            border.Child = new TextBlock
            {
                Text = display.ShortLabel,
                FontSize = 13,
                FontWeight = display.IsProblem ? FontWeights.Bold : FontWeights.Normal,
                Foreground = PhotoForegroundBrush(display),
                TextAlignment = TextAlignment.Center,
                TextWrapping = TextWrapping.Wrap,
                HorizontalAlignment = HorizontalAlignment.Center,
                VerticalAlignment = VerticalAlignment.Center
            };
        }

        if (onClick != null)
        {
            border.Cursor = Cursors.Hand;
            border.MouseLeftButtonUp += (_, _) => onClick();
        }
        return border;
    }

    /// <summary>业务弹窗顶部的货品核对卡：左边放货品照片，右边放名字、颜色和库存，方便父母操作前一眼确认没选错车。</summary>
    private static Border CreateProductHeaderCard(Window owner, StockService service, Product product, string subtitle)
    {
        var display = ProductPhotoLoader.Load(service, product.PhotoPath, ProductPhotoLoader.PreviewWidth);
        var photoBox = BuildPhotoBox(display, 116, 82, display.HasImage ? () => ShowPhotoViewer(owner, service, product) : null);
        if (display.HasImage) photoBox.ToolTip = "点照片查看大图";

        var info = new StackPanel { VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(12, 0, 0, 0) };
        info.Children.Add(new TextBlock
        {
            Text = product.Display,
            FontWeight = FontWeights.Bold,
            TextWrapping = TextWrapping.Wrap
        });
        info.Children.Add(new TextBlock
        {
            Text = product.Location.Length > 0 ? $"{subtitle} · 放在哪：{product.Location}" : subtitle,
            FontSize = 15,
            Foreground = (Brush)Application.Current.FindResource("Muted"),
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 4, 0, 0)
        });
        if (display.IsProblem)
        {
            info.Children.Add(new TextBlock
            {
                Text = "提示：照片文件不见了或损坏，不影响本次操作。",
                FontSize = 14,
                Foreground = PhotoForegroundBrush(display),
                TextWrapping = TextWrapping.Wrap,
                Margin = new Thickness(0, 4, 0, 0)
            });
        }

        var grid = new Grid();
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        Grid.SetColumn(photoBox, 0);
        Grid.SetColumn(info, 1);
        grid.Children.Add(photoBox);
        grid.Children.Add(info);

        return new Border
        {
            Background = (Brush)Application.Current.FindResource("SubtleSurface"),
            BorderBrush = (Brush)Application.Current.FindResource("Line"),
            BorderThickness = new Thickness(1),
            CornerRadius = new CornerRadius(10),
            Padding = new Thickness(10),
            Margin = new Thickness(0, 0, 0, 8),
            Child = grid
        };
    }

    public static bool Purchase(Window owner, StockService service, Product product)
    {
        var form = new Form("自己填单进货").Build();
        form.AddElement(CreateProductHeaderCard(form.Window, service, product, $"现在仓库 {product.Warehouse}，店面 {product.Store}"));
        var qty = form.Field("进了多少", "1");
        return form.Show(owner, () =>
        {
            service.Commit(DocumentKind.Purchase, "厂家", [new(product.Id, Quantity(qty))], Key());
            return null;
        });
    }

    public static bool Sale(Window owner, StockService service, Product product)
    {
        var form = new Form("零售出货").Build();
        form.AddElement(CreateProductHeaderCard(form.Window, service, product, $"仓库 {product.Warehouse}，店面 {product.Store}（出货优先扣仓库；要批发请点主页「乡镇批发」）"));
        var qty = form.Field("卖了多少（零售）", "1");
        var reason = form.Field("备注 / 收据号（选填）");
        return form.Show(owner, () =>
        {
            var amount = Quantity(qty);
            Rules.Quantity(amount);
            var latest = service.GetProduct(product.Id);
            if (!latest.AllowNegative && latest.Warehouse < amount && latest.Warehouse + latest.Store >= amount)
            {
                var need = amount - latest.Warehouse;
                if (!Confirm(form.Window,
                        $"仓库不够了，但店面还有 {latest.Store} {latest.Unit}",
                        $"仓库只有 {latest.Warehouse} {latest.Unit}，不够这次出货；店面还有 {latest.Store} {latest.Unit}。\n\n可以先从店面拿 {need} {latest.Unit}到仓库，再一起出货，账会自动记好。",
                        $"好，从店面拿 {need} {latest.Unit}来卖", "先不卖了"))
                    throw new BusinessException("没卖出，账没变。可以改小数量，或先关掉这个窗口，点「仓库↔店面调拨」把货搬回仓库再卖。");
                service.Transfer(latest.Id, need, warehouseToStore: false, Key());
            }
            service.Commit(DocumentKind.Sale, "零售", [new(product.Id, amount)], Key(), reason: reason.Text.Trim());
            var after = service.GetProduct(product.Id);
            return after.Warehouse < 0 ? $"提醒：仓库已经卖到 {after.Warehouse} 了，记得补录进货或盘点。" : null;
        });
    }

    public static bool Transfer(Window owner, StockService service, Product product)
    {
        var form = new Form("仓库 ↔ 店面调拨").Build();
        form.AddElement(CreateProductHeaderCard(form.Window, service, product, $"现在仓库 {product.Warehouse}，店面 {product.Store}"));
        var direction = form.Choice("怎么搬", "仓库搬到店面", "店面搬回仓库");
        var qty = form.Field("搬多少", "1");
        return form.Show(owner, () =>
        {
            service.Transfer(product.Id, Quantity(qty), direction.SelectedIndex == 0, Key());
            return null;
        });
    }

    public static bool Adjust(Window owner, StockService service, Product product)
    {
        var form = new Form("盘点校准").Build();
        form.AddElement(CreateProductHeaderCard(form.Window, service, product, $"账上现在是：仓库 {product.Warehouse}，店面 {product.Store}"));
        var warehouse = form.Field("仓库实际数出几件", product.Warehouse.ToString(CultureInfo.InvariantCulture));
        var store = form.Field("店面实际数出几件", product.Store.ToString(CultureInfo.InvariantCulture));
        var reason = form.Field("为什么对不上", "数过了");
        return form.Show(owner, () =>
        {
            service.AdjustStock(product.Id, Quantity(warehouse), Quantity(store), reason.Text, Key());
            return null;
        });
    }

    public static bool MissingMark(Window owner, StockService service, Product product)
    {
        var form = new Form("缺件标记（只作提醒）").Build();
        form.AddElement(CreateProductHeaderCard(form.Window, service, product, "标记只给自己看，不影响卖货，也不扣库存数。"));
        var count = form.Field("有几件缺东西", product.MissingCount.ToString(CultureInfo.InvariantCulture));
        var note = form.Field("缺什么（比如：缺后视镜、缺充电器）", product.MissingNote);
        return form.Show(owner, () => { service.SetMissingMark(product.Id, Quantity(count), note.Text); return null; }, "保存标记", "取消，不保存");
    }

    public static bool ProductDetail(Window owner, StockService service, Product product)
    {
        var form = new Form("货品详情与备注").Build();
        var photoChanged = false;
        form.Note(product.Display);
        form.Note($"仓库 {product.Warehouse} · 店面 {product.Store} · 一共 {product.Total}{product.Unit}" +
                  (product.MissingCount > 0 ? $" · 缺件 {product.MissingCount}（{product.MissingNote}）" : ""), muted: true);

        var previewHost = new ContentControl { Margin = new Thickness(0, 8, 0, 4), HorizontalAlignment = HorizontalAlignment.Left };
        var photoHint = new TextBlock
        {
            FontSize = 15,
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 2, 0, 4),
            Visibility = Visibility.Collapsed
        };
        var pickPhoto = new Button { Margin = new Thickness(0, 4, 8, 4) };
        var viewLarge = new Button { Content = "查看大图", Margin = new Thickness(0, 4, 0, 4), Visibility = Visibility.Collapsed };

        void OpenViewer()
        {
            if (!ShowPhotoViewer(form.Window, service, product)) return;
            product = service.GetProduct(product.Id);
            photoChanged = true;
            RefreshPhoto();
        }

        void RefreshPhoto()
        {
            var display = ProductPhotoLoader.Load(service, product.PhotoPath, ProductPhotoLoader.PreviewWidth);
            previewHost.Content = BuildPhotoBox(display, 240, 160, display.HasImage ? OpenViewer : null);
            pickPhoto.Content = display.Status switch
            {
                ProductPhotoStatus.Ready => "换一张照片",
                ProductPhotoStatus.None => "给这件货选一张照片",
                _ => "重选照片"
            };
            viewLarge.Visibility = display.HasImage ? Visibility.Visible : Visibility.Collapsed;
            if (display.IsProblem)
            {
                photoHint.Text = display.DetailMessage;
                photoHint.Foreground = PhotoForegroundBrush(display);
                photoHint.Visibility = Visibility.Visible;
            }
            else
            {
                photoHint.Visibility = Visibility.Collapsed;
            }
        }

        pickPhoto.Click += (_, _) =>
        {
            if (!PickAndSaveProductPhoto(form.Window, service, product)) return;
            product = service.GetProduct(product.Id);
            photoChanged = true;
            RefreshPhoto();
        };
        viewLarge.Click += (_, _) => OpenViewer();

        RefreshPhoto();
        form.AddElement(previewHost);
        form.AddElement(photoHint);
        var photoButtons = new StackPanel { Orientation = Orientation.Horizontal };
        photoButtons.Children.Add(pickPhoto);
        photoButtons.Children.Add(viewLarge);
        form.AddElement(photoButtons);

        var alias = form.Field("俗名 / 店里叫法（优先显示，如：路行M3 亮红 带尾箱、60V22A 电池，随时可改）", product.Alias);
        var location = form.Field("放在哪（比如：靠墙第二排、后院、店门口，没有可空着）", product.Location);
        var note = form.Field("备注（其他补充说明，比如：少反光镜，可空着）", product.Note);
        var fit = form.Field("适配车型（多种车用顿号“、”隔开，搜车型也能找到）", product.FitModels);
        var active = new CheckBox
        {
            Content = "正在卖（去掉勾选就是停用，旧账不动、列表不显示）",
            IsChecked = product.Active,
            Margin = new Thickness(0, 14, 0, 0)
        };
        form.AddElement(active);

        var saved = form.Show(owner, () =>
        {
            service.UpdateProductExtras(product.Id, note.Text, fit.Text, location.Text, alias.Text);
            if ((active.IsChecked == true) != product.Active)
                service.UpdateProduct(product.Id, product.Name, product.Spec, active.IsChecked == true);
            return null;
        }, "保存修改", "取消，不保存");
        return saved || photoChanged;
    }

    /// <summary>新建货品/配件弹窗里可选的照片选择区，选完先预览，保存货品时再一起入库。</summary>
    private static Func<string?> AddOptionalPhotoPicker(Form form)
    {
        string? selectedPath = null;
        form.Note("货品照片（可以现在选，也可以以后随时补）", muted: false);
        var previewHost = new ContentControl { HorizontalAlignment = HorizontalAlignment.Left, Margin = new Thickness(0, 4, 0, 6) };
        var pickBtn = new Button { Content = "选一张照片", Margin = new Thickness(0, 0, 10, 0) };
        var clearBtn = new Button { Content = "先不配了", Visibility = Visibility.Collapsed };

        void RefreshPreview()
        {
            var display = ProductPhotoLoader.LoadLocalPreview(selectedPath, ProductPhotoLoader.PreviewWidth);
            previewHost.Content = BuildPhotoBox(display, 160, 108);
            pickBtn.Content = selectedPath == null ? "选一张照片" : "换一张照片";
            clearBtn.Visibility = selectedPath == null ? Visibility.Collapsed : Visibility.Visible;
        }

        pickBtn.Click += (_, _) =>
        {
            var dlg = new OpenFileDialog { Filter = "图片文件|*.jpg;*.jpeg;*.png", Title = "选货品照片" };
            if (dlg.ShowDialog(form.Window) != true) return;
            var check = ProductPhotoLoader.LoadLocalPreview(dlg.FileName, ProductPhotoLoader.PreviewWidth);
            if (check.IsProblem)
            {
                MessageBox.Show(form.Window, check.DetailMessage, "照片打不开", MessageBoxButton.OK, MessageBoxImage.Warning);
                return;
            }
            selectedPath = dlg.FileName;
            RefreshPreview();
        };
        clearBtn.Click += (_, _) =>
        {
            selectedPath = null;
            RefreshPreview();
        };

        RefreshPreview();
        form.AddElement(previewHost);
        var btnRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 0, 0, 6) };
        btnRow.Children.Add(pickBtn);
        btnRow.Children.Add(clearBtn);
        form.AddElement(btnRow);
        return () => selectedPath;
    }

    public static bool NewProduct(Window owner, StockService service, string title = "新建货品并进货", string defaultQuantity = "0")
    {
        var form = new Form(title).Build();
        var type = form.Choice("是什么货", "成车", "电池", "充电器", "配件（附件）");
        var name = form.Field("名称 / 型号");
        var spec = form.Field("规格（比如 48V20Ah）");
        var color = form.Field("颜色（电池和充电器不用填）");
        var code = form.Field("编码（没有可空着）");
        var qty = form.Field("先进多少（可以先填 0）", defaultQuantity);
        var alias = form.Field("俗名 / 店里叫法（优先显示，如：路行M3 红 带尾箱，可空着）");
        var location = form.Field("放在哪（比如：靠墙第二排、后院、店门口，可空着）");
        var note = form.Field("备注（其他补充说明，可空着）");
        var getPhoto = AddOptionalPhotoPicker(form);
        void SyncColorState()
        {
            var noColor = type.SelectedIndex is 1 or 2;
            color.IsEnabled = !noColor;
            if (noColor) color.Text = "";
        }
        type.SelectionChanged += (_, _) => SyncColorState();
        SyncColorState();
        var types = new[] { ProductType.Vehicle, ProductType.Battery, ProductType.Charger, ProductType.Accessory };
        // 弹窗内固定提交键：入账后写位置/照片失败重试时，靠幂等键避免重复建档进货。
        var submitKey = Key();
        return form.Show(owner, () =>
        {
            if (location.Text.Trim().Length > 120)
                throw new BusinessException("「放在哪」最多写 120 字，写简短好记的位置就行。");
            var photoCheck = ProductPhotoLoader.LoadLocalPreview(getPhoto(), ProductPhotoLoader.PreviewWidth);
            if (photoCheck.IsProblem)
                throw new BusinessException(photoCheck.DetailMessage);
            var productId = service.PurchaseNewProduct(types[type.SelectedIndex], name.Text, spec.Text, color.Text, code.Text, Quantity(qty), submitKey);
            if (!string.IsNullOrWhiteSpace(location.Text) || !string.IsNullOrWhiteSpace(note.Text) || !string.IsNullOrWhiteSpace(alias.Text))
                service.UpdateProductExtras(productId, note.Text, "", location.Text, alias.Text);
            var photo = getPhoto();
            if (!string.IsNullOrWhiteSpace(photo))
                service.SetProductPhoto(productId, photo);
            return null;
        });
    }

    public static bool NewAccessory(Window owner, StockService service)
    {
        var form = new Form("配件建档").Build();
        form.Note("配件只要写型号或名字，别的信息以后慢慢补。", muted: true);
        var name = form.Field("型号 / 名字");
        var alias = form.Field("俗名 / 店里叫法（优先显示，如：M3靠背 亮红，可空着）");
        var location = form.Field("放在哪（比如：货架二层、工具箱，可空着）");
        var note = form.Field("备注（其他补充说明，可空着）");
        var fit = form.Field("能装什么车（知道再填，搜车型也能找到）");
        var qty = form.Field("仓库有几件", "0");
        var getPhoto = AddOptionalPhotoPicker(form);
        var submitKey = Key();
        return form.Show(owner, () =>
        {
            if (location.Text.Trim().Length > 120)
                throw new BusinessException("「放在哪」最多写 120 字，写简短好记的位置就行。");
            var accId = service.CreateAccessory(name.Text, note.Text, fit.Text, Quantity(qty), 0, photoSource: getPhoto(), key: submitKey);
            if (!string.IsNullOrWhiteSpace(location.Text) || !string.IsNullOrWhiteSpace(alias.Text))
                service.UpdateProductExtras(accId, note.Text, fit.Text, location.Text, alias.Text);
            return null;
        }, "建好配件", "取消，不建了");
    }

    public static bool VoidRecent(Window owner, StockService service)
    {
        var today = DateOnly.FromDateTime(DateTime.Now);
        var docs = service.QueryPage(new QueryFilter(today.AddDays(-30), today, Status: StatusFilter.Valid), 0, 100).Items
            .Where(d => d.Kind is DocumentKind.Purchase or DocumentKind.Sale).ToList();
        if (docs.Count == 0)
        {
            MessageBox.Show(owner, "最近 30 天没有可以作废的进货或出货单，什么都不用做。\n\n要作废更早的单，先去「查单据」页找到它，再点「作废选中单据」。", "没有能作废的单");
            return false;
        }
        var form = new Form("作废单据").Build();
        form.Note("作废后库存会恢复成记这笔之前的样子，原单还留着能查账。\n想好了再点右边红色按钮；点错了就点左边按钮回去，什么都不会变。", muted: true);
        var labels = docs.Select(d => FormatDocLabel(d, today)).ToArray();
        var choice = form.Choice("选要作废的那一单", labels);
        var reason = form.Field("为什么作废", "记错了");
        return form.Show(owner, () =>
        {
            service.Void(docs[choice.SelectedIndex].Id, reason.Text, Key());
            return null;
        }, "确认作废这笔", "点错了，不作废", danger: true);
    }

    public static bool VoidDocument(Window owner, StockService service, DocumentRecord doc)
    {
        if (doc.Status == RecordStatus.Voided || doc.Kind is not (DocumentKind.Purchase or DocumentKind.Sale))
        {
            MessageBox.Show(owner, "这张单据已经作废了，或者是调拨/盘点记录，不能在这里作废，账没变。\n\n请在左边另选一张进货或出货单。", "这张不能作废");
            return false;
        }
        var form = new Form("作废这张单据").Build();
        form.Note(FormatDocLabel(doc, DateOnly.FromDateTime(DateTime.Now)));
        form.Note("作废后会按原单把库存恢复成记这笔之前的样子，原单还留着能查账。\n想好了再点右边红色按钮；点错了就点左边按钮回去，什么都不会变。", muted: true);
        var reason = form.Field("为什么作废", "记错了");
        return form.Show(owner, () =>
        {
            service.Void(doc.Id, reason.Text, Key());
            return null;
        }, "确认作废这笔", "点错了，不作废", danger: true);
    }

    /// <summary>查看进货单原单照片（支持多张切换）。</summary>
    public static void ShowAttachmentViewer(Window owner, StockService service, DocumentRecord doc)
    {
        if (doc.Attachments.Count == 0)
        {
            MessageBox.Show(owner, "这张单据没有附带原单照片。", "没有照片", MessageBoxButton.OK, MessageBoxImage.Information);
            return;
        }
        var index = 0;
        var title = new TextBlock { FontSize = 18, FontWeight = FontWeights.Bold };
        var img = new Image { Stretch = Stretch.Uniform, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center };
        var placeholder = new TextBlock { FontSize = 17, TextWrapping = TextWrapping.Wrap, TextAlignment = TextAlignment.Center, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center, Margin = new(24) };
        var host = new Border
        {
            Background = (Brush)Application.Current.FindResource("SubtleSurface"),
            BorderBrush = (Brush)Application.Current.FindResource("Line"),
            BorderThickness = new(1),
            CornerRadius = new(10),
            Padding = new(10),
            MinHeight = 400
        };
        var prevBtn = new Button { Content = "上一张", Margin = new(0, 12, 8, 0) };
        var nextBtn = new Button { Content = "下一张", Margin = new(0, 12, 8, 0) };
        var closeBtn = new Button { Content = "关闭", IsCancel = true, Margin = new(0, 12, 0, 0) };

        void Refresh()
        {
            title.Text = $"原单照片（第 {index + 1} / {doc.Attachments.Count} 张） · {DocumentDisplay.FormatCategorySummary(doc.Lines)}";
            prevBtn.IsEnabled = index > 0;
            nextBtn.IsEnabled = index < doc.Attachments.Count - 1;
            var display = ProductPhotoLoader.Load(service, doc.Attachments[index], ProductPhotoLoader.ViewerWidth);
            if (display.HasImage)
            {
                img.Source = display.Image;
                host.Child = img;
            }
            else
            {
                placeholder.Text = display.DetailMessage;
                placeholder.Foreground = PhotoForegroundBrush(display);
                host.Child = placeholder;
            }
        }

        prevBtn.Click += (_, _) => { if (index > 0) { index--; Refresh(); } };
        nextBtn.Click += (_, _) => { if (index < doc.Attachments.Count - 1) { index++; Refresh(); } };

        var root = new Grid { Margin = new(16) };
        root.RowDefinitions.Add(new() { Height = GridLength.Auto });
        root.RowDefinitions.Add(new() { Height = new(1, GridUnitType.Star) });
        root.RowDefinitions.Add(new() { Height = GridLength.Auto });
        title.Margin = new(0, 0, 0, 10);
        Grid.SetRow(title, 0);
        Grid.SetRow(host, 1);
        var footer = new StackPanel { Orientation = Orientation.Horizontal, HorizontalAlignment = HorizontalAlignment.Right };
        if (doc.Attachments.Count > 1) { footer.Children.Add(prevBtn); footer.Children.Add(nextBtn); }
        footer.Children.Add(closeBtn);
        Grid.SetRow(footer, 2);
        root.Children.Add(title);
        root.Children.Add(host);
        root.Children.Add(footer);

        var window = new Window
        {
            Title = "查看原单照片",
            Width = 900,
            Height = 700,
            MinWidth = 640,
            MinHeight = 500,
            Owner = owner,
            WindowStartupLocation = WindowStartupLocation.CenterOwner,
            Content = root
        };
        closeBtn.Click += (_, _) => window.Close();
        Refresh();
        WindowChromeHelper.HideMinimizeButton(window);
        window.ShowDialog();
    }

    private static string FormatDocLabel(DocumentRecord d, DateOnly today)
    {
        var time = DateTimeOffset.TryParse(d.OccurredAt, CultureInfo.InvariantCulture, DateTimeStyles.RoundtripKind, out var dto)
            ? (DateOnly.FromDateTime(dto.ToLocalTime().DateTime) == today ? $"今天 {dto.ToLocalTime():HH:mm}" : $"{dto.ToLocalTime():MM-dd HH:mm}")
            : d.Number;
        var summary = d.Lines.Count > 1
            ? $"{DocumentDisplay.FormatCategorySummary(d.Lines)}（共 {d.Lines.Count} 项）"
            : string.Join("；", d.Lines.Select(l => $"{DocumentDisplay.FormatLineTitle(l, null)} ×{l.Quantity}".Trim()));
        return $"[{time}] {Rules.KindName(d.Kind)}（{d.Channel}）{summary}";
    }
}
