using System.IO;
using System.Windows;
using System.Windows.Controls;
using LocalStockManager.Core;
using LocalStockManager.Platform;
using Microsoft.Win32;
using Shared = LocalStockManager.Core.Recognition;

namespace LocalStockManager.Views;

/// <summary>更多设置（次要入口，日常记账不用进来）：识别、备份导出、练手陪练。
/// 全中文大白话；密钥只经 DPAPI 加密存本机，不进备份/诊断包/日志。待 Windows 验收。</summary>
public sealed class SettingsWindow : Window
{
    private readonly StockService service;
    private readonly TextBlock status = new() { TextWrapping = TextWrapping.Wrap, FontSize = 18, Margin = new(0, 12, 0, 0) };
    private CancellationTokenSource? exportCts;

    public SettingsWindow(StockService service)
    {
        this.service = service;
        Title = "更多设置（平时不用动）"; Width = 760; Height = 820;
        WindowStartupLocation = WindowStartupLocation.CenterOwner;
        var panel = new StackPanel { Margin = new(20) };
        panel.Children.Add(new TextBlock
        {
            Text = "这里一般由家人预先填好。平时记账不用进来，点错了直接关掉就行，不会弄坏账。",
            TextWrapping = TextWrapping.Wrap, FontSize = 18
        });
        RecognitionSection(panel);
        BackupSection(panel);
        PracticeSection(panel);
        panel.Children.Add(status);
        Content = new ScrollViewer { Content = panel, VerticalScrollBarVisibility = ScrollBarVisibility.Auto };
    }

    private static TextBlock Head(string text) => new()
    { Text = text, FontSize = 22, FontWeight = FontWeights.Bold, Margin = new(0, 24, 0, 8) };
    private static TextBlock Label(string text) => new() { Text = text, Margin = new(0, 10, 0, 4), FontSize = 17 };
    private Button Btn(StackPanel panel, string text, Action click, bool primary = false)
    {
        var button = new Button { Content = text, Margin = new(0, 10, 8, 0) };
        if (primary) button.Style = (Style)Application.Current.FindResource("Primary");
        button.Click += (_, _) => Guard(click);
        panel.Children.Add(button); return button;
    }
    private void Guard(Action action)
    {
        try { action(); }
        catch (BusinessException ex) { status.Text = ex.Message; }
        catch (OperationCanceledException) { status.Text = "已取消，原来的文件没有动。"; }
        catch (Exception) { status.Text = "没做成，原来的账没有动。可以导出诊断包发给家人看看。"; }
    }
    private string? SavePath(string title, string filter, string name)
    {
        var dialog = new SaveFileDialog { Title = title, Filter = filter, FileName = name };
        return dialog.ShowDialog(this) == true ? dialog.FileName : null;
    }
    private string? OpenPath(string title, string filter)
    {
        var dialog = new OpenFileDialog { Title = title, Filter = filter };
        return dialog.ShowDialog(this) == true ? dialog.FileName : null;
    }

    private void RecognitionSection(StackPanel panel)
    {
        var settings = RecognitionSettings.Load(service.DataDirectory);
        panel.Children.Add(Head("拍照识别"));
        var provider = new ComboBox { ItemsSource = new[] { "千问（便宜，默认）", "DeepSeek（认不准时用）" },
            SelectedIndex = settings.DefaultProvider == "DeepSeek" ? 1 : 0 };
        panel.Children.Add(Label("平时先用哪个识别")); panel.Children.Add(provider);
        var qwenKey = new PasswordBox { Password = settings.QwenKey, FontSize = 17, MinHeight = 48 };
        var deepSeekKey = new PasswordBox { Password = settings.DeepSeekKey, FontSize = 17, MinHeight = 48 };
        var endpoint = new TextBox { Text = settings.QwenEndpoint };
        var workspace = new TextBox { Text = settings.Workspace };
        panel.Children.Add(Label("千问密钥")); panel.Children.Add(qwenKey);
        panel.Children.Add(Label("DeepSeek 密钥")); panel.Children.Add(deepSeekKey);
        panel.Children.Add(Label("千问服务地址（家人填的，不要改）")); panel.Children.Add(endpoint);
        panel.Children.Add(Label("千问业务空间（没有就空着）")); panel.Children.Add(workspace);
        var supplement = new CheckBox { Content = "识别不全时自动再补充一次（会多花一次的钱，默认关）",
            IsChecked = settings.SupplementEnabled, FontSize = 17, Margin = new(0, 14, 0, 0) };
        panel.Children.Add(supplement);
        var learning = new CheckBox { Content = "记住我改过的地方，下次自动对上（纠错记忆）",
            IsChecked = service.LearningEnabled, FontSize = 17, Margin = new(0, 10, 0, 0) };
        panel.Children.Add(learning);
        Btn(panel, "保存识别设置", () =>
        {
            settings.DefaultProvider = provider.SelectedIndex == 1 ? "DeepSeek" : "Qwen";
            settings.QwenKey = qwenKey.Password.Trim(); settings.DeepSeekKey = deepSeekKey.Password.Trim();
            settings.QwenEndpoint = endpoint.Text.Trim(); settings.Workspace = workspace.Text.Trim();
            settings.SupplementEnabled = supplement.IsChecked == true;
            settings.Save(service.DataDirectory);
            service.LearningEnabled = learning.IsChecked == true;
            status.Text = "保存好了。密钥只加密存在这台电脑上。";
        }, primary: true);
        Btn(panel, "导入家人给的预配置", () =>
        {
            var path = OpenPath("选家人给的预配置", "预配置文件|*.json|所有文件|*.*");
            if (path is null) return;
            var pre = Preconfig.Parse(File.ReadAllText(path));
            settings.DefaultProvider = pre.DefaultProvider; settings.QwenEndpoint = pre.QwenEndpoint;
            settings.Workspace = pre.Workspace; settings.SupplementEnabled = pre.SupplementEnabled;
            if (pre.QwenKey.Length > 0) settings.QwenKey = pre.QwenKey;
            if (pre.DeepSeekKey.Length > 0) settings.DeepSeekKey = pre.DeepSeekKey;
            settings.Save(service.DataDirectory);
            status.Text = "预配置装好了，不用再填。那个文件里有密钥，请删掉它，别发给别人。";
        });
        var cache = new Shared.RecognitionCache(Path.Combine(service.DataDirectory, "recognition-cache"));
        Btn(panel, $"清除识别缓存（现在有 {cache.Count} 张）", () =>
        { cache.Clear(); status.Text = "缓存清除了。同样的照片下次要重新花钱识别。"; });
        Btn(panel, "看看记住的核对记录", () => ShowMemory());
        Btn(panel, "导出核对记录给家人", () =>
        {
            var path = SavePath("导出核对记录", "记录文件|*.json", "核对记录.json");
            if (path is null) return;
            service.ExportCorrectionMemory(path); status.Text = "导出了，里面没有密钥。";
        });
        Btn(panel, "补记已入库的修正", () =>
        { service.RebuildRecognitionMemory(); status.Text = "补记完了。"; });
    }

    private void ShowMemory()
    {
        var entries = service.CorrectionMemory();
        var list = new ListBox { ItemsSource = entries.Select(e => e.Display).ToArray(), FontSize = 16, MinHeight = 300 };
        var panel = new StackPanel { Margin = new(18) };
        panel.Children.Add(new TextBlock { Text = entries.Count == 0
            ? "还没有记住的核对记录。拍照进货时改过的地方，确认入库后会记在这里。"
            : "点选一条，可以停用或重新启用。停用的不会再自动对上。", TextWrapping = TextWrapping.Wrap, FontSize = 17 });
        panel.Children.Add(list);
        var window = new Window { Title = "记住的核对记录", Width = 720, SizeToContent = SizeToContent.Height, Owner = this };
        var toggle = new Button { Content = "停用 / 重新启用选中的", Margin = new(0, 12, 0, 0) };
        toggle.Click += (_, _) => Guard(() =>
        {
            if (list.SelectedIndex < 0) { status.Text = "先点选一条。"; return; }
            var entry = entries[list.SelectedIndex];
            service.SetCorrectionEnabled(entry.DocumentId, entry.RowId, !entry.Enabled);
            window.Close(); status.Text = entry.Enabled ? "已停用这一条。" : "已重新启用这一条。";
        });
        panel.Children.Add(toggle); window.Content = panel; window.ShowDialog();
    }

    private void BackupSection(StackPanel panel)
    {
        panel.Children.Add(Head("导出和备份"));
        panel.Children.Add(new TextBlock { Text = "软件每天会自动备份一份，保留最近14份，不用你管。下面是手动的。",
            TextWrapping = TextWrapping.Wrap, FontSize = 17 });
        var row = new StackPanel { Orientation = Orientation.Horizontal };
        panel.Children.Add(row);
        var cancel = new Button { Content = "取消导出", IsEnabled = false, Margin = new(0, 10, 0, 0) };
        cancel.Click += (_, _) => exportCts?.Cancel();
        void Export(string title, string name, Action<string, CancellationToken> run)
        {
            var path = SavePath(title, "表格|*.xlsx", name);
            if (path is null) return;
            exportCts = new CancellationTokenSource(); cancel.IsEnabled = true;
            status.Text = "正在导出，货多的时候要等一会儿……";
            _ = Task.Run(() => run(path, exportCts.Token)).ContinueWith(task => Dispatcher.Invoke(() =>
            {
                cancel.IsEnabled = false;
                status.Text = task.IsCanceled ? "已取消，原来的文件没有动。"
                    : task.IsFaulted ? "导出没做成，原来的文件没有动。可以导出诊断包发给家人看看。"
                    : "导出好了，全部结果都在里面，最后一页写了筛选条件。";
            }));
        }
        var inv = new Button { Content = "导出库存表格", Margin = new(0, 10, 8, 0) };
        inv.Click += (_, _) => Guard(() => Export("导出库存表格", "库存.xlsx",
            (path, token) => ExcelExporter.ExportInventory(service, null, "", path, token: token)));
        var ledger = new Button { Content = "导出最近3个月单据", Margin = new(0, 10, 8, 0) };
        ledger.Click += (_, _) => Guard(() =>
        {
            var (start, end) = Rules.Dates(DatePreset.Last3Months, DateOnly.FromDateTime(DateTime.Now));
            Export("导出单据表格", "单据.xlsx", (path, token) =>
                ExcelExporter.Export(service, new QueryFilter(start, end, Status: StatusFilter.All), path, token: token));
        });
        row.Children.Add(inv); row.Children.Add(ledger); row.Children.Add(cancel);
        Btn(panel, "保存一份备份", () =>
        {
            var path = SavePath("保存备份", "备份|*.stockbackup", $"库存备份-{DateTime.Now:yyyyMMdd}.stockbackup");
            if (path is null) return;
            service.Backup(path); status.Text = "备份保存好了。里面没有密钥，换电脑要重新填识别设置。";
        });
        Btn(panel, "从备份恢复（会换掉现在的账）", () =>
        {
            var path = OpenPath("选备份文件", "备份|*.stockbackup|所有文件|*.*");
            if (path is null) return;
            if (MessageBox.Show(this, "恢复会用备份里的账换掉现在的账，不会合并。恢复前会先自动备份现在的账。确定恢复吗？",
                    "请确认", MessageBoxButton.YesNo, MessageBoxImage.Warning) != MessageBoxResult.Yes) return;
            var folder = Path.Combine(Path.GetDirectoryName(service.DataDirectory)!, "AutoBackups");
            Directory.CreateDirectory(folder);
            service.Backup(Path.Combine(folder, $"恢复前-{DateTime.Now:yyyyMMdd-HHmmss}.stockbackup"));
            service.Restore(path);
            status.Text = "恢复好了。恢复前的账也自动备份了一份，在 AutoBackups 文件夹里。";
            DialogResult = true;
        });
        Btn(panel, "导出诊断包给家人", () =>
        {
            var settings = RecognitionSettings.Load(service.DataDirectory);
            var path = SavePath("导出诊断包", "诊断包|*.zip", "诊断包.zip");
            if (path is null) return;
            service.ExportDiagnosticPackage(path, new Dictionary<string, string>
            {
                ["默认识别"] = settings.DefaultProvider == "DeepSeek" ? "DeepSeek" : "千问",
                ["补充请求"] = settings.SupplementEnabled ? "开" : "关",
                ["纠错记忆"] = service.LearningEnabled ? "开" : "关",
                ["千问密钥已填"] = settings.QwenKey.Length > 0 ? "是" : "否",
                ["DeepSeek密钥已填"] = settings.DeepSeekKey.Length > 0 ? "是" : "否",
            });
            status.Text = "诊断包导出了，里面没有密钥、没有库存明细，发给家人就行。";
        });
    }

    private void PracticeSection(StackPanel panel)
    {
        panel.Children.Add(Head("练手和陪练"));
        panel.Children.Add(new TextBlock
        {
            Text = "第一次用先练手：1. 点“放入示例数据”；2. 回库存页搜“示例”，点“卖出减1”；" +
                   "3. 点“撤销上一笔”；4. 再试“照片进货”和“盘点”；5. 练完回来点“清空示例数据”。" +
                   "示例货都写着“示例”，不会和真账混。",
            TextWrapping = TextWrapping.Wrap, FontSize = 17
        });
        Btn(panel, "放入示例数据练手", () =>
        {
            var added = service.SeedSampleData();
            status.Text = added > 0 ? "示例数据放好了，回库存页搜“示例”就能练。" : "示例数据已经在里面了。";
            DialogResult = true;
        });
        Btn(panel, "清空示例数据", () =>
        {
            if (MessageBox.Show(this, "只清示例货和示例单据，真账不动。确定清空吗？", "请确认",
                    MessageBoxButton.YesNo) != MessageBoxResult.Yes) return;
            var cleared = service.ClearSampleData();
            status.Text = cleared > 0 ? $"示例数据清掉了（{cleared} 种）。" : "没有示例数据。";
            DialogResult = true;
        });
        panel.Children.Add(new TextBlock
        {
            Text = "首单陪练（家人陪着做一遍）：先照片进货一单真的，核对数量再确认入库；" +
                   "再卖出一件；最后保存一份备份。做完这三步，日常就只用搜型号、卖出减1、照片进货三个按钮。",
            TextWrapping = TextWrapping.Wrap, FontSize = 17, Margin = new(0, 14, 0, 0)
        });
    }
}
