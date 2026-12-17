namespace LocalStockManager.Core;

/// <summary>
/// 数据目录解析。默认根目录是 %LOCALAPPDATA%\LocalStockManager（与 1.3.0 一致，父母零配置）：
/// Data\ 放数据库/照片/日志/识别缓存，Settings\ 放识别设置，AutoBackups\、ProtectionBackups\、Temp\ 与 Data 同级。
/// 设置环境变量 LOCALSTOCKMANAGER_DATA_DIR 后，它指向的目录就是新的数据根目录，
/// 上面这些子目录全部改到根目录下（临时文件也改到根目录 Temp\），便于隔离验收/便携使用；
/// 未设置或为空白时行为与原来完全一致。
/// </summary>
public static class DataPaths
{
    public const string EnvironmentVariable = "LOCALSTOCKMANAGER_DATA_DIR";

    public static string ResolveRoot(string? overrideDirectory, string localApplicationData) =>
        string.IsNullOrWhiteSpace(overrideDirectory)
            ? Path.Combine(localApplicationData, "LocalStockManager")
            : Path.GetFullPath(overrideDirectory.Trim());

    public static string ResolveDataDirectory(string? overrideDirectory, string localApplicationData) =>
        Path.Combine(ResolveRoot(overrideDirectory, localApplicationData), "Data");

    /// <summary>临时文件目录：未设置开关时用系统临时目录（原行为），设置后用数据根目录下的 Temp。</summary>
    public static string ResolveTempDirectory(string? overrideDirectory, string systemTempDirectory) =>
        string.IsNullOrWhiteSpace(overrideDirectory)
            ? systemTempDirectory
            : Path.Combine(Path.GetFullPath(overrideDirectory.Trim()), "Temp");

    private static string? Override => Environment.GetEnvironmentVariable(EnvironmentVariable);

    public static string DataDirectoryFromEnvironment() =>
        ResolveDataDirectory(Override, Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData));

    public static string TempDirectoryFromEnvironment() =>
        ResolveTempDirectory(Override, Path.GetTempPath());
}
