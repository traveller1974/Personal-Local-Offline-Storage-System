using System.Threading;
using System.Windows;

namespace LocalStockManager;

public partial class App : Application
{
    // 与 installer/installer.nsi 检查的互斥名一致：安装/卸载时能发现程序正在运行；
    // 平时也防止爸妈双击两次开出两个窗口、两边同时记账。
    private Mutex? singleInstance;

    protected override void OnStartup(StartupEventArgs e)
    {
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
}
