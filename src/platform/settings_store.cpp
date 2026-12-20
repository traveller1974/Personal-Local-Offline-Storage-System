#include "platform/settings_store.h"
#include "core/data_paths.h"
#include "core/json.h"
#include "core/types.h"
#include "core/utf8_util.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dpapi.h>

#include <algorithm>
#include <mutex>

namespace lsm {

namespace {

std::mutex g_sort_mu;
int g_next_listener_id = 1;
std::vector<std::pair<int, std::function<void(bool)>>> g_sort_listeners;

std::wstring ui_file_for(const std::wstring& data_dir) {
    return path_combine_w(DataPaths::settings_directory_for(data_dir), L"ui.json");
}

std::wstring rec_file_for(const std::wstring& data_dir) {
    return path_combine_w(DataPaths::settings_directory_for(data_dir), L"recognition.json");
}

RecognitionSettings load_legacy_130(const std::wstring& settings_dir, const std::wstring& data_dir) {
    auto qwen_path = path_combine_w(settings_dir, L"qwen.dpapi");
    auto ds_path = path_combine_w(settings_dir, L"deepseek.dpapi");
    auto sel_path = path_combine_w(settings_dir, L"recognition-provider.txt");
    if (!file_exists_w(qwen_path) && !file_exists_w(ds_path) && !file_exists_w(sel_path)) {
        return {};
    }
    RecognitionSettings migrated;
    bool loaded_any = false;

    auto find_icase = [](const JsonValue& obj, std::string_view key) -> std::string {
        if (!obj.is_object()) return {};
        for (const auto& [k, v] : obj.obj_val) {
            if (equals_icase(k, key) && v.is_string()) return v.str_val;
        }
        return {};
    };

    if (file_exists_w(qwen_path)) {
        try {
            auto plain = RecognitionSettings::unprotect_bytes(read_all_bytes_non_locking(qwen_path));
            if (!plain.empty()) {
                JsonValue j = JsonValue::parse(std::string_view(reinterpret_cast<const char*>(plain.data()), plain.size()));
                migrated.qwen_key = find_icase(j, "ApiKey");
                std::string ep = find_icase(j, "Endpoint");
                if (!trim_utf8(ep).empty()) migrated.qwen_endpoint = ep;
                migrated.workspace = find_icase(j, "Workspace");
                loaded_any = true;
            }
        } catch (...) {}
    }
    if (file_exists_w(ds_path)) {
        try {
            auto plain = RecognitionSettings::unprotect_bytes(read_all_bytes_non_locking(ds_path));
            if (!plain.empty()) {
                JsonValue j = JsonValue::parse(std::string_view(reinterpret_cast<const char*>(plain.data()), plain.size()));
                migrated.deepseek_key = find_icase(j, "ApiKey");
                loaded_any = true;
            }
        } catch (...) {}
    }
    if (file_exists_w(sel_path)) {
        try {
            std::string sel = trim_utf8(read_all_text_utf8(sel_path));
            if (sel == "DeepSeek" || sel == "Qwen") {
                migrated.default_provider = sel;
                loaded_any = true;
            }
        } catch (...) {}
    }
    if (loaded_any) {
        try { migrated.save(data_dir); } catch (...) {}
    }
    return migrated;
}

} // namespace

// ---------- UiSettings ----------

UiSettings UiSettings::load(const std::wstring& data_dir) {
    UiSettings s;
    try {
        auto p = ui_file_for(data_dir);
        if (!file_exists_w(p)) return s;
        JsonValue j = JsonValue::parse(read_all_text_utf8(p));
        s.allow_column_sort = j.get_bool("AllowColumnSort", false);
    } catch (...) {}
    return s;
}

void UiSettings::save(const std::wstring& data_dir) const {
    auto p = ui_file_for(data_dir);
    ensure_dir_w(path_parent_w(p));
    JsonValue j = JsonValue::make_object();
    j.set("AllowColumnSort", JsonValue::make_bool(allow_column_sort));
    write_all_text_utf8(p, j.dump(false));

    std::vector<std::function<void(bool)>> copy;
    {
        std::lock_guard<std::mutex> lock(g_sort_mu);
        for (const auto& [_, fn] : g_sort_listeners) copy.push_back(fn);
    }
    for (const auto& fn : copy) fn(allow_column_sort);
}

int UiSettings::add_sort_listener(std::function<void(bool)> cb) {
    std::lock_guard<std::mutex> lock(g_sort_mu);
    int id = g_next_listener_id++;
    g_sort_listeners.emplace_back(id, std::move(cb));
    return id;
}

void UiSettings::remove_sort_listener(int id) {
    std::lock_guard<std::mutex> lock(g_sort_mu);
    g_sort_listeners.erase(
        std::remove_if(g_sort_listeners.begin(), g_sort_listeners.end(),
            [id](const auto& pair) { return pair.first == id; }),
        g_sort_listeners.end());
}

// ---------- RecognitionSettings (DPAPI compatible with C#) ----------

std::string RecognitionSettings::protect_string(const std::string& plain) {
    if (plain.empty()) return {};
    DATA_BLOB in{};
    in.cbData = static_cast<DWORD>(plain.size());
    in.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(plain.data()));
    DATA_BLOB out{};
    if (!CryptProtectData(&in, L"LocalStockManager", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        throw BusinessException("密钥没存上，请再保存一次。");
    }
    std::string b64 = base64_encode(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return b64;
}

std::vector<uint8_t> RecognitionSettings::unprotect_bytes(const std::vector<uint8_t>& cipher) {
    if (cipher.empty()) return {};
    DATA_BLOB in{};
    in.cbData = static_cast<DWORD>(cipher.size());
    in.pbData = const_cast<BYTE*>(cipher.data());
    DATA_BLOB out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        return {};
    }
    std::vector<uint8_t> plain(out.pbData, out.pbData + out.cbData);
    LocalFree(out.pbData);
    return plain;
}

std::string RecognitionSettings::unprotect_string(const std::string& b64) {
    if (b64.empty()) return {};
    try {
        auto cipher = base64_decode(b64);
        auto plain = unprotect_bytes(cipher);
        return std::string(reinterpret_cast<const char*>(plain.data()), plain.size());
    } catch (...) {
        return {};
    }
}

RecognitionSettings RecognitionSettings::load(const std::wstring& data_dir) {
    try {
        auto p = rec_file_for(data_dir);
        if (!file_exists_w(p)) {
            return load_legacy_130(path_parent_w(p), data_dir);
        }
        JsonValue j = JsonValue::parse(read_all_text_utf8(p));
        RecognitionSettings s;
        s.qwen_key = unprotect_string(j.get_string("QwenKey"));
        s.deepseek_key = unprotect_string(j.get_string("DeepSeekKey"));
        std::string ep = j.get_string("QwenEndpoint");
        if (!ep.empty()) s.qwen_endpoint = ep;
        s.workspace = j.get_string("Workspace");
        s.supplement_enabled = j.get_bool("SupplementEnabled", false);
        std::string dp = j.get_string("DefaultProvider");
        if (dp == "Qwen" || dp == "DeepSeek") s.default_provider = dp;
        return s;
    } catch (...) {
        return {};
    }
}

void RecognitionSettings::save(const std::wstring& data_dir) const {
    auto p = rec_file_for(data_dir);
    ensure_dir_w(path_parent_w(p));
    JsonValue j = JsonValue::make_object();
    j.set("QwenKey", JsonValue::make_string(protect_string(qwen_key)));
    j.set("DeepSeekKey", JsonValue::make_string(protect_string(deepseek_key)));
    j.set("QwenEndpoint", JsonValue::make_string(qwen_endpoint));
    j.set("Workspace", JsonValue::make_string(workspace));
    j.set("SupplementEnabled", JsonValue::make_bool(supplement_enabled));
    j.set("DefaultProvider", JsonValue::make_string(default_provider));
    write_all_text_utf8(p, j.dump(false));
}

} // namespace lsm
