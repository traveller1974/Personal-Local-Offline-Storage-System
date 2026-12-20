#pragma once

#include "core/types.h"
#include <atomic>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lsm {

enum class RecognitionProviderKind { Qwen, DeepSeek };

struct QwenConfiguration {
    static constexpr const char* BeijingEndpoint =
        "https://dashscope.aliyuncs.com/api/v1/services/aigc/multimodal-generation/generation";
    static constexpr const char* Model = "qwen3.5-ocr";
    static constexpr const char* PromptVersion = "stock-invoice-v2.0";

    std::string api_key;
    std::string endpoint = BeijingEndpoint;
    std::string workspace;

    std::string validate() const; // returns validated endpoint
};

struct DeepSeekConfiguration {
    static constexpr const char* Endpoint = "https://api.deepseek.com/chat/completions";
    static constexpr const char* Model = "deepseek-flash";

    std::string api_key;
    std::string endpoint = Endpoint;

    std::string validate() const;
};

namespace QwenPrompt {
    const std::string& text();
}

struct RecognitionContext {
    std::string base_prompt;
    std::vector<CorrectionExample> examples;
    std::vector<std::wstring> detail_images;

    std::string build_prompt() const;
};

struct RecognitionDiagnostic {
    std::string started_at;
    std::string operation;
    std::string model;
    std::string prompt_version;
    std::string prompt_sha256;
    std::string endpoint;
    std::string image_sha256;
    int64_t elapsed_ms = 0;
    std::optional<int> http_status;
    std::string raw_response;
    std::string model_text;
    std::optional<int64_t> input_tokens;
    std::optional<int64_t> output_tokens;
    std::string stage;
    std::string error;
    int correction_example_count = 0;
    int detail_image_count = 0;
};

namespace RecognitionPolicy {
    inline constexpr int MaxLongEdge = 2560;
    inline constexpr int JpegQuality = 85;
    inline constexpr int64_t MaxUploadBytes = 2LL * 1024 * 1024;
    inline constexpr int MaxSegments = 4;
    inline constexpr int SegmentOverlap = 60;
    inline constexpr int TotalBudgetSeconds = 180;
    inline constexpr int RequestTimeoutSeconds = 90;

    struct ImageDecision { int width = 0; int height = 0; bool reencode = false; std::string reason; };
    struct Segment { int y = 0; int height = 0; };

    ImageDecision decide_image(int width, int height, int64_t bytes);
    std::vector<Segment> plan_segments(int width, int height);
    std::vector<std::string> upgrade_reasons(const RecognitionResult& result);
    double estimate_cost_yuan(RecognitionProviderKind provider, int segment_count = 0);
    std::string cost_text(RecognitionProviderKind provider, int segment_count = 0);
    std::vector<std::string> quantity_warnings(const RecognizedRow& row, bool actual_column_confirmed);
    bool has_missing_fields(const RecognitionResult& result);
} // namespace RecognitionPolicy

namespace RecognitionParser {
    bool is_valid_quantity(std::string_view text, int64_t& value_out) noexcept;
    RecognitionResult parse(std::string_view text);
    std::string serialize_result(const RecognitionResult& r);
    RecognitionResult deserialize_result(std::string_view json);
} // namespace RecognitionParser

class RecognitionCache {
public:
    explicit RecognitionCache(std::wstring dir) : dir_(std::move(dir)) {}
    const std::wstring& directory() const noexcept { return dir_; }
    static std::string key_for(const std::vector<uint8_t>& image_bytes, RecognitionProviderKind provider, std::string_view model);
    std::optional<RecognitionResult> try_get(const std::vector<uint8_t>& image_bytes, RecognitionProviderKind provider, std::string_view model) const;
    void put(const std::vector<uint8_t>& image_bytes, RecognitionProviderKind provider, std::string_view model, const RecognitionResult& result) const;
    int count() const;
    void clear() const;
private:
    std::wstring dir_;
    std::wstring path_for(std::string_view key) const;
};

struct OrchestratedResult {
    RecognitionResult result;
    bool from_cache = false;
    bool supplemented = false;
};

class RecognitionOrchestrator {
public:
    RecognitionOrchestrator(RecognitionCache* cache, bool supplement_enabled)
        : cache_(cache), supplement_enabled_(supplement_enabled) {}

    OrchestratedResult run(
        RecognitionProviderKind provider,
        std::string_view model,
        const std::vector<uint8_t>& image_bytes,
        const std::function<RecognitionResult(bool supplement, std::atomic<bool>*)>& call,
        bool has_correction_examples,
        std::atomic<bool>* cancel_flag = nullptr);

private:
    RecognitionCache* cache_;
    bool supplement_enabled_;
};

// Human review gate
struct PhotoReviewItem {
    std::optional<int64_t> product_id;
    ProductType type = ProductType::Unknown;
    std::string name;
    std::string spec;
    std::string color;
    std::string quantity_text;
    bool from_recognition = false;
    bool is_checked = false;
    bool has_warning = false;
};

struct PhotoReviewValidation {
    bool ok = false;
    std::optional<int> focus_row_index;
    std::string message;
};

namespace PhotoReviewRules {
    PhotoReviewValidation validate(const std::vector<PhotoReviewItem>& rows);
} // namespace PhotoReviewRules

// Offline OCR position-based parser (InvoiceParser.cs parity)
struct OcrPoint { double x = 0; double y = 0; };
struct OcrBlock {
    std::string text;
    double confidence = 0.0;
    std::vector<OcrPoint> box;
    double cx() const noexcept;
    double cy() const noexcept;
    double height() const noexcept;
};
struct OcrResponse {
    std::string request_id;
    bool success = false;
    int image_width = 0;
    int image_height = 0;
    std::vector<OcrBlock> blocks;
};
struct QuantityColumn { std::string id; std::string label; double x = 0; };
struct InvoiceRow {
    std::string name;
    std::string spec;
    std::string raw_quantity;
    double confidence = 0.0;
    std::string warning;
    std::string color;
    std::string material_code;
    std::string shortage;
};
struct InvoiceParseResult {
    std::vector<QuantityColumn> quantity_columns;
    std::vector<InvoiceRow> rows;
    bool needs_column = false;
    std::string message;
};

namespace InvoiceParser {
    InvoiceParseResult parse(const OcrResponse& response, std::string_view quantity_column_id = "");
} // namespace InvoiceParser

// HTTP Recognition Services (WinHTTP TLS 1.3, no proxy, no auto-redirect)
namespace RecognitionHttp {
    RecognitionResult recognize_qwen(const QwenConfiguration& cfg,
                                     const std::wstring& confirmed_image,
                                     const RecognitionContext& ctx,
                                     std::atomic<bool>* cancel_flag = nullptr,
                                     RecognitionDiagnostic* diag_out = nullptr);

    RecognitionResult recognize_deepseek(const DeepSeekConfiguration& cfg,
                                         const std::wstring& confirmed_image,
                                         const RecognitionContext& ctx,
                                         std::atomic<bool>* cancel_flag = nullptr,
                                         RecognitionDiagnostic* diag_out = nullptr);
} // namespace RecognitionHttp

} // namespace lsm
