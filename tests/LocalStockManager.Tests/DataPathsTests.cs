using LocalStockManager.Core;
using Xunit;

namespace LocalStockManager.Tests;

public sealed class DataPathsTests
{
    private static readonly string LocalAppData = Path.Combine(Path.GetTempPath(), "fake-localappdata");
    private static readonly string SystemTemp = Path.Combine(Path.GetTempPath(), "fake-system-temp");

    [Theory]
    [InlineData(null)]
    [InlineData("")]
    [InlineData("   ")]
    public void UnsetOverride_KeepsDefaultLayout(string? overrideDirectory)
    {
        // 未设置开关：与 1.3.0 完全一致，%LOCALAPPDATA%\LocalStockManager\Data，临时文件走系统临时目录。
        Assert.Equal(
            Path.Combine(LocalAppData, "LocalStockManager", "Data"),
            DataPaths.ResolveDataDirectory(overrideDirectory, LocalAppData));
        Assert.Equal(SystemTemp, DataPaths.ResolveTempDirectory(overrideDirectory, SystemTemp));
    }

    [Fact]
    public void SetOverride_RootContainsDataSettingsBackupsAndTemp()
    {
        var root = Path.Combine(Path.GetTempPath(), "stock-override-" + Guid.NewGuid().ToString("N"));
        var data = DataPaths.ResolveDataDirectory(root, LocalAppData);

        Assert.Equal(Path.Combine(root, "Data"), data);
        // 设置/自动备份/保护备份都在 Data 同级，换根后必须一起落在根目录下，不能漏回默认位置。
        Assert.Equal(root, Path.GetDirectoryName(data));
        Assert.Equal(Path.Combine(root, "Temp"), DataPaths.ResolveTempDirectory(root, SystemTemp));
    }

    [Fact]
    public void SetOverride_TrimsWhitespaceAndTrailingSeparator()
    {
        var root = Path.Combine(Path.GetTempPath(), "stock-override-" + Guid.NewGuid().ToString("N"));
        var messy = "  " + root + Path.DirectorySeparatorChar + "  ";

        Assert.Equal(Path.Combine(root, "Data"), DataPaths.ResolveDataDirectory(messy, LocalAppData));
        Assert.Equal(Path.Combine(root, "Temp"), DataPaths.ResolveTempDirectory(messy, SystemTemp));
    }
}
