using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using System.Windows.Interop;
using LocalStockManager.Core;
using Windows.Globalization;
using Windows.Graphics.Imaging;
using Windows.Media.Capture;
using Windows.Media.Ocr;
using Windows.Storage;

namespace LocalStockManager.Platform;

/// <summary>界面与操作习惯设置：保存在 Data 同级 Settings/ui.json，不进备份或源码。</summary>
public sealed class UiSettings
{
    /// <summary>是否允许点击表格表头排序；默认关闭，防止误点找不到货。</summary>
    public bool AllowColumnSort { get; set; }

    public static event Action<bool>? AllowColumnSortChanged;

    private static string FileFor(string dataDirectory) =>
        Path.Combine(Directory.GetParent(dataDirectory)!.FullName, "Settings", "ui.json");

    public static UiSettings Load(string dataDirectory)
    {
        try
        {
            var path = FileFor(dataDirectory);
            if (!File.Exists(path)) return new();
            return JsonSerializer.Deserialize<UiSettings>(File.ReadAllText(path)) ?? new();
        }
        catch { return new(); }
    }

    public void Save(string dataDirectory)
    {
        var path = FileFor(dataDirectory);
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        File.WriteAllText(path, JsonSerializer.Serialize(this), Encoding.UTF8);
        AllowColumnSortChanged?.Invoke(AllowColumnSort);
    }
}

/// <summary>识别设置（平台层，待 Windows 验收）：密钥用 Windows 当前用户加密存本机，
/// 不进仓库/备份/安装包；儿子预置、父母零配置。设置目录与 1.3.0 一致（Data 同级 Settings）。</summary>
public sealed class RecognitionSettings
{
    public string QwenKey { get; set; } = "";
    public string DeepSeekKey { get; set; } = "";
    public string QwenEndpoint { get; set; } = Core.Recognition.QwenConfiguration.Beijing;
    public string Workspace { get; set; } = "";
    public bool SupplementEnabled { get; set; } // 补充请求默认关
    public string DefaultProvider { get; set; } = "Qwen"; // 默认便宜的千问

    private static string FileFor(string dataDirectory) =>
        Path.Combine(Directory.GetParent(dataDirectory)!.FullName, "Settings", "recognition.json");
    public static RecognitionSettings Load(string dataDirectory)
    {
        try
        {
            var path = FileFor(dataDirectory);
            if (!File.Exists(path)) return LoadLegacy130(Path.GetDirectoryName(path)!, dataDirectory);
            var stored = JsonSerializer.Deserialize<Stored>(File.ReadAllText(path)) ?? new();
            return new()
            {
                QwenKey = Unprotect(stored.QwenKey), DeepSeekKey = Unprotect(stored.DeepSeekKey),
                QwenEndpoint = stored.QwenEndpoint, Workspace = stored.Workspace,
                SupplementEnabled = stored.SupplementEnabled, DefaultProvider = stored.DefaultProvider
            };
        }
        catch { return new(); }
    }
    // 兼容 1.3.0 升级：若还没有 recognition.json，自动读取旧版 DPAPI 文件并迁移保存，保留旧文件方便回退。
    private static RecognitionSettings LoadLegacy130(string settingsDir, string dataDirectory)
    {
        var qwenPath = Path.Combine(settingsDir, "qwen.dpapi");
        var deepSeekPath = Path.Combine(settingsDir, "deepseek.dpapi");
        var selectionPath = Path.Combine(settingsDir, "recognition-provider.txt");
        if (!File.Exists(qwenPath) && !File.Exists(deepSeekPath) && !File.Exists(selectionPath)) return new();
        var migrated = new RecognitionSettings();
        var loadedAny = false;
        var jsonOptions = new JsonSerializerOptions { PropertyNameCaseInsensitive = true };
        if (File.Exists(qwenPath))
        {
            try
            {
                if (UnprotectBytes(File.ReadAllBytes(qwenPath)) is { } plain)
                {
                    var qwen = JsonSerializer.Deserialize<LegacyQwenConfig>(Encoding.UTF8.GetString(plain), jsonOptions);
                    if (qwen != null)
                    {
                        migrated.QwenKey = qwen.ApiKey ?? "";
                        if (!string.IsNullOrWhiteSpace(qwen.Endpoint)) migrated.QwenEndpoint = qwen.Endpoint;
                        migrated.Workspace = qwen.Workspace ?? "";
                        loadedAny = true;
                    }
                }
            }
            catch { }
        }
        if (File.Exists(deepSeekPath))
        {
            try
            {
                if (UnprotectBytes(File.ReadAllBytes(deepSeekPath)) is { } plain)
                {
                    var deepSeek = JsonSerializer.Deserialize<LegacyDeepSeekConfig>(Encoding.UTF8.GetString(plain), jsonOptions);
                    if (deepSeek != null)
                    {
                        migrated.DeepSeekKey = deepSeek.ApiKey ?? "";
                        loadedAny = true;
                    }
                }
            }
            catch { }
        }
        if (File.Exists(selectionPath))
        {
            try
            {
                var selected = File.ReadAllText(selectionPath).Trim();
                if (selected is "DeepSeek" or "Qwen")
                {
                    migrated.DefaultProvider = selected;
                    loadedAny = true;
                }
            }
            catch { }
        }
        if (loadedAny)
        {
            try { migrated.Save(dataDirectory); } catch { }
        }
        return migrated;
    }
    public void Save(string dataDirectory)
    {
        var path = FileFor(dataDirectory);
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        File.WriteAllText(path, JsonSerializer.Serialize(new Stored
        {
            QwenKey = Protect(QwenKey), DeepSeekKey = Protect(DeepSeekKey), QwenEndpoint = QwenEndpoint,
            Workspace = Workspace, SupplementEnabled = SupplementEnabled, DefaultProvider = DefaultProvider
        }), Encoding.UTF8);
    }
    private sealed class Stored
    {
        public string QwenKey { get; set; } = ""; public string DeepSeekKey { get; set; } = "";
        public string QwenEndpoint { get; set; } = Core.Recognition.QwenConfiguration.Beijing;
        public string Workspace { get; set; } = ""; public bool SupplementEnabled { get; set; }
        public string DefaultProvider { get; set; } = "Qwen";
    }
    private sealed class LegacyQwenConfig { public string? ApiKey { get; set; } public string? Endpoint { get; set; } public string? Workspace { get; set; } }
    private sealed class LegacyDeepSeekConfig { public string? ApiKey { get; set; } }
    private const int CryptProtectUiForbidden = 1;
    [StructLayout(LayoutKind.Sequential)] private struct Blob { public int Size; public IntPtr Data; }
    [DllImport("crypt32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool CryptProtectData(ref Blob input, string? description, IntPtr entropy, IntPtr reserved, IntPtr prompt, int flags, ref Blob output);
    [DllImport("crypt32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool CryptUnprotectData(ref Blob input, IntPtr description, IntPtr entropy, IntPtr reserved, IntPtr prompt, int flags, ref Blob output);
    [DllImport("kernel32.dll")]
    private static extern IntPtr LocalFree(IntPtr memory);
    private static string Protect(string value)
    {
        if (value.Length == 0) return "";
        var bytes = Encoding.UTF8.GetBytes(value); var handle = GCHandle.Alloc(bytes, GCHandleType.Pinned);
        var output = new Blob();
        try
        {
            var input = new Blob { Size = bytes.Length, Data = handle.AddrOfPinnedObject() };
            if (!CryptProtectData(ref input, "LocalStockManager", IntPtr.Zero, IntPtr.Zero, IntPtr.Zero, CryptProtectUiForbidden, ref output))
                throw new BusinessException("密钥没存上，请再保存一次。");
            var result = new byte[output.Size]; Marshal.Copy(output.Data, result, 0, output.Size);
            return Convert.ToBase64String(result);
        }
        finally { if (output.Data != IntPtr.Zero) LocalFree(output.Data); handle.Free(); }
    }
    private static byte[]? UnprotectBytes(byte[] bytes)
    {
        if (bytes.Length == 0) return null;
        var handle = GCHandle.Alloc(bytes, GCHandleType.Pinned);
        var output = new Blob();
        try
        {
            var input = new Blob { Size = bytes.Length, Data = handle.AddrOfPinnedObject() };
            if (!CryptUnprotectData(ref input, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero, CryptProtectUiForbidden, ref output)) return null;
            var result = new byte[output.Size]; Marshal.Copy(output.Data, result, 0, output.Size);
            return result;
        }
        finally { if (output.Data != IntPtr.Zero) LocalFree(output.Data); handle.Free(); }
    }
    private static string Unprotect(string value)
    {
        if (value.Length == 0) return "";
        try
        {
            var plain = UnprotectBytes(Convert.FromBase64String(value));
            return plain == null ? "" : Encoding.UTF8.GetString(plain);
        }
        catch { return ""; }
    }
}

/// <summary>摄像头拍照入口（平台层，待 Windows 验收）：用系统拍照界面，拍完拿照片文件。</summary>
public static class CameraCapture
{
    public static async Task<string?> CaptureAsync(System.Windows.Window owner)
    {
        var ui = new CameraCaptureUI();
        ui.PhotoSettings.Format = CameraCaptureUIPhotoFormat.Jpeg;
        WinRT.Interop.InitializeWithWindow.Initialize(ui, new WindowInteropHelper(owner).Handle);
        var file = await ui.CaptureFileAsync(CameraCaptureUIMode.Photo);
        if (file == null) return null;
        var tempDirectory = DataPaths.TempDirectoryFromEnvironment();
        Directory.CreateDirectory(tempDirectory);
        var target = Path.Combine(tempDirectory, $"stock-photo-{Guid.NewGuid():N}.jpg");
        File.Copy(file.Path, target, true);
        return target;
    }
}

/// <summary>本机离线识别（平台层，待 Windows 验收）：Windows 自带文字识别，进程内完成、不花钱、不联网；
/// 简单表格可用，复杂分区货单请用云端或手动填。</summary>
public static class OfflineOcr
{
    public static async Task<InvoiceParseResult> RecognizeAsync(string imagePath)
    {
        var engine = OcrEngine.TryCreateFromUserProfileLanguages()
                     ?? OcrEngine.TryCreateFromLanguage(new Language("zh-Hans-CN"))
                     ?? throw new BusinessException("这台电脑没有中文离线识别，请用云端识别或手动填写。");
        var file = await StorageFile.GetFileFromPathAsync(Path.GetFullPath(imagePath));
        using var stream = await file.OpenAsync(FileAccessMode.Read);
        var decoder = await BitmapDecoder.CreateAsync(stream);
        using var bitmap = await decoder.GetSoftwareBitmapAsync(BitmapPixelFormat.Bgra8, BitmapAlphaMode.Premultiplied);
        var result = await engine.RecognizeAsync(bitmap);
        var blocks = result.Lines.SelectMany(line => line.Words).Select(word =>
        {
            var r = word.BoundingRect;
            return new OcrBlock(word.Text, 0.85,
                [[r.X, r.Y], [r.X + r.Width, r.Y], [r.X + r.Width, r.Y + r.Height], [r.X, r.Y + r.Height]]);
        }).ToArray();
        return InvoiceParser.Parse(new OcrResponse("", true, (int)decoder.PixelWidth, (int)decoder.PixelHeight, blocks));
    }
}

/// <summary>窗口样式辅助：隐藏模态子弹窗的最小化按钮（保留调整大小和最大化），避免点最小化连带收起主窗口。</summary>
public static class WindowChromeHelper
{
    private const int GwlStyle = -16;
    private const int WsMinimizeBox = 0x00020000;
    private const uint SwpNoMove = 0x0002;
    private const uint SwpNoSize = 0x0001;
    private const uint SwpNoZOrder = 0x0004;
    private const uint SwpFrameChanged = 0x0020;

    [DllImport("user32.dll")]
    private static extern int GetWindowLong(IntPtr hWnd, int nIndex);

    [DllImport("user32.dll")]
    private static extern int SetWindowLong(IntPtr hWnd, int nIndex, int dwNewLong);

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool SetWindowPos(IntPtr hWnd, IntPtr hWndInsertAfter, int x, int y, int cx, int cy, uint uFlags);

    public static void HideMinimizeButton(System.Windows.Window window)
    {
        void Apply()
        {
            var hwnd = new WindowInteropHelper(window).Handle;
            if (hwnd == IntPtr.Zero) return;
            SetWindowLong(hwnd, GwlStyle, GetWindowLong(hwnd, GwlStyle) & ~WsMinimizeBox);
            SetWindowPos(hwnd, IntPtr.Zero, 0, 0, 0, 0, SwpNoMove | SwpNoSize | SwpNoZOrder | SwpFrameChanged);
        }
        if (new WindowInteropHelper(window).Handle != IntPtr.Zero)
            Apply();
        else
            window.SourceInitialized += (_, _) => Apply();
    }
}
