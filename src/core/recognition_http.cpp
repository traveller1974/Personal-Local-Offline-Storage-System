#include "core/recognition_core.h"
#include "core/json.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>

#include <chrono>
#include <regex>

namespace lsm::RecognitionHttp {

namespace {

std::string redact_text(std::string value, const std::string& api_key) {
    if (!api_key.empty()) value = replace_all(value, api_key, "[REDACTED]");
    // Strip data:image/...;base64,... blobs
    size_t pos = 0;
    while ((pos = value.find("data:image/", pos)) != std::string::npos) {
        size_t b64 = value.find(";base64,", pos);
        if (b64 == std::string::npos || b64 - pos > 32) { pos += 11; continue; }
        size_t end = b64 + 8;
        while (end < value.size()) {
            char c = value[end];
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                c == '+' || c == '/' || c == '=' || c == '\r' || c == '\n') ++end;
            else break;
        }
        value.replace(pos, end - pos, "[IMAGE REDACTED]");
        pos += 16;
    }
    return value;
}

std::string post_json_https(const std::string& url,
                            const std::vector<std::wstring>& headers,
                            const std::string& body,
                            int timeout_seconds,
                            std::atomic<bool>* cancel_flag,
                            int& status_out) {
    status_out = 0;
    std::wstring wurl = utf8_to_wide(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256]{};
    wchar_t path[1024]{};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 255;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 1023;
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) {
        throw RecognitionException("识别服务地址解析失败。");
    }

    // Disable proxy and auto-redirect (matches SocketsHttpHandler UseProxy=false, AllowAutoRedirect=false)
    HINTERNET hSession = WinHttpOpen(L"LocalStockManager/2.0",
        WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) throw RecognitionException("无法初始化网络组件。");
    struct SessionGuard { HINTERNET h; ~SessionGuard() { if (h) WinHttpCloseHandle(h); } } sg{hSession};

    int ms = timeout_seconds * 1000;
    WinHttpSetTimeouts(hSession, 15000, 15000, ms, ms);

    HINTERNET hConnect = WinHttpConnect(hSession, host, uc.nPort, 0);
    if (!hConnect) throw RecognitionException("连不上识别服务器，可能是没网。");
    struct ConnGuard { HINTERNET h; ~ConnGuard() { if (h) WinHttpCloseHandle(h); } } cg{hConnect};

    HINTERNET hReq = WinHttpOpenRequest(hConnect, L"POST", path, nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!hReq) throw RecognitionException("无法创建识别请求。");
    struct ReqGuard { HINTERNET h; ~ReqGuard() { if (h) WinHttpCloseHandle(h); } } rg{hReq};

    DWORD redirect_policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(hReq, WINHTTP_OPTION_REDIRECT_POLICY, &redirect_policy, sizeof(redirect_policy));

    for (const auto& hdr : headers) {
        WinHttpAddRequestHeaders(hReq, hdr.c_str(), static_cast<DWORD>(hdr.size()),
            WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }

    if (cancel_flag && cancel_flag->load()) throw OperationCancelledException();

    BOOL ok = WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
        const_cast<char*>(body.data()), static_cast<DWORD>(body.size()),
        static_cast<DWORD>(body.size()), 0);
    if (!ok) {
        if (cancel_flag && cancel_flag->load()) throw OperationCancelledException();
        DWORD err = GetLastError();
        if (err == ERROR_WINHTTP_TIMEOUT) throw RecognitionException("识别请求超时，已停止等待；请主动重试。");
        throw RecognitionException("连不上识别服务，可能是没网。照片还在，联网后再点一次。");
    }

    if (cancel_flag && cancel_flag->load()) throw OperationCancelledException();
    if (!WinHttpReceiveResponse(hReq, nullptr)) {
        if (cancel_flag && cancel_flag->load()) throw OperationCancelledException();
        DWORD err = GetLastError();
        if (err == ERROR_WINHTTP_TIMEOUT) throw RecognitionException("识别请求超时，已停止等待；请主动重试。");
        throw RecognitionException("连不上识别服务，可能是没网。照片还在，联网后再点一次。");
    }

    DWORD status = 0, slen = sizeof(status);
    WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &status, &slen, WINHTTP_NO_HEADER_INDEX);
    status_out = static_cast<int>(status);

    std::string resp;
    DWORD avail = 0;
    while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
        if (cancel_flag && cancel_flag->load()) throw OperationCancelledException();
        size_t old = resp.size();
        resp.resize(old + avail);
        DWORD got = 0;
        if (!WinHttpReadData(hReq, resp.data() + old, avail, &got)) {
            resp.resize(old);
            break;
        }
        resp.resize(old + got);
    }
    return resp;
}

std::string mime_for_image_path(const std::wstring& path) {
    auto ext = path_extension_lower_w(path);
    if (ext == L".png") return "image/png";
    if (ext == L".jpg" || ext == L".jpeg") return "image/jpeg";
    throw RecognitionException("请选择 JPG 或 PNG 截图。未发送请求。");
}

} // namespace

RecognitionResult recognize_qwen(const QwenConfiguration& cfg,
                                 const std::wstring& confirmed_image,
                                 const RecognitionContext& ctx,
                                 std::atomic<bool>* cancel_flag,
                                 RecognitionDiagnostic* diag_out) {
    auto t0 = std::chrono::steady_clock::now();
    RecognitionDiagnostic diag;
    diag.started_at = local_now_parts().to_iso_o();
    diag.operation = "Recognize";
    diag.model = QwenConfiguration::Model;
    diag.prompt_version = QwenConfiguration::PromptVersion;
    diag.endpoint = redact_text(cfg.endpoint, cfg.api_key);
    diag.stage = "Validation";

    auto finish = [&]() {
        diag.elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        if (diag_out) *diag_out = diag;
    };

    try {
        std::string endpoint = cfg.validate();
        diag.stage = "ImageRead";
        auto bytes = read_all_bytes_non_locking(confirmed_image);
        diag.image_sha256 = sha256_hex(bytes);
        if (bytes.empty() || bytes.size() > 7 * 1024 * 1024 ||
            4ULL * ((bytes.size() + 2) / 3) > 10 * 1024 * 1024) {
            throw RecognitionException("这张截图太大或读不出来，请重新框选小一点的范围。没有发送，也没有花钱。");
        }
        std::string mime = mime_for_image_path(confirmed_image);
        std::string prompt = ctx.build_prompt();
        diag.prompt_sha256 = sha256_hex(prompt);
        diag.correction_example_count = static_cast<int>(std::min<size_t>(3, ctx.examples.size()));

        JsonValue content = JsonValue::make_array();
        JsonValue img_obj = JsonValue::make_object();
        img_obj.set("image", JsonValue::make_string("data:" + mime + ";base64," + base64_encode(bytes)));
        img_obj.set("min_pixels", JsonValue::make_int(3072));
        img_obj.set("max_pixels", JsonValue::make_int(6553600));
        img_obj.set("enable_rotate", JsonValue::make_bool(false));
        content.push(std::move(img_obj));
        JsonValue txt_obj = JsonValue::make_object();
        txt_obj.set("text", JsonValue::make_string(prompt));
        content.push(std::move(txt_obj));

        JsonValue msg = JsonValue::make_object();
        msg.set("role", JsonValue::make_string("user"));
        msg.set("content", std::move(content));
        JsonValue messages = JsonValue::make_array();
        messages.push(std::move(msg));
        JsonValue input = JsonValue::make_object();
        input.set("messages", std::move(messages));
        JsonValue params = JsonValue::make_object();
        params.set("max_tokens", JsonValue::make_int(16384));
        params.set("temperature", JsonValue::make_int(0));
        params.set("top_p", JsonValue::make_double(0.1));
        JsonValue body = JsonValue::make_object();
        body.set("model", JsonValue::make_string(QwenConfiguration::Model));
        body.set("input", std::move(input));
        body.set("parameters", std::move(params));

        std::vector<std::wstring> headers = {
            L"Content-Type: application/json; charset=utf-8",
            L"Authorization: Bearer " + utf8_to_wide(cfg.api_key)
        };
        if (!cfg.workspace.empty()) {
            headers.push_back(L"X-DashScope-WorkSpace: " + utf8_to_wide(cfg.workspace));
        }

        diag.stage = "Transport";
        int http_status = 0;
        std::string raw = post_json_https(endpoint, headers, body.dump(false),
            RecognitionPolicy::RequestTimeoutSeconds, cancel_flag, http_status);
        diag.http_status = http_status;
        diag.raw_response = redact_text(raw, cfg.api_key);

        if (http_status < 200 || http_status >= 300) {
            diag.stage = "HttpError";
            std::string code;
            try {
                JsonValue err = JsonValue::parse(diag.raw_response);
                code = err.get_string("code");
            } catch (...) {}
            std::string msg_text;
            if (contains_icase(code, "ApiKey")) msg_text = "千问密钥不对或地域选错了，请让家人检查识别设置。";
            else if (contains_icase(code, "Balance") || contains_icase(code, "Arrear") ||
                     contains_icase(code, "Overdue") || contains_icase(code, "Insufficient"))
                msg_text = "百炼余额不足或服务欠费。";
            else if (http_status == 401) msg_text = "千问密钥不对或地域选错了，请让家人检查识别设置。";
            else if (http_status == 402) msg_text = "百炼余额不足或服务欠费。";
            else if (http_status == 403) msg_text = "千问账号没有开通这个识别服务，请让家人检查。";
            else if (http_status == 429) msg_text = "千问现在太忙，请等一会儿再点一次。";
            else msg_text = "千问识别没成功，请检查设置后再点一次。";
            throw RecognitionException(msg_text + " 图片已保留；没有自动重试。");
        }

        diag.stage = "Envelope";
        JsonValue doc = JsonValue::parse(diag.raw_response);
        if (const auto* usage = doc.find("usage"); usage && usage->is_object()) {
            if (const auto* it = usage->find("input_tokens"); it && it->is_number()) diag.input_tokens = it->num_int;
            if (const auto* ot = usage->find("output_tokens"); ot && ot->is_number()) diag.output_tokens = ot->num_int;
        }
        const JsonValue* output = doc.find("output");
        const JsonValue* choices = output ? output->find("choices") : nullptr;
        if (!choices || !choices->is_array() || choices->arr_val.size() != 1) {
            throw RecognitionException("千问返回的内容不完整，请再点一次或手动填写。");
        }
        const auto& choice = choices->arr_val[0];
        if (choice.get_string("finish_reason") != "stop") {
            throw RecognitionException("识别输出截断或未正常结束，请缩小表格范围后主动重试。");
        }
        const JsonValue* message = choice.find("message");
        const JsonValue* content_arr = message ? message->find("content") : nullptr;
        if (!content_arr || !content_arr->is_array()) {
            throw RecognitionException("识别结果没有完整结构化文字。");
        }
        std::vector<std::string> texts;
        for (const auto& c : content_arr->arr_val) {
            if (const auto* tp = c.find("text"); tp && tp->is_string()) texts.push_back(tp->str_val);
        }
        if (texts.size() != 1) throw RecognitionException("识别结果没有完整结构化文字。");
        diag.model_text = texts[0];

        diag.stage = "ModelParse";
        RecognitionResult parsed = RecognitionParser::parse(diag.model_text);
        parsed.elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        parsed.input_tokens = diag.input_tokens;
        parsed.output_tokens = diag.output_tokens;
        parsed.provider = "Qwen";
        parsed.prompt_version = QwenConfiguration::PromptVersion;
        diag.stage = "Completed";
        finish();
        return parsed;
    } catch (const OperationCancelledException&) {
        diag.stage = "Cancelled";
        diag.error = "识别已取消。";
        finish();
        throw;
    } catch (const RecognitionException& ex) {
        diag.error = redact_text(ex.what(), cfg.api_key);
        finish();
        throw;
    } catch (const std::exception&) {
        diag.error = "千问返回的内容不完整，请再点一次或手动填写。";
        finish();
        throw RecognitionException(diag.error);
    }
}

RecognitionResult recognize_deepseek(const DeepSeekConfiguration& cfg,
                                     const std::wstring& confirmed_image,
                                     const RecognitionContext& ctx,
                                     std::atomic<bool>* cancel_flag,
                                     RecognitionDiagnostic* diag_out) {
    auto t0 = std::chrono::steady_clock::now();
    RecognitionDiagnostic diag;
    diag.started_at = local_now_parts().to_iso_o();
    diag.operation = "Recognize";
    diag.model = DeepSeekConfiguration::Model;
    diag.prompt_version = QwenConfiguration::PromptVersion;
    diag.endpoint = cfg.endpoint;
    diag.stage = "Validation";

    auto finish = [&]() {
        diag.elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        if (diag_out) *diag_out = diag;
    };

    try {
        std::string endpoint = cfg.validate();
        diag.stage = "ImageRead";
        std::vector<std::wstring> paths = {confirmed_image};
        for (size_t i = 0; i < ctx.detail_images.size() && i < static_cast<size_t>(RecognitionPolicy::MaxSegments); ++i) {
            paths.push_back(ctx.detail_images[i]);
        }
        diag.detail_image_count = static_cast<int>(paths.size() - 1);

        JsonValue content = JsonValue::make_array();
        for (size_t i = 0; i < paths.size(); ++i) {
            auto bytes = read_all_bytes_non_locking(paths[i]);
            if (i == 0) diag.image_sha256 = sha256_hex(bytes);
            if (bytes.empty() || bytes.size() > 7 * 1024 * 1024) {
                throw RecognitionException("这张截图太大，请重新框选小一点的范围。没有发送，也没有花钱。");
            }
            std::string mime = mime_for_image_path(paths[i]);
            JsonValue url_obj = JsonValue::make_object();
            url_obj.set("url", JsonValue::make_string("data:" + mime + ";base64," + base64_encode(bytes)));
            JsonValue item = JsonValue::make_object();
            item.set("type", JsonValue::make_string("image_url"));
            item.set("image_url", std::move(url_obj));
            content.push(std::move(item));
        }

        std::string prompt = ctx.build_prompt();
        if (paths.size() > 1) {
            prompt += "\n第一张为整单，后续图片为同一单据自上向下的细节片段。以细节为准，参考整单表头和分区。重复展示的表头、交界区域只提取一次；不同位置出现的同名货品必须保留。按整单原位置输出，禁止按名称去重。";
        }
        diag.prompt_sha256 = sha256_hex(prompt);
        diag.correction_example_count = static_cast<int>(std::min<size_t>(3, ctx.examples.size()));

        JsonValue txt_item = JsonValue::make_object();
        txt_item.set("type", JsonValue::make_string("text"));
        txt_item.set("text", JsonValue::make_string(prompt));
        content.push(std::move(txt_item));

        JsonValue msg = JsonValue::make_object();
        msg.set("role", JsonValue::make_string("user"));
        msg.set("content", std::move(content));
        JsonValue messages = JsonValue::make_array();
        messages.push(std::move(msg));

        JsonValue resp_fmt = JsonValue::make_object();
        resp_fmt.set("type", JsonValue::make_string("json_object"));
        JsonValue thinking = JsonValue::make_object();
        thinking.set("type", JsonValue::make_string("disabled"));

        JsonValue body = JsonValue::make_object();
        body.set("model", JsonValue::make_string(DeepSeekConfiguration::Model));
        body.set("messages", std::move(messages));
        body.set("response_format", std::move(resp_fmt));
        body.set("max_tokens", JsonValue::make_int(16384));
        body.set("temperature", JsonValue::make_int(0));
        body.set("thinking", std::move(thinking));

        std::vector<std::wstring> headers = {
            L"Content-Type: application/json; charset=utf-8",
            L"Authorization: Bearer " + utf8_to_wide(cfg.api_key)
        };

        diag.stage = "Transport";
        int http_status = 0;
        std::string raw = post_json_https(endpoint, headers, body.dump(false),
            RecognitionPolicy::RequestTimeoutSeconds, cancel_flag, http_status);
        diag.http_status = http_status;
        diag.raw_response = redact_text(raw, cfg.api_key);

        if (http_status < 200 || http_status >= 300) {
            diag.stage = "HttpError";
            if (http_status == 401) throw RecognitionException("DeepSeek 密钥不对，请让家人检查识别设置。");
            if (http_status == 402) throw RecognitionException("DeepSeek 余额不足，充值后再点一次。");
            if (http_status == 403) throw RecognitionException("DeepSeek 账号权限不足，请让家人检查。");
            if (http_status == 429) throw RecognitionException("DeepSeek 现在太忙，请等一会儿再点一次。");
            throw RecognitionException("DeepSeek 暂时识别不了，请等一会儿再点一次。");
        }

        diag.stage = "Envelope";
        JsonValue doc = JsonValue::parse(diag.raw_response);
        if (const auto* usage = doc.find("usage"); usage && usage->is_object()) {
            if (const auto* it = usage->find("prompt_tokens"); it && it->is_number()) diag.input_tokens = it->num_int;
            if (const auto* ot = usage->find("completion_tokens"); ot && ot->is_number()) diag.output_tokens = ot->num_int;
        }
        const JsonValue* choices = doc.find("choices");
        if (!choices || !choices->is_array() || choices->arr_val.size() != 1 ||
            choices->arr_val[0].get_string("finish_reason") != "stop") {
            throw RecognitionException("识别输出没有完整结束，请缩小表格范围后重试。");
        }
        const JsonValue* message = choices->arr_val[0].find("message");
        diag.model_text = message ? message->get_string("content") : "";
        if (trim_utf8(diag.model_text).empty()) {
            throw RecognitionException("DeepSeek 没返回内容，请再点一次或手动填写。");
        }

        diag.stage = "ModelParse";
        RecognitionResult parsed = RecognitionParser::parse(diag.model_text);
        parsed.elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        parsed.input_tokens = diag.input_tokens;
        parsed.output_tokens = diag.output_tokens;
        parsed.provider = "DeepSeek";
        parsed.prompt_version = QwenConfiguration::PromptVersion;
        diag.stage = "Completed";
        finish();
        return parsed;
    } catch (const OperationCancelledException&) {
        diag.stage = "Cancelled";
        diag.error = "识别已取消。";
        finish();
        throw;
    } catch (const RecognitionException& ex) {
        diag.error = redact_text(ex.what(), cfg.api_key);
        finish();
        throw;
    } catch (const std::exception&) {
        diag.error = "DeepSeek 返回的内容不完整，请再点一次或手动填写。";
        finish();
        throw RecognitionException(diag.error);
    }
}

} // namespace lsm::RecognitionHttp
