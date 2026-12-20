#pragma once

#include <functional>
#include <string>
#include <vector>

namespace lsm {

struct UiSettings {
    bool allow_column_sort = false;

    static UiSettings load(const std::wstring& data_dir);
    void save(const std::wstring& data_dir) const;

    static int add_sort_listener(std::function<void(bool)> cb);
    static void remove_sort_listener(int id);
};

struct RecognitionSettings {
    std::string qwen_key;
    std::string deepseek_key;
    std::string qwen_endpoint = "https://dashscope.aliyuncs.com/api/v1/services/aigc/multimodal-generation/generation";
    std::string workspace;
    bool supplement_enabled = false;
    std::string default_provider = "Qwen";

    static RecognitionSettings load(const std::wstring& data_dir);
    void save(const std::wstring& data_dir) const;

    // DPAPI helpers exposed for unit tests
    static std::string protect_string(const std::string& plain);
    static std::string unprotect_string(const std::string& b64);
    static std::vector<uint8_t> unprotect_bytes(const std::vector<uint8_t>& cipher);
};

} // namespace lsm
