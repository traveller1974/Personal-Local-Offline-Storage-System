namespace LocalStockManager.Core.Recognition;

public sealed record QwenConfiguration(string ApiKey, string Endpoint, string Workspace = "")
{
    public const string Beijing = "https://dashscope.aliyuncs.com/api/v1/services/aigc/multimodal-generation/generation";
    public Uri Validate()
    {
        if (string.IsNullOrWhiteSpace(ApiKey)) throw new RecognitionException("还没有填千问密钥，请让家人先在识别设置里填好。");
        if (!Uri.TryCreate(Endpoint, UriKind.Absolute, out var uri) || uri.Scheme != "https" || uri.Port != 443 ||
            uri.UserInfo.Length > 0 || uri.Query.Length > 0 || uri.Fragment.Length > 0 ||
            !(uri.Host == "dashscope.aliyuncs.com" || uri.Host == "dashscope-intl.aliyuncs.com" || uri.Host == "dashscope-us.aliyuncs.com" ||
              uri.Host.EndsWith(".maas.aliyuncs.com", StringComparison.OrdinalIgnoreCase)) ||
            uri.AbsolutePath != "/api/v1/services/aigc/multimodal-generation/generation")
            throw new RecognitionException("千问服务地址不对，请让家人检查识别设置。");
        if (Workspace.Any(c => !char.IsAsciiLetterOrDigit(c) && c != '-' && c != '_'))
            throw new RecognitionException("千问业务空间填错了，请让家人检查识别设置。");
        return uri;
    }
}
