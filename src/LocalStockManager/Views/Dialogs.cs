using System.Globalization;
using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using LocalStockManager.Core;
using LocalStockManager.Platform;
using Microsoft.Win32;

namespace LocalStockManager.Views;

/// <summary>手工业务弹窗：大字、少步骤、全中文大白话，适配高分屏不超界。</summary>
public static class Dialogs
{
    private static string Key() => Guid.NewGuid().ToString("N");

    private sealed class Form(string title)
    {
        public Window Window { get; } = new()
        {
            Title = title,
            Width = 560,
            MaxHeight = 650,
            SizeToContent = SizeToContent.Height,
            WindowStartupLocation = WindowStartupLocation.CenterOwner,
            FontSize = 18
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

        public ComboBox Choice(string label, params string[] items)
        {
            panel.Children.Add(new TextBlock
            {
                Text = label,
                FontWeight = FontWeights.SemiBold,
                Margin = new Thickness(0, 12, 0, 4)
            });
            var box = new ComboBox { ItemsSource = items, SelectedIndex = 0 };
            firstInput ??= box;
            panel.Children.Add(box);
            return box;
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

        public bool Show(Window owner, Func<string?> submit, string okText = "确定记账")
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
                Style = (Style)Application.Current.FindResource("Primary"),
                IsDefault = true,
                Margin = new Thickness(0, 16, 10, 0)
            };
            var cancel = new Button
            {
                Content = "取消",
                IsCancel = true,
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
                catch (BusinessException ex) { error.Text = ex.Message; }
                catch (FormatException) { error.Text = "数量请填整数（比如 1、2、5）。"; }
                catch (OverflowException) { error.Text = "数量太大了，请检查是不是多打了数字。"; }
            };
            cancel.Click += (_, _) => Window.DialogResult = false;
            var row = new StackPanel { Orientation = Orientation.Horizontal };
            row.Children.Add(ok);
            row.Children.Add(cancel);
            panel.Children.Add(row);
            Window.Owner = owner;
            if (firstInput != null)
                Window.Loaded += (_, _) =>
                {
                    firstInput.Focus();
                    if (firstInput is TextBox tb) tb.SelectAll();
                };
            return Window.ShowDialog() == true;
        }
    }

    private static long Quantity(TextBox box) => long.Parse(box.Text.Trim(), CultureInfo.InvariantCulture);

    public static bool Purchase(Window owner, StockService service, Product product)
    {
        var form = new Form("手工进货").Build();
        form.Note(product.Display);
        form.Note($"现在仓库 {product.Warehouse}，店面 {product.Store}", muted: true);
        var qty = form.Field("进了多少", "1");
        return form.Show(owner, () =>
        {
            service.Commit(DocumentKind.Purchase, "厂家", [new(product.Id, Quantity(qty))], Key());
            return null;
        });
    }

    public static bool Sale(Window owner, StockService service, Product product)
    {
        var form = new Form("出货").Build();
        form.Note(product.Display);
        form.Note($"仓库 {product.Warehouse}，店面 {product.Store}（出货优先扣仓库）", muted: true);
        var channel = form.Choice("卖给谁", "零售", "批发");
        var qty = form.Field("卖了多少", "1");
        return form.Show(owner, () =>
        {
            var amount = Quantity(qty);
            Rules.Quantity(amount);
            var latest = service.GetProduct(product.Id);
            if (!latest.AllowNegative && latest.Warehouse < amount && latest.Warehouse + latest.Store >= amount)
            {
                var need = amount - latest.Warehouse;
                if (MessageBox.Show(form.Window,
                        $"仓库只有 {latest.Warehouse} {latest.Unit}，但店面还有 {latest.Store} {latest.Unit}。\n\n要自动从店面拿 {need} {latest.Unit}到仓库再出货吗？",
                        "仓库不够，店面有货", MessageBoxButton.YesNo, MessageBoxImage.Question) != MessageBoxResult.Yes)
                    throw new BusinessException("已取消出货。需要先从店面调拨，或改小数量。");
                service.Transfer(latest.Id, need, warehouseToStore: false, Key());
            }
            service.Commit(DocumentKind.Sale, (string)channel.SelectedItem, [new(product.Id, amount)], Key());
            var after = service.GetProduct(product.Id);
            return after.Warehouse < 0 ? $"提醒：仓库已经卖到 {after.Warehouse} 了，记得补录进货或盘点。" : null;
        });
    }

    public static bool Transfer(Window owner, StockService service, Product product)
    {
        var form = new Form("仓库 ↔ 店面调拨").Build();
        form.Note(product.Display);
        form.Note($"现在仓库 {product.Warehouse}，店面 {product.Store}", muted: true);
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
        form.Note(product.Display);
        form.Note($"账上现在是：仓库 {product.Warehouse}，店面 {product.Store}", muted: true);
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
        form.Note(product.Display);
        form.Note("标记只给自己看，不影响卖货，也不扣库存数。", muted: true);
        var count = form.Field("有几件缺东西", product.MissingCount.ToString(CultureInfo.InvariantCulture));
        var note = form.Field("缺什么（比如：缺后视镜、缺充电器）", product.MissingNote);
        return form.Show(owner, () => { service.SetMissingMark(product.Id, Quantity(count), note.Text); return null; }, "保存标记");
    }

    public static bool ProductDetail(Window owner, StockService service, Product product)
    {
        var form = new Form("货品详情与备注").Build();
        form.Note(product.Display);
        form.Note($"仓库 {product.Warehouse} · 店面 {product.Store} · 一共 {product.Total}{product.Unit}" +
                  (product.MissingCount > 0 ? $" · 缺件 {product.MissingCount}（{product.MissingNote}）" : ""), muted: true);

        var photoBox = new Image
        {
            MaxHeight = 160,
            Stretch = Stretch.Uniform,
            Margin = new Thickness(0, 8, 0, 4),
            Visibility = Visibility.Collapsed
        };
        void LoadPhotoPreview(string? relative)
        {
            if (string.IsNullOrWhiteSpace(relative)) return;
            try
            {
                var full = service.AttachmentPath(relative);
                if (File.Exists(full))
                {
                    photoBox.Source = ImagePrep.Load(full);
                    photoBox.Visibility = Visibility.Visible;
                }
            }
            catch { /* 照片打不开不影响改备注 */ }
        }
        LoadPhotoPreview(product.PhotoPath);
        form.AddElement(photoBox);

        var pickPhoto = new Button { Content = product.PhotoPath == null ? "给这件货拍/选一张照片" : "换一张参考照片", Margin = new Thickness(0, 6, 0, 4) };
        pickPhoto.Click += (_, _) =>
        {
            var dlg = new OpenFileDialog { Filter = "照片|*.jpg;*.jpeg;*.png", Title = "选货品照片" };
            if (dlg.ShowDialog(form.Window) != true) return;
            try
            {
                service.SetProductPhoto(product.Id, dlg.FileName);
                product = service.GetProduct(product.Id);
                LoadPhotoPreview(product.PhotoPath);
            }
            catch (BusinessException ex) { MessageBox.Show(form.Window, ex.Message, "提醒"); }
        };
        form.AddElement(pickPhoto);

        var note = form.Field("备注（随时记几句）", product.Note);
        var fit = form.Field("适配车型（多种车用顿号“、”隔开）", product.FitModels);
        var active = new CheckBox
        {
            Content = "正在卖（去掉勾选就是停用，旧账不动、列表不显示）",
            IsChecked = product.Active,
            Margin = new Thickness(0, 14, 0, 0)
        };
        form.AddElement(active);

        return form.Show(owner, () =>
        {
            service.UpdateProductExtras(product.Id, note.Text, fit.Text);
            if ((active.IsChecked == true) != product.Active)
                service.UpdateProduct(product.Id, product.Name, product.Spec, active.IsChecked == true);
            return null;
        }, "保存修改");
    }

    public static bool NewProduct(Window owner, StockService service)
    {
        var form = new Form("新建货品并进货").Build();
        var type = form.Choice("是什么货", "成车", "电池", "充电器", "配件（附件）");
        var name = form.Field("名称 / 型号");
        var spec = form.Field("规格（比如 48V20Ah）");
        var color = form.Field("颜色（电池和充电器不用填）");
        var code = form.Field("编码（没有可空着）");
        var qty = form.Field("先进多少（可以先填 0）", "0");
        void SyncColorState()
        {
            var noColor = type.SelectedIndex is 1 or 2;
            color.IsEnabled = !noColor;
            if (noColor) color.Text = "";
        }
        type.SelectionChanged += (_, _) => SyncColorState();
        SyncColorState();
        var types = new[] { ProductType.Vehicle, ProductType.Battery, ProductType.Charger, ProductType.Accessory };
        return form.Show(owner, () =>
        {
            service.PurchaseNewProduct(types[type.SelectedIndex], name.Text, spec.Text, color.Text, code.Text, Quantity(qty), Key());
            return null;
        });
    }

    public static bool NewAccessory(Window owner, StockService service)
    {
        var form = new Form("配件建档").Build();
        form.Note("配件只要写型号或名字，别的信息以后慢慢补。", muted: true);
        var name = form.Field("型号 / 名字");
        var note = form.Field("备注（写清放在哪或干嘛用）");
        var fit = form.Field("能装什么车（知道再填）");
        var qty = form.Field("仓库有几件", "0");
        return form.Show(owner, () =>
        {
            service.CreateAccessory(name.Text, note.Text, fit.Text, Quantity(qty), 0, key: Key());
            return null;
        }, "建好配件");
    }

    public static bool VoidRecent(Window owner, StockService service)
    {
        var today = DateOnly.FromDateTime(DateTime.Now);
        var docs = service.QueryPage(new QueryFilter(today.AddDays(-30), today, Status: StatusFilter.Valid), 0, 100).Items
            .Where(d => d.Kind is DocumentKind.Purchase or DocumentKind.Sale).ToList();
        if (docs.Count == 0)
        {
            MessageBox.Show(owner, "最近 30 天没有可以作废的进货或出货单。", "作废单据");
            return false;
        }
        var form = new Form("作废单据").Build();
        form.Note("作废后会把库存恢复回去，原单保留在记录里供查账。", muted: true);
        var labels = docs.Select(d => FormatDocLabel(d, today)).ToArray();
        var choice = form.Choice("选要作废的那一单", labels);
        var reason = form.Field("为什么作废", "记错了");
        return form.Show(owner, () =>
        {
            service.Void(docs[choice.SelectedIndex].Id, reason.Text, Key());
            return null;
        }, "确认作废");
    }

    public static bool VoidDocument(Window owner, StockService service, DocumentRecord doc)
    {
        if (doc.Status == RecordStatus.Voided || doc.Kind is not (DocumentKind.Purchase or DocumentKind.Sale))
        {
            MessageBox.Show(owner, "这张单据已经作废了，或者属于调拨/盘点记录，不能在这里作废。", "提醒");
            return false;
        }
        var form = new Form("作废这张单据").Build();
        form.Note(FormatDocLabel(doc, DateOnly.FromDateTime(DateTime.Now)));
        form.Note("作废后会按原单把库存恢复回去。", muted: true);
        var reason = form.Field("为什么作废", "记错了");
        return form.Show(owner, () =>
        {
            service.Void(doc.Id, reason.Text, Key());
            return null;
        }, "确认作废");
    }

    private static string FormatDocLabel(DocumentRecord d, DateOnly today)
    {
        var time = DateTimeOffset.TryParse(d.OccurredAt, CultureInfo.InvariantCulture, DateTimeStyles.RoundtripKind, out var dto)
            ? (DateOnly.FromDateTime(dto.ToLocalTime().DateTime) == today ? $"今天 {dto.ToLocalTime():HH:mm}" : $"{dto.ToLocalTime():MM-dd HH:mm}")
            : d.Number;
        return $"[{time}] {Rules.KindName(d.Kind)}（{d.Channel}）" +
               string.Join("；", d.Lines.Select(l => $"{l.Name} {l.Spec}×{l.Quantity}".Trim()));
    }
}
