using System.Diagnostics;
using System.Net;
using System.Net.Http.Headers;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace LocalStockManager.Core.Recognition;

public sealed partial class QwenRecognitionService(HttpClient client, QwenConfiguration configuration) : IRecognitionProvider
{
    public const string Model = "qwen3.5-ocr";
    public const string PromptVersion = "stock-invoice-v2.0";
    public static string PromptSha256 => Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(Prompt)));
    public TimeSpan Timeout { get; init; } = TimeSpan.FromSeconds(90);
    public RecognitionDiagnostic? LastDiagnostic { get; private set; }
    public Action<RecognitionDiagnostic>? DiagnosticSink { get; init; }
    public RecognitionContext Context { get; init; } = new();

    private sealed class Call(bool locate, string endpoint)
    {
        public readonly bool Locate = locate;
        public readonly string Endpoint = endpoint;
        public readonly DateTimeOffset StartedAt = DateTimeOffset.UtcNow;
        public readonly Stopwatch Watch = Stopwatch.StartNew();
        public string ImageHash = "", Raw = "", Text = "", Stage = "Validation";
        public int? Status;
        public long? Input, Output;
        public RecognitionResult? Result;
        public IReadOnlyList<TextRegion>? Regions;
        public string? Error;
    }

    private string Redact(string value)
    {
        if (!string.IsNullOrEmpty(configuration.ApiKey)) value = value.Replace(configuration.ApiKey, "[REDACTED]", StringComparison.Ordinal);
        return Regex.Replace(value, @"data:image/[a-zA-Z0-9.+-]+;base64,[A-Za-z0-9+/=\r\n]+", "[IMAGE REDACTED]");
    }

    private void Publish(Call call)
    {
        call.Watch.Stop();
        var diagnostic = new RecognitionDiagnostic(call.StartedAt, call.Locate ? "Locate" : "Recognize", Model,
            PromptVersion, Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(Context.Prompt))), Redact(call.Endpoint), call.ImageHash, call.Watch.Elapsed, call.Status,
            call.Raw, call.Text, call.Input, call.Output, call.Stage, call.Error, call.Result, call.Regions)
            { CorrectionExampleCount = Math.Min(3,Context.Examples?.Count??0) };
        LastDiagnostic = diagnostic;
        // A caller's optional recorder must not turn a successful recognition into a failure.
        try { DiagnosticSink?.Invoke(diagnostic); } catch { }
    }

    private async Task<JsonDocument> Request(string path, Call call, CancellationToken token)
    {
        var endpoint = configuration.Validate();
        call.Stage = "ImageRead";
        var bytes = await File.ReadAllBytesAsync(path, token);
        call.ImageHash = Convert.ToHexString(SHA256.HashData(bytes));
        if (bytes.Length == 0 || bytes.Length > 7 * 1024 * 1024 || 4L * ((bytes.Length + 2L) / 3) > 10 * 1024 * 1024)
            throw new RecognitionException("这张截图太大或读不出来，请重新框选小一点的范围。没有发送，也没有花钱。");
        var extension = Path.GetExtension(path);
        if (!new[] { ".png", ".jpg", ".jpeg" }.Contains(extension, StringComparer.OrdinalIgnoreCase))
            throw new RecognitionException("请选择 JPG 或 PNG 截图。未发送请求。");
        var mime = extension.Equals(".png", StringComparison.OrdinalIgnoreCase) ? "image/png" : "image/jpeg";
        var content = new List<object> { new { image = $"data:{mime};base64,{Convert.ToBase64String(bytes)}", min_pixels = 3072, max_pixels = 6553600, enable_rotate = false } };
        if (!call.Locate) content.Add(new { text = Context.Prompt });
        var body = new
        {
            model = Model, input = new { messages = new[] { new { role = "user", content } } },
            parameters = call.Locate ? (object)new { ocr_options = new { task = "advanced_recognition" } } : new { max_tokens = 16384, temperature = 0, top_p = 0.1 }
        };
        using var request = new HttpRequestMessage(HttpMethod.Post, endpoint);
        request.Headers.Authorization = new AuthenticationHeaderValue("Bearer", configuration.ApiKey);
        if (configuration.Workspace.Length > 0) request.Headers.Add("X-DashScope-WorkSpace", configuration.Workspace);
        request.Content = new StringContent(JsonSerializer.Serialize(body), Encoding.UTF8, "application/json");
        using var deadline = CancellationTokenSource.CreateLinkedTokenSource(token);
        deadline.CancelAfter(Timeout);
        call.Stage = "Transport";
        try
        {
            using var response = await client.SendAsync(request, HttpCompletionOption.ResponseHeadersRead, deadline.Token);
            call.Status = (int)response.StatusCode;
            call.Raw = Redact(await response.Content.ReadAsStringAsync(deadline.Token));
            token.ThrowIfCancellationRequested();
            if (!response.IsSuccessStatusCode)
            {
                call.Stage = "HttpError";
                var code = "";
                try
                {
                    using var error = JsonDocument.Parse(call.Raw);
                    if (error.RootElement.ValueKind == JsonValueKind.Object && error.RootElement.TryGetProperty("code", out var c) && c.ValueKind == JsonValueKind.String)
                        code = c.GetString() ?? "";
                }
                catch (JsonException) { }
                var message = code.Contains("ApiKey", StringComparison.OrdinalIgnoreCase) ? "千问密钥不对或地域选错了，请让家人检查识别设置。" :
                    new[] { "Balance", "Arrear", "Overdue", "Insufficient" }.Any(c => code.Contains(c, StringComparison.OrdinalIgnoreCase)) ? "百炼余额不足或服务欠费。" : response.StatusCode switch
                    {
                        HttpStatusCode.Unauthorized => "千问密钥不对或地域选错了，请让家人检查识别设置。",
                        HttpStatusCode.PaymentRequired => "百炼余额不足或服务欠费。",
                        HttpStatusCode.Forbidden => "千问账号没有开通这个识别服务，请让家人检查。",
                        HttpStatusCode.TooManyRequests => "千问现在太忙，请等一会儿再点一次。",
                        _ => "千问识别没成功，请检查设置后再点一次。"
                    };
                throw new RecognitionException(message + " 图片已保留；没有自动重试。");
            }
            call.Stage = "Envelope";
            return JsonDocument.Parse(call.Raw);
        }
        catch (OperationCanceledException) when (!token.IsCancellationRequested)
        {
            call.Stage = "Timeout";
            throw new RecognitionException($"百炼识别超过{Timeout.TotalSeconds:0.###}秒，已停止等待；请主动重试。");
        }
        catch (HttpRequestException)
        {
            throw new RecognitionException("连不上千问，可能是没网。照片还在，联网后再点一次。");
        }
        catch (JsonException) { throw new RecognitionException("识别服务返回的内容看不懂，请再点一次或手动填写。"); }
    }

    private static JsonElement Content(JsonDocument document, Call call)
    {
        var root = document.RootElement;
        if (root.TryGetProperty("usage", out var usage) && usage.ValueKind == JsonValueKind.Object)
        {
            if (usage.TryGetProperty("input_tokens", out var i) && i.ValueKind == JsonValueKind.Number && i.TryGetInt64(out var iv)) call.Input = iv;
            if (usage.TryGetProperty("output_tokens", out var o) && o.ValueKind == JsonValueKind.Number && o.TryGetInt64(out var ov)) call.Output = ov;
        }
        if (!root.TryGetProperty("output", out var output) || !output.TryGetProperty("choices", out var choices) ||
            choices.ValueKind != JsonValueKind.Array || choices.GetArrayLength() != 1)
            throw new RecognitionException("千问返回的内容不完整，请再点一次或手动填写。");
        var choice = choices[0];
        var content = choice.GetProperty("message").GetProperty("content");
        call.Text = string.Join("\n", content.EnumerateArray().Where(c => c.TryGetProperty("text", out _))
            .Select(c => c.GetProperty("text").GetString()));
        if (!choice.TryGetProperty("finish_reason", out var finish) || finish.GetString() != "stop")
            throw new RecognitionException("识别输出截断或未正常结束，请缩小表格范围后主动重试。");
        return content;
    }

    public async Task<RecognitionResult> RecognizeAsync(string confirmedImage, CancellationToken cancellationToken = default)
    {
        var call = new Call(false, configuration.Endpoint);
        try
        {
            using var document = await Request(confirmedImage, call, cancellationToken);
            var content = Content(document, call);
            var texts = content.EnumerateArray().Where(c => c.TryGetProperty("text", out _)).ToList();
            if (texts.Count != 1 || texts[0].GetProperty("text").ValueKind != JsonValueKind.String)
                throw new RecognitionException("识别结果没有完整结构化文字。");
            call.Stage = "ModelParse";
            var parsed = RecognitionParser.Parse(call.Text);
            cancellationToken.ThrowIfCancellationRequested();
            call.Result = parsed with { Elapsed = call.Watch.Elapsed, InputTokens = call.Input, OutputTokens = call.Output, Provider = "Qwen", PromptVersion = PromptVersion };
            call.Stage = "Completed";
            return call.Result;
        }
        catch (OperationCanceledException) { call.Stage = "Cancelled"; call.Error = "识别已取消。"; throw; }
        catch (Exception ex) when (ex is JsonException or InvalidOperationException or KeyNotFoundException)
        {
            call.Error = "千问返回的内容不完整，请再点一次或手动填写。";
            throw new RecognitionException(call.Error);
        }
        catch (Exception ex) { call.Error = Redact(ex.Message); throw; }
        finally { Publish(call); }
    }

    public async Task<IReadOnlyList<TextRegion>> LocateAsync(string confirmedImage, CancellationToken cancellationToken = default)
    {
        var call = new Call(true, configuration.Endpoint);
        try
        {
            using var document = await Request(confirmedImage, call, cancellationToken);
            var content = Content(document, call);
            call.Stage = "LocateParse";
            var regions = new List<TextRegion>();
            foreach (var entry in content.EnumerateArray())
                if (entry.TryGetProperty("ocr_result", out var ocr) && ocr.TryGetProperty("words_info", out var words))
                    foreach (var word in words.EnumerateArray())
                    {
                        var rect = word.GetProperty("rotate_rect").EnumerateArray().Select(p => p.GetDouble()).ToArray();
                        if (rect.Length != 5 || rect.Any(p => !double.IsFinite(p)) || rect[2] <= 0 || rect[3] <= 0)
                            throw new RecognitionException("文字定位坐标无效。");
                        regions.Add(new(word.GetProperty("text").GetString() ?? "", rect[0], rect[1], rect[2], rect[3], rect[4]));
                    }
            cancellationToken.ThrowIfCancellationRequested();
            call.Regions = regions;
            call.Stage = "Completed";
            return regions;
        }
        catch (OperationCanceledException) { call.Stage = "Cancelled"; call.Error = "文字定位已取消。"; throw; }
        catch (Exception ex) when (ex is JsonException or InvalidOperationException or KeyNotFoundException)
        {
            call.Error = "文字定位响应无效。";
            throw new RecognitionException(call.Error);
        }
        catch (Exception ex) { call.Error = Redact(ex.Message); throw; }
        finally { Publish(call); }
    }
}
