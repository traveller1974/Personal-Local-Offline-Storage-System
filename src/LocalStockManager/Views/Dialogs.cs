using System.Windows;
using System.Windows.Controls;
using LocalStockManager.Core;

namespace LocalStockManager.Views;

/// <summary>手工业务弹窗：大字、少步骤、全中文大白话。识别/设置弹窗在阶段3/4。</summary>
public static class Dialogs
{
    private static string Key() => Guid.NewGuid().ToString("N");

    private sealed class Form(string title)
    {
        public Window Window { get; } = new() { Title = title, Width = 560, SizeToContent = SizeToContent.Height, WindowStartupLocation = WindowStartupLocation.CenterOwner, FontSize = 18 };
        private readonly StackPanel panel = new() { Margin = new Thickness(20) };
        public Form Build() { Window.Content = panel; return this; }
        public TextBox Field(string label, string value = "")
        {
            panel.Children.Add(new TextBlock { Text = label, Margin = new Thickness(0, 10, 0, 4) });
            var box = new TextBox { Text = value }; panel.Children.Add(box); return box;
        }
        public ComboBox Choice(string label, params string[] items)
        {
            panel.Children.Add(new TextBlock { Text = label, Margin = new Thickness(0, 10, 0, 4) });
            var box = new ComboBox { ItemsSource = items, SelectedIndex = 0 }; panel.Children.Add(box); return box;
        }
        public TextBlock Note(string text)
        {
            var block = new TextBlock { Text = text, TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0, 10, 0, 0) };
            panel.Children.Add(block); return block;
        }
        public bool Show(Window owner, Func<string?> submit)
        {
            var error = Note("");
            var ok = new Button { Content = "确定记账", Style = (Style)Application.Current.FindResource("Primary"), Margin = new Thickness(0, 16, 8, 0) };
            var cancel = new Button { Content = "取消", Margin = new Thickness(0, 16, 0, 0) };
            ok.Click += (_, _) =>
            {
                try { var message = submit(); if (message != null) MessageBox.Show(Window, message, "提醒", MessageBoxButton.OK, MessageBoxImage.Warning); Window.DialogResult = true; }
                catch (BusinessException ex) { error.Text = ex.Message; }
                catch (FormatException) { error.Text = "数量请填整数。"; }
            };
            cancel.Click += (_, _) => Window.DialogResult = false;
            var row = new StackPanel { Orientation = Orientation.Horizontal }; row.Children.Add(ok); row.Children.Add(cancel);
            panel.Children.Add(row); Window.Owner = owner;
            return Window.ShowDialog() == true;
        }
    }

    private static long Quantity(TextBox box) => long.Parse(box.Text.Trim());

    public static bool Purchase(Window owner, StockService service, Product product)
    {
        var form = new Form("进货").Build();
        form.Note(product.Display);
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
        form.Note(product.Display + $"（仓库 {product.Warehouse}，店面 {product.Store}；出货只扣仓库）");
        var channel = form.Choice("卖给谁", "零售", "批发");
        var qty = form.Field("卖了多少", "1");
        return form.Show(owner, () =>
        {
            service.Commit(DocumentKind.Sale, (string)channel.SelectedItem, [new(product.Id, Quantity(qty))], Key());
            var after = service.GetProduct(product.Id);
            return after.Warehouse < 0 ? $"提醒：仓库已经卖到 {after.Warehouse} 了，记得补录进货或盘点。" : null;
        });
    }

    public static bool Transfer(Window owner, StockService service, Product product)
    {
        var form = new Form("调拨").Build();
        form.Note(product.Display + $"（仓库 {product.Warehouse}，店面 {product.Store}）");
        var direction = form.Choice("怎么调", "仓库搬到店面", "店面搬回仓库");
        var qty = form.Field("调多少", "1");
        return form.Show(owner, () =>
        {
            service.Transfer(product.Id, Quantity(qty), direction.SelectedIndex == 0, Key());
            return null;
        });
    }

    public static bool Adjust(Window owner, StockService service, Product product)
    {
        var form = new Form("盘点").Build();
        form.Note(product.Display + $"（账上仓库 {product.Warehouse}，店面 {product.Store}）");
        var warehouse = form.Field("仓库实际有几件", product.Warehouse.ToString());
        var store = form.Field("店面实际有几件", product.Store.ToString());
        var reason = form.Field("为什么对不上", "数过了");
        return form.Show(owner, () =>
        {
            service.AdjustStock(product.Id, Quantity(warehouse), Quantity(store), reason.Text, Key());
            return null;
        });
    }

    public static bool MissingMark(Window owner, StockService service, Product product)
    {
        var form = new Form("缺件标记（只作参考）").Build();
        form.Note(product.Display + "。标记不影响卖货和库存数，只是提醒自己。");
        var count = form.Field("有几件缺东西", product.MissingCount.ToString());
        var note = form.Field("缺什么", product.MissingNote);
        return form.Show(owner, () => { service.SetMissingMark(product.Id, Quantity(count), note.Text); return null; });
    }

    public static bool NewProduct(Window owner, StockService service)
    {
        var form = new Form("新建货品并进货").Build();
        var type = form.Choice("是什么货", "成车", "电池", "充电器", "附件");
        var name = form.Field("名称/型号");
        var spec = form.Field("规格");
        var color = form.Field("颜色（电池充电器不填）");
        var code = form.Field("编码");
        var qty = form.Field("先进多少（可以填0）", "0");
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
        form.Note("配件只要写型号，别的以后慢慢补。");
        var name = form.Field("型号/名字");
        var note = form.Field("备注");
        var fit = form.Field("能装什么车（知道再填）");
        var qty = form.Field("仓库有几件", "0");
        return form.Show(owner, () =>
        {
            service.CreateAccessory(name.Text, note.Text, fit.Text, Quantity(qty), 0, key: Key());
            return null;
        });
    }

    public static bool VoidRecent(Window owner, StockService service)
    {
        var today = DateOnly.FromDateTime(DateTime.Now);
        var docs = service.QueryPage(new QueryFilter(today.AddDays(-30), today, Status: StatusFilter.Valid), 0, 100).Items
            .Where(d => d.Kind is DocumentKind.Purchase or DocumentKind.Sale).ToList();
        if (docs.Count == 0) { MessageBox.Show(owner, "最近30天没有可以作废的进货/出货单。", "作废"); return false; }
        var form = new Form("作废单据").Build();
        var labels = docs.Select(d => $"{d.Number} {Rules.KindName(d.Kind)} {d.Channel} " +
            string.Join("；", d.Lines.Select(l => $"{l.Name}×{l.Quantity}"))).ToArray();
        var choice = form.Choice("选要作废的单", labels);
        var reason = form.Field("为什么作废", "记错了");
        return form.Show(owner, () => { service.Void(docs[choice.SelectedIndex].Id, reason.Text, Key()); return null; });
    }
}
