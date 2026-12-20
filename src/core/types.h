#pragma once

#include "core/utf8_util.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace lsm {

class BusinessException : public std::runtime_error {
public:
    explicit BusinessException(const std::string& msg) : std::runtime_error(msg) {}
};

class RecognitionException : public std::runtime_error {
public:
    explicit RecognitionException(const std::string& msg) : std::runtime_error(msg) {}
};

class OperationCancelledException : public std::runtime_error {
public:
    OperationCancelledException() : std::runtime_error("操作已取消。") {}
};

struct IClock {
    virtual ~IClock() = default;
    virtual DateTimeParts now() const = 0;
    virtual DateOnly today() const = 0;
};

struct SystemClock : IClock {
    DateTimeParts now() const override { return local_now_parts(); }
    DateOnly today() const override { return local_today(); }
};

enum class DocumentKind { Opening, Purchase, Sale, Transfer, Void, Adjust };
enum class RecordStatus { Valid, Voided };
enum class StatusFilter { Valid, Voided, All };
enum class DatePreset {
    Today, Yesterday, Last7Days, PreviousMonth, Last3Months,
    Last6Months, PreviousYear, Custom, Last30Days, CurrentYear, Last12Months
};
enum class ProductType { Unknown = 0, Vehicle = 1, Battery = 2, Charger = 3, Accessory = 4 };
enum class ProductPhotoStatus { None, Ready, Missing, InvalidPath, Corrupted };

inline std::string to_string(DocumentKind k) {
    switch (k) {
        case DocumentKind::Opening: return "Opening";
        case DocumentKind::Purchase: return "Purchase";
        case DocumentKind::Sale: return "Sale";
        case DocumentKind::Transfer: return "Transfer";
        case DocumentKind::Void: return "Void";
        case DocumentKind::Adjust: return "Adjust";
    }
    return "Opening";
}
inline bool parse_document_kind(std::string_view s, DocumentKind& out) noexcept {
    if (s == "Opening") { out = DocumentKind::Opening; return true; }
    if (s == "Purchase") { out = DocumentKind::Purchase; return true; }
    if (s == "Sale") { out = DocumentKind::Sale; return true; }
    if (s == "Transfer") { out = DocumentKind::Transfer; return true; }
    if (s == "Void") { out = DocumentKind::Void; return true; }
    if (s == "Adjust") { out = DocumentKind::Adjust; return true; }
    return false;
}

inline std::string to_string(RecordStatus s) {
    return s == RecordStatus::Voided ? "Voided" : "Valid";
}
inline RecordStatus parse_record_status(std::string_view s) noexcept {
    return s == "Voided" ? RecordStatus::Voided : RecordStatus::Valid;
}

inline std::string to_string(ProductType t) {
    switch (t) {
        case ProductType::Vehicle: return "Vehicle";
        case ProductType::Battery: return "Battery";
        case ProductType::Charger: return "Charger";
        case ProductType::Accessory: return "Accessory";
        default: return "Unknown";
    }
}
inline bool parse_product_type(std::string_view s, ProductType& out) noexcept {
    if (s == "Vehicle") { out = ProductType::Vehicle; return true; }
    if (s == "Battery") { out = ProductType::Battery; return true; }
    if (s == "Charger") { out = ProductType::Charger; return true; }
    if (s == "Accessory") { out = ProductType::Accessory; return true; }
    if (s == "Unknown") { out = ProductType::Unknown; return true; }
    return false;
}

namespace Rules {
    inline constexpr int64_t LowStockThreshold = 5;
    inline constexpr int64_t MaxQuantity = 2147483647LL; // int.MaxValue

    inline std::string type_name(ProductType type) {
        switch (type) {
            case ProductType::Vehicle: return "成车";
            case ProductType::Battery: return "电池";
            case ProductType::Charger: return "充电器";
            case ProductType::Accessory: return "附件";
            default: return "待补全";
        }
    }

    inline std::string unit(ProductType type) {
        switch (type) {
            case ProductType::Vehicle: return "辆";
            case ProductType::Battery: return "组";
            case ProductType::Charger: return "个";
            case ProductType::Accessory: return "件";
            default: throw BusinessException("请选择四类货物类型。");
        }
    }

    inline std::string kind_name(DocumentKind kind) {
        switch (kind) {
            case DocumentKind::Opening: return "期初";
            case DocumentKind::Purchase: return "进货";
            case DocumentKind::Sale: return "出货";
            case DocumentKind::Transfer: return "调拨";
            case DocumentKind::Adjust: return "盘点调整";
            default: return "作废反向";
        }
    }

    inline void validate_quantity(int64_t value, bool zero_allowed = false) {
        if (value < (zero_allowed ? 0 : 1) || value > MaxQuantity) {
            throw BusinessException(zero_allowed
                ? "数量必须是0到2147483647之间的整数。"
                : "数量必须是1到2147483647之间的整数。");
        }
    }

    inline void validate_balance(int64_t warehouse, int64_t store) {
        if (warehouse < 0 || store < 0)
            throw BusinessException("仓库或店面库存不足，操作未记账。请先调整库存分布或核对单据。");
        if (warehouse > MaxQuantity || store > MaxQuantity || warehouse + store > MaxQuantity)
            throw BusinessException("库存合计超过允许上限，操作未记账。");
    }

    inline void validate_balance_for(ProductType type, int64_t warehouse, int64_t store) {
        if (warehouse > MaxQuantity || store > MaxQuantity || warehouse + store > MaxQuantity)
            throw BusinessException("库存合计超过允许上限，操作未记账。");
        if (type != ProductType::Accessory && (warehouse < 0 || store < 0))
            throw BusinessException("仓库或店面库存不足，操作未记账。请先调整库存分布或核对单据。");
    }

    inline std::pair<DateOnly, DateOnly> dates(DatePreset preset, DateOnly today) noexcept {
        switch (preset) {
            case DatePreset::Today: return {today, today};
            case DatePreset::Yesterday: { auto d = today.add_days(-1); return {d, d}; }
            case DatePreset::Last7Days: return {today.add_days(-6), today};
            case DatePreset::Last30Days: return {today.add_days(-29), today};
            case DatePreset::PreviousMonth: {
                DateOnly first_this{today.year, today.month, 1};
                return {first_this.add_months(-1), first_this.add_days(-1)};
            }
            case DatePreset::Last3Months: return {today.add_months(-3), today};
            case DatePreset::Last6Months: return {today.add_months(-6), today};
            case DatePreset::PreviousYear: return {{today.year - 1, 1, 1}, {today.year - 1, 12, 31}};
            case DatePreset::CurrentYear: return {{today.year, 1, 1}, today};
            case DatePreset::Last12Months: return {today.add_months(-12), today};
            default: return {today, today};
        }
    }
} // namespace Rules

struct Product {
    int64_t id = 0;
    std::string name;
    std::string spec;
    std::string unit;
    bool active = true;
    int64_t warehouse = 0;
    int64_t store = 0;
    ProductType type = ProductType::Unknown;
    std::optional<std::string> color;
    std::optional<std::string> material_code;
    bool complete = false;
    std::string note;
    std::optional<std::string> photo_path;
    int64_t missing_count = 0;
    std::string missing_note;
    std::string fit_models;
    std::string location;
    std::string alias;

    int64_t total() const noexcept { return warehouse + store; }
    bool allow_negative() const noexcept { return type == ProductType::Accessory; }
    bool is_low_stock(int64_t threshold = Rules::LowStockThreshold) const noexcept { return total() <= threshold; }
    std::string type_text() const { return Rules::type_name(type); }
    std::string color_text() const { return color.has_value() ? *color : "未记录"; }
    bool has_alias() const noexcept;
    std::string short_title() const;
    std::string factory_summary() const;
    std::string display() const;
};

struct ProductLastMovement {
    DateOnly date;
    int64_t quantity = 0;
    std::string unit;
};

struct ProductRecentActivity {
    std::optional<ProductLastMovement> last_purchase;
    std::optional<ProductLastMovement> last_sale;
    std::string format_human_text(DateOnly today, std::string_view fallback_unit = "件") const;
};

struct LineInput {
    int64_t product_id = 0;
    int64_t quantity = 0;
    int photo_order = 0;
    std::string original_order;
    std::string marker;
    std::string raw_unit;
    std::string raw_name;
    std::string review_note;
};

struct StockImpact {
    Product product;
    int64_t warehouse_delta = 0;
    int64_t store_delta = 0;
    int64_t warehouse_after() const noexcept { return product.warehouse + warehouse_delta; }
    int64_t store_after() const noexcept { return product.store + store_delta; }
};

struct DocumentLine {
    int64_t product_id = 0;
    std::string name;
    std::string spec;
    std::string unit;
    int64_t quantity = 0;
    int64_t warehouse_delta = 0;
    int64_t store_delta = 0;
    int line_order = 0;
    int photo_order = 0;
    std::string original_order;
    ProductType type = ProductType::Unknown;
    std::optional<std::string> color;
    std::optional<std::string> material_code;
    std::string marker;
    std::string raw_unit;
    std::string raw_name;
    std::string review_note;

    std::string type_text() const { return type == ProductType::Unknown ? "未记录" : Rules::type_name(type); }
    std::string color_text() const { return color.has_value() ? *color : "未记录"; }
};

struct WholesalePartner {
    int64_t id = 0;
    std::string township;
    std::string store_name;
    std::string contact;
    std::string note;
    bool active = true;
    std::string last_used;

    std::string display() const {
        return trim_utf8(store_name).empty() ? township : (township + " · " + store_name);
    }
};

struct WholesaleStoreSummary {
    std::optional<int64_t> partner_id;
    std::string township;
    std::string store_name;
    int64_t document_count = 0;
    int64_t vehicle_count = 0;
    int64_t battery_count = 0;
    int64_t charger_count = 0;
    int64_t accessory_count = 0;
    int64_t total_quantity = 0;
    DateOnly last_date;

    std::string store_display() const {
        return trim_utf8(store_name).empty() ? "未记门店名" : store_name;
    }
};

struct WholesaleTownshipSummary {
    std::string township;
    int64_t document_count = 0;
    int store_count = 0;
    int64_t vehicle_count = 0;
    int64_t battery_count = 0;
    int64_t charger_count = 0;
    int64_t accessory_count = 0;
    int64_t total_quantity = 0;
    DateOnly last_date;
    std::vector<WholesaleStoreSummary> stores;
};

struct DocumentRecord {
    std::string id;
    std::string number;
    DocumentKind kind = DocumentKind::Purchase;
    std::string channel;
    RecordStatus status = RecordStatus::Valid;
    DateOnly business_date;
    std::string occurred_at;
    std::optional<std::string> original_id;
    std::optional<std::string> void_id;
    std::optional<std::string> void_at;
    std::string reason;
    std::vector<DocumentLine> lines;
    std::vector<std::string> attachments;
    std::optional<int64_t> partner_id;
    std::string township_snapshot;
    std::string partner_name_snapshot;

    std::string partner_display() const {
        if (trim_utf8(township_snapshot).empty()) return "";
        if (trim_utf8(partner_name_snapshot).empty()) return township_snapshot;
        return township_snapshot + " · " + partner_name_snapshot;
    }
};

struct ProductFilter {
    std::vector<ProductType> types;
    std::vector<std::string> names;
    std::vector<std::string> specs;
    std::vector<std::string> colors;
    std::string code;
    bool missing_color = false;
};

struct QueryFilter {
    DateOnly start;
    DateOnly end;
    std::optional<DocumentKind> kind;
    std::optional<std::string> channel;
    std::string search;
    StatusFilter status = StatusFilter::Valid;
    bool inventory = false;
    std::optional<ProductFilter> products;
    std::optional<std::string> township;
    std::optional<int64_t> partner_id;
};

template <typename T>
struct PageResult {
    std::vector<T> items;
    int64_t count = 0;
};

struct SummaryRow {
    std::string name;
    std::string spec;
    std::string color;
    ProductType type = ProductType::Unknown;
    std::string unit;
    int64_t warehouse = 0;
    int64_t store = 0;
    int64_t quantity = 0;
    std::string kind;
    std::string channel;

    int64_t total() const noexcept { return warehouse + store; }
    std::string type_text() const { return Rules::type_name(type); }
};

struct GroupFields {
    bool name = true;
    bool spec = true;
    bool color = true;
};

struct MaintenanceResult {
    DateOnly cutoff;
    int deleted_documents = 0;
    int deleted_photos = 0;
};

struct QuickSaleResult {
    std::string document_id;
    Product product;
    std::optional<std::string> warning;
};

struct LedgerRow {
    std::string number;
    std::string occurred_at;
    DocumentKind kind = DocumentKind::Purchase;
    std::string channel;
    RecordStatus status = RecordStatus::Valid;
    std::string void_at;
    std::string reason;
    DocumentLine line;
    std::string township;
    std::string partner_name;
};

struct ProductPhotoCheck {
    ProductPhotoStatus status = ProductPhotoStatus::None;
    std::wstring full_path;
    std::string short_label;
    std::string detail_message;
    int64_t file_length = 0;
    int64_t last_write_utc_ticks = 0;
    bool is_ready() const noexcept { return status == ProductPhotoStatus::Ready && !full_path.empty(); }
};

// Recognition shared types
struct QuantityCandidate {
    std::string header;
    std::string value;
};

struct RecognizedRow {
    std::string original_order;
    std::string raw_name;
    std::string name;
    std::string material_code;
    std::string spec;
    std::string color;
    ProductType type = ProductType::Unknown;
    std::string section_evidence;
    std::string raw_quantity;
    std::string raw_unit;
    std::string marker;
    std::vector<std::string> issues;
    std::string row_id;
    std::string quantity_column;
    std::vector<QuantityCandidate> quantity_candidates;
};

struct RecognitionResult {
    std::vector<RecognizedRow> rows;
    std::optional<int64_t> total_vehicle;
    std::optional<int64_t> total_battery;
    std::optional<int64_t> total_charger;
    std::optional<int64_t> total_accessory;
    std::vector<std::string> warnings;
    bool actual_quantity_column = false;
    int64_t elapsed_ms = 0;
    std::optional<int64_t> input_tokens;
    std::optional<int64_t> output_tokens;
    std::string provider;
    std::string prompt_version;

    std::optional<int64_t> section_total(ProductType t) const noexcept {
        switch (t) {
            case ProductType::Vehicle: return total_vehicle;
            case ProductType::Battery: return total_battery;
            case ProductType::Charger: return total_charger;
            case ProductType::Accessory: return total_accessory;
            default: return std::nullopt;
        }
    }
};

struct CorrectionExample {
    std::string recognized_name;
    std::string recognized_spec;
    std::string recognized_color;
    std::string final_name;
    std::string final_spec;
    std::string final_color;
    std::string final_material_code;
    ProductType final_type = ProductType::Unknown;
};

struct RecognitionFeedbackRow {
    std::string row_id;
    int line_order = 0;
    RecognizedRow original;
    bool human_confirmed = false;
};

struct RecognitionFeedback {
    std::string style;
    std::vector<RecognitionFeedbackRow> rows;
    int version = 1;
};

struct CorrectionMemoryEntry {
    std::string document_id;
    std::string row_id;
    std::string style;
    RecognizedRow original;
    DocumentLine final_line;
    bool human_confirmed = false;
    bool enabled = true;
    std::string recorded_at;

    std::string display() const {
        return original.name + " / " + original.spec + " / " + original.color +
               " → " + final_line.name + " / " + final_line.spec + " / " + final_line.color.value_or("") +
               "；数量 " + std::to_string(final_line.quantity) + "；" +
               (human_confirmed ? "已人工确认" : "识别记录") + "；" +
               (enabled ? "启用" : "停用");
    }
};

struct RecognitionMatch {
    std::vector<Product> candidates;
    std::optional<Product> selected;
    std::string source;
};

struct Preconfig {
    std::string default_provider = "Qwen";
    std::string qwen_endpoint;
    std::string workspace;
    bool supplement_enabled = false;
    std::string qwen_key;
    std::string deepseek_key;

    static Preconfig parse(std::string_view json);
    static std::string template_json();
};

} // namespace lsm
