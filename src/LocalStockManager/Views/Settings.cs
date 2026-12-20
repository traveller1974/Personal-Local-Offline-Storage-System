using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using LocalStockManager.Core;
using LocalStockManager.Platform;
using Microsoft.Win32;
using Shared = LocalStockManager.Core.Recognition;

namespace LocalStockManager.Views;

/// <summary>更多设置（次要入口，日常记账不用进来）：识别、备份导出、练手陪练。
/// 全中文大白话；密钥只经 DPAPI 加密存本机，不进备份/诊断包/日志。</summary>
public sealed class SettingsWindow : Window
{
    private readonly StockService service;
    private readonly TextBlock status = new()
    {
        TextWrapping = TextWrapping.Wrap,
        FontSize = 17,
        FontWeight = FontWeights.SemiBold,
        Foreground = (Brush)Application.Current.FindResource("Accent")
    };
    private CancellationTokenSource? exportCts;
    public bool Changed { get; private set; }

    public SettingsWindow(StockService service)
    {
        this.service = service;
        Title = "更多设置（平时不用动）";
        Width = 760;
        Height = 660;
        MinWidth = 640;
        MinHeight = 520;
        WindowStartupLocation = WindowStartupLocation.CenterScreen;
        Closed += (_, _) =>
        {
            exportCts?.Cancel();
            exportCts?.Dispose();
        };

        var outer = new DockPanel { Margin = new(14) };

        var topBanner = new Border
        {
            Style = (Style)Application.Current.FindResource("Card"),
            Background = (Brush)Application.Current.FindResource("HoverSurface"),
            Padding = new(14, 10, 14, 10),
            Margin = new(0, 0, 0, 10),
            Child = new TextBlock
            {
                Text = "这里一般由家人预先填好。平时记账不用进来，点错了直接关掉就行，不会弄坏账。",
                TextWrapping = TextWrapping.Wrap,
                FontSize = 17
            }
        };
        DockPanel.SetDock(topBanner, Dock.Top);
        outer.Children.Add(topBanner);

        var bottomBar = new Border
        {
            Style = (Style)Application.Current.FindResource("Card"),
            Background = (Brush)Application.Current.FindResource("SubtleSurface"),
            Padding = new(14, 10, 14, 10),
            Margin = new(0, 10, 0, 0)
        };
        var bottomDock = new DockPanel();
        var closeBtn = new Button
        {
            Content = "关闭设置",
            Style = (Style)Application.Current.FindResource("Primary"),
            IsCancel = true,
            Margin = new(12, 0, 0, 0)
        };
        closeBtn.Click += (_, _) => Close();
        DockPanel.SetDock(closeBtn, Dock.Right);
        bottomDock.Children.Add(closeBtn);
        status.Text = "需要哪项点哪项，做完点右下角“关闭设置”。";
        bottomDock.Children.Add(status);
        bottomBar.Child = bottomDock;
        DockPanel.SetDock(bottomBar, Dock.Bottom);
        outer.Children.Add(bottomBar);

        var cards = new StackPanel();
        cards.Children.Add(InterfaceSection());
        cards.Children.Add(WholesaleSection());
        cards.Children.Add(PracticeSection());
        cards.Children.Add(BackupSection());
        cards.Children.Add(RecognitionSection());
        outer.Children.Add(new ScrollViewer { Content = cards, VerticalScrollBarVisibility = ScrollBarVisibility.Auto });

        Content = outer;
    }

    private Border InterfaceSection()
    {
        var card = MakeCard("界面与操作习惯", out var panel);
        panel.Children.Add(new TextBlock
        {
            Text = "关闭后，点击表格最上面一行的表头不会改变货品顺序，防止误点找不到货；主页面和拍照进货页会同时生效。",
            TextWrapping = TextWrapping.Wrap,
            FontSize = 16,
            Foreground = (Brush)Application.Current.FindResource("Muted")
        });

        var ui = UiSettings.Load(service.DataDirectory);
        var group = "AllowColumnSort_" + Guid.NewGuid().ToString("N");
        var choiceStyle = (Style)Application.Current.FindResource("ChoiceButton");
        var disallowBtn = new RadioButton
        {
            Content = "不允许点表头排序（推荐）",
            GroupName = group,
            Style = choiceStyle,
            IsChecked = !ui.AllowColumnSort,
            Margin = new(0, 10, 12, 0)
        };
        var allowBtn = new RadioButton
        {
            Content = "允许点表头排序",
            GroupName = group,
            Style = choiceStyle,
            IsChecked = ui.AllowColumnSort,
            Margin = new(0, 10, 0, 0)
        };

        void Apply(bool allow)
        {
            ui.AllowColumnSort = allow;
            ui.Save(service.DataDirectory);
            status.Text = allow
                ? "已允许点击表头排序（主页面和拍照进货页同时生效）。"
                : "已禁止点击表头排序，主页面和拍照进货页已恢复默认顺序。";
        }

        disallowBtn.Checked += (_, _) => Guard(() => Apply(false));
        allowBtn.Checked += (_, _) => Guard(() => Apply(true));

        var row = new WrapPanel();
        row.Children.Add(disallowBtn);
        row.Children.Add(allowBtn);
        panel.Children.Add(row);
        return card;
    }

    private Border WholesaleSection()
    {
        var card = MakeCard("乡镇批发门店", out var panel);
        panel.Children.Add(new TextBlock
        {
            Text = "维护常来的乡镇和下级门店名单；停用门店不会删除历史批发单，修改名字也不会改变过去的乡镇统计。",
            TextWrapping = TextWrapping.Wrap,
            FontSize = 16,
            Foreground = (Brush)Application.Current.FindResource("Muted")
        });
        var row = new WrapPanel { Margin = new(0, 4, 0, 0) };
        Btn(row, "管理乡镇门店档案", () =>
        {
            if (WholesaleDialog.ManagePartners(this, service))
            {
                Changed = true;
                status.Text = "乡镇门店档案已更新。";
            }
        }, primary: true);
        panel.Children.Add(row);
        return card;
    }

    private static Border MakeCard(string title, out StackPanel body)
    {
        body = new StackPanel();
        body.Children.Add(new TextBlock
        {
            Text = title,
            FontSize = 21,
            FontWeight = FontWeights.Bold,
            Margin = new(0, 0, 0, 8)
        });
        return new Border
        {
            Style = (Style)Application.Current.FindResource("Card"),
            Margin = new(0, 0, 0, 12),
            Child = body
        };
    }

    private static TextBlock Label(string text) => new() { Text = text, Margin = new(0, 10, 0, 4), FontSize = 17, FontWeight = FontWeights.SemiBold };

    private Button Btn(Panel parent, string text, Action click, bool primary = false, bool danger = false)
    {
        var button = new Button { Content = text, Margin = new(0, 8, 12, 0) };
        if (primary) button.Style = (Style)Application.Current.FindResource("Primary");
        else if (danger) button.Style = (Style)Application.Current.FindResource("SoftDanger");
        button.Click += (_, _) => Guard(click);
        parent.Children.Add(button);
        return button;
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

    private Border PracticeSection()
    {
        var card = MakeCard("练手和陪练（第一次用看这里）", out var panel);
        panel.Children.Add(new TextBlock
        {
            Text = "第一次用先练手：1. 点“放入示例数据练手”；2. 回库存页搜“示例”，点“卖出减 1”；" +
                   "3. 点“撤销上一笔”；4. 再试“拍照进货”和“盘点”；5. 练完回来点“清空示例数据”。" +
                   "示例货都写着“示例”，不会和真账混。",
            TextWrapping = TextWrapping.Wrap,
            FontSize = 16,
            Foreground = (Brush)Application.Current.FindResource("Muted")
        });
        var row = new WrapPanel { Margin = new(0, 4, 0, 0) };
        Btn(row, "放入示例数据练手", () =>
        {
            var added = service.SeedSampleData();
            Changed = true;
            status.Text = added > 0 ? "示例数据放好了，回库存页搜“示例”就能练。" : "示例数据已经在里面了。";
            MessageBox.Show(this, status.Text, "示例数据");
        }, primary: true);
        Btn(row, "清空示例数据", () =>
        {
            if (!Dialogs.Confirm(this, "清空示例数据？",
                    "只清示例货和示例单据，真账一笔不动。\n\n想好了再点右边红色按钮；点错了就点左边按钮回去，什么都不会变。",
                    "确认清空示例", "点错了，不清空", danger: true)) return;
            var cleared = service.ClearSampleData();
            Changed = true;
            status.Text = cleared > 0 ? $"示例数据清掉了（{cleared} 种）。" : "没有示例数据。";
            MessageBox.Show(this, status.Text, "示例数据");
        }, danger: true);
        panel.Children.Add(row);
        panel.Children.Add(new TextBlock
        {
            Text = "首单陪练（家人陪着做一遍）：先拍照进货一单真的，核对数量再确认入库；" +
                   "再卖出一件；最后保存一份备份。做完这三步，日常就只用搜型号、卖出减 1、拍照进货三个按钮。",
            TextWrapping = TextWrapping.Wrap,
            FontSize = 16,
            Margin = new(0, 10, 0, 0)
        });
        return card;
    }

    private Border BackupSection()
    {
        var card = MakeCard("导出和备份", out var panel);
        panel.Children.Add(new TextBlock
        {
            Text = "软件每天会自动备份一份，保留最近 14 份，不用你管。下面是手动导出和恢复：",
            TextWrapping = TextWrapping.Wrap,
            FontSize = 16,
            Foreground = (Brush)Application.Current.FindResource("Muted")
        });

        var exportRow = new WrapPanel { Margin = new(0, 4, 0, 0) };
        var inv = new Button { Content = "导出库存表格", Margin = new(0, 8, 12, 0) };
        var ledger = new Button { Content = "导出最近 3 个月单据", Margin = new(0, 8, 12, 0) };
        var cancel = new Button { Content = "取消导出", IsEnabled = false, Margin = new(0, 8, 0, 0) };
        cancel.Click += (_, _) => exportCts?.Cancel();

        void Export(string title, string name, Action<string, CancellationToken> run)
        {
            var path = SavePath(title, "表格|*.xlsx", name);
            if (path is null) return;
            exportCts?.Dispose();
            exportCts = new CancellationTokenSource();
            var token = exportCts.Token;
            inv.IsEnabled = false;
            ledger.IsEnabled = false;
            cancel.IsEnabled = true;
            status.Text = "正在导出，货多的时候要等一会儿……";
            _ = Task.Run(() => run(path, token), token).ContinueWith(task =>
            {
                if (!IsLoaded) return;
                Dispatcher.Invoke(() =>
                {
                    inv.IsEnabled = true;
                    ledger.IsEnabled = true;
                    cancel.IsEnabled = false;
                    status.Text = task.IsCanceled ? "已取消，原来的文件没有动。"
                        : task.IsFaulted ? "导出没做成，原来的文件没有动。可以导出诊断包发给家人看看。"
                        : "导出好了，全部结果都在里面，最后一页写了筛选条件。";
                });
            });
        }

        inv.Click += (_, _) => Guard(() => Export("导出库存表格", "库存.xlsx",
            (path, token) => ExcelExporter.ExportInventory(service, null, "", path, token: token)));
        ledger.Click += (_, _) => Guard(() =>
        {
            var (start, end) = Rules.Dates(DatePreset.Last3Months, DateOnly.FromDateTime(DateTime.Now));
            Export("导出单据表格", "单据.xlsx", (path, token) =>
                ExcelExporter.Export(service, new QueryFilter(start, end, Status: StatusFilter.All), path, token: token));
        });
        exportRow.Children.Add(inv);
        exportRow.Children.Add(ledger);
        exportRow.Children.Add(cancel);
        panel.Children.Add(exportRow);

        var backupRow = new WrapPanel { Margin = new(0, 2, 0, 0) };
        Btn(backupRow, "保存一份备份", () =>
        {
            var path = SavePath("保存备份", "备份|*.stockbackup", $"库存备份-{DateTime.Now:yyyyMMdd}.stockbackup");
            if (path is null) return;
            service.Backup(path);
            status.Text = "备份保存好了。里面没有密钥，换电脑要重新填识别设置。";
        });
        Btn(backupRow, "从备份恢复（会换掉现在的账）", () =>
        {
            var path = OpenPath("选备份文件", "备份|*.stockbackup|所有文件|*.*");
            if (path is null) return;
            if (!Dialogs.Confirm(this, "用这份备份换掉现在的账？",
                    "恢复会用备份里的账换掉现在的账，不会合并。恢复前会先自动备份现在的账，万一恢复错了还能找回来。\n\n想好了再点右边红色按钮；点错了就点左边按钮回去，什么都不会变。",
                    "确认恢复这份备份", "点错了，不恢复", danger: true)) return;
            var folder = Path.Combine(Path.GetDirectoryName(service.DataDirectory)!, "AutoBackups");
            Directory.CreateDirectory(folder);
            service.Backup(Path.Combine(folder, $"恢复前-{DateTime.Now:yyyyMMdd-HHmmss}.stockbackup"));
            service.Restore(path);
            Changed = true;
            status.Text = "恢复好了！恢复前的账也自动备份了一份，在 AutoBackups 文件夹里。";
            MessageBox.Show(this, status.Text, "恢复成功", MessageBoxButton.OK, MessageBoxImage.Information);
        }, danger: true);
        Btn(backupRow, "导出诊断包给家人", () =>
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
        panel.Children.Add(backupRow);
        return card;
    }

    private Border RecognitionSection()
    {
        var card = MakeCard("拍照识别设置（一般由家人预先填好）", out var panel);
        var settings = RecognitionSettings.Load(service.DataDirectory);

        var provider = new ComboBox
        {
            ItemsSource = new[] { "千问（便宜，默认）", "DeepSeek（认不准时用）" },
            SelectedIndex = settings.DefaultProvider == "DeepSeek" ? 1 : 0
        };
        var qwenKey = new PasswordBox { Password = settings.QwenKey };
        var deepSeekKey = new PasswordBox { Password = settings.DeepSeekKey };
        var endpoint = new TextBox { Text = settings.QwenEndpoint };
        var workspace = new TextBox { Text = settings.Workspace };
        var supplement = new CheckBox
        {
            Content = "识别不全时自动再补充一次（会多花一次的钱，默认关）",
            IsChecked = settings.SupplementEnabled,
            Margin = new(0, 12, 0, 0)
        };
        var learning = new CheckBox
        {
            Content = "记住我改过的地方，下次自动对上（纠错记忆）",
            IsChecked = service.LearningEnabled,
            Margin = new(0, 8, 0, 0)
        };

        var preRow = new WrapPanel { Margin = new(0, 0, 0, 4) };
        Btn(preRow, "导入家人给的预配置（一步设置好）", () =>
        {
            var path = OpenPath("选家人给的预配置", "预配置文件|*.json|所有文件|*.*");
            if (path is null) return;
            var pre = Preconfig.Parse(File.ReadAllText(path));
            settings.DefaultProvider = pre.DefaultProvider;
            settings.QwenEndpoint = pre.QwenEndpoint;
            settings.Workspace = pre.Workspace;
            settings.SupplementEnabled = pre.SupplementEnabled;
            if (pre.QwenKey.Length > 0) settings.QwenKey = pre.QwenKey;
            if (pre.DeepSeekKey.Length > 0) settings.DeepSeekKey = pre.DeepSeekKey;
            settings.Save(service.DataDirectory);

            // 同步刷新界面上的输入框，避免再点“保存”时被旧值覆盖
            provider.SelectedIndex = settings.DefaultProvider == "DeepSeek" ? 1 : 0;
            qwenKey.Password = settings.QwenKey;
            deepSeekKey.Password = settings.DeepSeekKey;
            endpoint.Text = settings.QwenEndpoint;
            workspace.Text = settings.Workspace;
            supplement.IsChecked = settings.SupplementEnabled;

            status.Text = "预配置装好了，不用再填！那个文件里有密钥，请删掉它，别发给别人。";
            MessageBox.Show(this, status.Text, "预配置已装好", MessageBoxButton.OK, MessageBoxImage.Information);
        }, primary: true);
        panel.Children.Add(preRow);

        panel.Children.Add(Label("平时先用哪个识别")); panel.Children.Add(provider);
        panel.Children.Add(Label("千问密钥")); panel.Children.Add(qwenKey);
        panel.Children.Add(Label("DeepSeek 密钥")); panel.Children.Add(deepSeekKey);
        panel.Children.Add(Label("千问服务地址（家人填的，平时不要改）")); panel.Children.Add(endpoint);
        panel.Children.Add(Label("千问业务空间（没有就空着）")); panel.Children.Add(workspace);
        panel.Children.Add(supplement);
        panel.Children.Add(learning);

        var actionRow = new WrapPanel { Margin = new(0, 6, 0, 0) };
        Btn(actionRow, "保存识别设置", () =>
        {
            settings.DefaultProvider = provider.SelectedIndex == 1 ? "DeepSeek" : "Qwen";
            settings.QwenKey = qwenKey.Password.Trim();
            settings.DeepSeekKey = deepSeekKey.Password.Trim();
            settings.QwenEndpoint = endpoint.Text.Trim();
            settings.Workspace = workspace.Text.Trim();
            settings.SupplementEnabled = supplement.IsChecked == true;
            settings.Save(service.DataDirectory);
            service.LearningEnabled = learning.IsChecked == true;
            status.Text = "保存好了。密钥只加密存在这台电脑上。";
        }, primary: true);

        var cache = new Shared.RecognitionCache(Path.Combine(service.DataDirectory, "recognition-cache"));
        Button? clearCacheBtn = null;
        clearCacheBtn = Btn(actionRow, $"清除识别缓存（现在有 {cache.Count} 张）", () =>
        {
            cache.Clear();
            if (clearCacheBtn != null) clearCacheBtn.Content = "清除识别缓存（现在有 0 张）";
            status.Text = "缓存清除了。同样的照片下次要重新花钱识别。";
        });
        panel.Children.Add(actionRow);

        var memRow = new WrapPanel { Margin = new(0, 4, 0, 0) };
        Btn(memRow, "看看记住的核对记录", () => ShowMemory());
        Btn(memRow, "导出核对记录给家人", () =>
        {
            var path = SavePath("导出核对记录", "记录文件|*.json", "核对记录.json");
            if (path is null) return;
            service.ExportCorrectionMemory(path);
            status.Text = "导出了，里面没有密钥。";
        });
        Btn(memRow, "补记已入库的修正", () =>
        {
            service.RebuildRecognitionMemory();
            status.Text = "补记完了。";
        });
        panel.Children.Add(memRow);
        return card;
    }

    private void ShowMemory()
    {
        var entries = service.CorrectionMemory();
        var list = new ListBox { FontSize = 16, Height = 300 };
        void ReloadList(int keepIndex = 0)
        {
            entries = service.CorrectionMemory();
            list.ItemsSource = entries.Select(e => e.Display).ToArray();
            if (entries.Count > 0) list.SelectedIndex = Math.Clamp(keepIndex, 0, entries.Count - 1);
        }
        ReloadList();

        var panel = new StackPanel { Margin = new(18) };
        panel.Children.Add(new TextBlock
        {
            Text = entries.Count == 0
                ? "还没有记住的核对记录。拍照进货时改过的地方，确认入库后会记在这里。"
                : "点选一条，可以停用或重新启用。停用的不会再自动对上。",
            TextWrapping = TextWrapping.Wrap,
            FontSize = 17,
            Margin = new(0, 0, 0, 10)
        });
        panel.Children.Add(list);
        var modalStatus = new TextBlock { FontSize = 16, Foreground = (Brush)Application.Current.FindResource("Accent"), Margin = new(0, 8, 0, 0) };
        panel.Children.Add(modalStatus);

        var window = new Window { Title = "记住的核对记录", Width = 740, SizeToContent = SizeToContent.Height, Owner = this, WindowStartupLocation = WindowStartupLocation.CenterOwner };
        WindowChromeHelper.HideMinimizeButton(window);
        var btnRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new(0, 12, 0, 0) };
        var toggle = new Button { Content = "停用 / 重新启用选中的" };
        toggle.Click += (_, _) =>
        {
            if (list.SelectedIndex < 0 || list.SelectedIndex >= entries.Count)
            {
                modalStatus.Text = "请先在上面点选一条记录。";
                return;
            }
            var idx = list.SelectedIndex;
            var entry = entries[idx];
            service.SetCorrectionEnabled(entry.DocumentId, entry.RowId, !entry.Enabled);
            ReloadList(idx);
            modalStatus.Text = entry.Enabled ? "已停用这一条。" : "已重新启用这一条。";
            status.Text = modalStatus.Text;
        };
        var close = new Button { Content = "关闭", IsCancel = true };
        btnRow.Children.Add(toggle);
        btnRow.Children.Add(close);
        panel.Children.Add(btnRow);
        window.Content = panel;
        window.ShowDialog();
    }
}
