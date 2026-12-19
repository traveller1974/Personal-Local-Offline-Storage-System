using System.IO;
using System.Threading;
using System.Windows;
using System.Windows.Threading;
using LocalStockManager.Core;

namespace LocalStockManager;

public partial class App : Application
{
    // 与 installer/installer.nsi 检查的互斥名一致：安装/卸载时能发现程序正在运行；
    // 平时也防止爸妈双击两次开出两个窗口、两边同时记账。
    private Mutex? singleInstance;

    protected override void OnStartup(StartupEventArgs e)
    {
        DispatcherUnhandledException += OnDispatcherUnhandledException;
        singleInstance = new Mutex(true, @"Local\LocalStockManager", out var createdNew);
        if (!createdNew)
        {
            MessageBox.Show("库存管理已经打开了，不用再开一个。", "本地库存管理",
                MessageBoxButton.OK, MessageBoxImage.Information);
            Shutdown();
            return;
        }
        base.OnStartup(e);
    }

    protected override void OnExit(ExitEventArgs e)
    {
        try { singleInstance?.ReleaseMutex(); } catch { }
        singleInstance?.Dispose();
        singleInstance = null;
        base.OnExit(e);
    }

    private void OnDispatcherUnhandledException(object sender, DispatcherUnhandledExceptionEventArgs e)
    {
        TryLogCrash("界面未捕获异常", e.Exception);
        MessageBox.Show(
            "软件刚才遇到了一个意外问题，原来的账没有丢。\n\n可以继续用；如果老出现，点「更多设置 → 导出诊断包给家人」发给儿子看看。",
            "本地库存管理", MessageBoxButton.OK, MessageBoxImage.Warning);
        e.Handled = true;
    }

    internal static void TryLogCrash(string tag, Exception ex)
    {
        try
        {
            var dir = DataPaths.DataDirectoryFromEnvironment();
            Directory.CreateDirectory(dir);
            File.AppendAllText(Path.Combine(dir, "maintenance.log"),
                $"{DateTimeOffset.Now:O} [{tag}] {ex.GetType().Name}: {ex.Message}{Environment.NewLine}");
        }
        catch { }
    }
}
