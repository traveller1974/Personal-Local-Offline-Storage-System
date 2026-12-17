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
            if (!File.Exists(path)) return new();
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
    [StructLayout(LayoutKind.Sequential)] private struct Blob { public int Size; public IntPtr Data; }
    [DllImport("crypt32.dll", SetLastError = true)]
    private static extern bool CryptProtectData(ref Blob input, string? description, IntPtr entropy, IntPtr reserved, IntPtr prompt, int flags, ref Blob output);
    [DllImport("crypt32.dll", SetLastError = true)]
    private static extern bool CryptUnprotectData(ref Blob input, IntPtr description, IntPtr entropy, IntPtr reserved, IntPtr prompt, int flags, ref Blob output);
    private static string Protect(string value)
    {
        if (value.Length == 0) return "";
        var bytes = Encoding.UTF8.GetBytes(value); var handle = GCHandle.Alloc(bytes, GCHandleType.Pinned);
        try
        {
            var input = new Blob { Size = bytes.Length, Data = handle.AddrOfPinnedObject() };
            var output = new Blob();
            if (!CryptProtectData(ref input, "LocalStockManager", IntPtr.Zero, IntPtr.Zero, IntPtr.Zero, 0, ref output))
                throw new BusinessException("密钥没存上，请再保存一次。");
            var result = new byte[output.Size]; Marshal.Copy(output.Data, result, 0, output.Size);
            Marshal.FreeHGlobal(output.Data);
            return Convert.ToBase64String(result);
        }
        finally { handle.Free(); }
    }
    private static string Unprotect(string value)
    {
        if (value.Length == 0) return "";
        var bytes = Convert.FromBase64String(value); var handle = GCHandle.Alloc(bytes, GCHandleType.Pinned);
        try
        {
            var input = new Blob { Size = bytes.Length, Data = handle.AddrOfPinnedObject() };
            var output = new Blob();
            if (!CryptUnprotectData(ref input, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero, 0, ref output)) return "";
            var result = new byte[output.Size]; Marshal.Copy(output.Data, result, 0, output.Size);
            Marshal.FreeHGlobal(output.Data);
            return Encoding.UTF8.GetString(result);
        }
        finally { handle.Free(); }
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
