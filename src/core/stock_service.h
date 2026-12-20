#pragma once

#include "core/types.h"
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <variant>
#include <vector>

struct sqlite3;
struct sqlite3_stmt;

namespace lsm {

class StockService {
public:
    static constexpr const char* UnknownTownshipLabel = "未写乡镇";
    static constexpr const char* SampleNote = "示例数据，练手用，可一键清空";

    explicit StockService(const std::wstring& data_directory,
                          std::shared_ptr<IClock> clock = nullptr,
                          std::function<void(const std::string&)> fault_injector = nullptr);
    ~StockService();

    StockService(const StockService&) = delete;
    StockService& operator=(const StockService&) = delete;

    const std::wstring& data_directory() const noexcept { return data_dir_; }
    std::wstring database_path() const;
    std::wstring recognition_memory_path() const;
    std::wstring recognition_cache_path() const;
    std::string memory_notice() const;
    void set_fault_injector(std::function<void(const std::string&)> fn) { fault_injector_ = std::move(fn); }

    // Integrity & Maintenance
    void validate_integrity();
    MaintenanceResult maintain();
    void log_diagnostic_note(const std::string& message);
    void backup(const std::wstring& destination);
    void restore(const std::wstring& archive);
    std::optional<std::wstring> auto_backup_if_due(int keep = 14);
    void export_diagnostic_package(const std::wstring& destination,
                                   const std::vector<std::pair<std::string, std::string>>& settings_summary);

    // Paths & Photos
    std::wstring managed_path(std::string_view relative) const;
    std::wstring attachment_path(std::string_view relative) const;
    ProductPhotoCheck inspect_photo(const std::optional<std::string>& relative_photo_path) const;

    // Products
    std::vector<Product> products(std::string_view search = "", bool include_inactive = false);
    PageResult<Product> product_page(const std::optional<ProductFilter>& filter = std::nullopt,
                                     std::string_view search = "", bool include_inactive = false,
                                     int page = 0, int size = 100);
    std::vector<Product> quick_products(std::string_view search = "", int limit = 100);
    std::vector<Product> low_stock(int64_t threshold = Rules::LowStockThreshold);
    Product get_product(int64_t id);
    int64_t create_product_legacy(std::string_view name, std::string_view spec, std::string_view unit,
                                  int64_t warehouse, int64_t store, std::string_view submission_key);
    int64_t create_product(ProductType type, std::string_view name, std::string_view spec,
                           std::string_view color, std::string_view code,
                           int64_t warehouse, int64_t store, std::string_view submission_key);
    int64_t create_accessory(std::string_view name, std::string_view note = "", std::string_view fit_models = "",
                             int64_t warehouse = 0, int64_t store = 0,
                             const std::wstring* photo_source = nullptr, std::string_view key = "");
    int64_t purchase_new_product(ProductType type, std::string_view name, std::string_view spec,
                                 std::string_view color, std::string_view code,
                                 int64_t quantity, std::string_view key);
    void complete_product(int64_t id, ProductType type, std::string_view name, std::string_view spec,
                          std::string_view color, std::string_view code, bool active);
    void update_product(int64_t id, std::string_view name, std::string_view spec, bool active);
    void update_product_extras(int64_t product_id, std::string_view note, std::string_view fit_models,
                               const std::string* location = nullptr, const std::string* alias = nullptr);
    void update_product_alias(int64_t product_id, std::string_view alias);
    void remember_fit_model(int64_t product_id, std::string_view model);
    void set_missing_mark(int64_t product_id, int64_t missing_count, std::string_view note);
    void set_product_photo(int64_t product_id, const std::wstring& source_path);
    ProductRecentActivity get_product_recent_activity(int64_t product_id);
    std::vector<std::string> product_terms(std::string_view field, std::string_view search = "", int limit = 50);

    // Documents & Stock Mutations
    DateOnly cutoff();
    DocumentRecord get_document(std::string_view id);
    std::vector<StockImpact> preview(DocumentKind kind, const std::vector<LineInput>& lines);
    std::string commit(DocumentKind kind, std::string_view channel, const std::vector<LineInput>& lines,
                       std::string_view submission_key,
                       const std::vector<std::wstring>& photos = {},
                       const std::map<std::wstring, std::string>& photo_metadata = {},
                       std::optional<int64_t> partner_id = std::nullopt,
                       std::string_view reason = "");
    QuickSaleResult sell_one(int64_t product_id, std::string_view key, std::string_view channel = "零售");
    std::string undo_document(std::string_view document_id, std::string_view key);
    StockImpact preview_transfer(int64_t product_id, int64_t quantity, bool warehouse_to_store);
    std::string transfer(int64_t product_id, int64_t quantity, bool warehouse_to_store, std::string_view key);
    std::vector<StockImpact> preview_void(std::string_view id);
    std::string void_document(std::string_view id, std::string_view reason, std::string_view key);
    std::string adjust_stock(int64_t product_id, int64_t warehouse_actual, int64_t store_actual,
                             std::string_view reason, std::string_view key);

    // Queries & Summaries
    PageResult<DocumentRecord> query_page(const QueryFilter& filter, int page = 0, int size = 100);
    std::vector<DocumentRecord> query(const QueryFilter& filter);
    std::vector<SummaryRow> summarize(const GroupFields& fields,
                                      const std::optional<ProductFilter>& products = std::nullopt,
                                      std::string_view search = "",
                                      const std::optional<QueryFilter>& ledger = std::nullopt,
                                      std::atomic<bool>* cancel_flag = nullptr);

    // Zero-copy streaming callbacks for ExcelExporter (avoids allocating structs for 200k rows)
    // Callback receives raw UTF-8 sqlite3_stmt* positioned on each row.
    void stream_ledger_rows(const QueryFilter& filter,
                            const std::function<void(sqlite3_stmt*)>& cb,
                            std::atomic<bool>* cancel_flag = nullptr);
    void stream_inventory_rows(const std::optional<ProductFilter>& filter,
                               std::string_view search,
                               const std::function<void(sqlite3_stmt*)>& cb,
                               std::atomic<bool>* cancel_flag = nullptr);

    // Wholesale Partners
    WholesalePartner get_partner(int64_t id);
    std::vector<WholesalePartner> list_partners(std::string_view search = "", bool include_inactive = false);
    std::vector<std::string> list_townships(bool include_inactive = false);
    int64_t create_partner(std::string_view township, std::string_view store_name = "",
                           std::string_view contact = "", std::string_view note = "");
    void update_partner(int64_t id, std::string_view township, std::string_view store_name,
                        std::string_view contact, std::string_view note, bool active);
    std::vector<WholesaleTownshipSummary> summarize_wholesale_by_township(
        DateOnly start, DateOnly end, std::string_view search = "",
        const std::optional<ProductFilter>& products = std::nullopt,
        const std::optional<std::string>& township = std::nullopt);
    std::vector<WholesalePartner> list_dormant_partners(DateOnly start, DateOnly end);

    // Sample Data
    int seed_sample_data();
    int clear_sample_data();

    // Recognition Memory & Matching
    bool learning_enabled();
    void set_learning_enabled(bool enabled);
    void set_correction_enabled(std::string_view doc_id, std::string_view row_id, bool enabled);
    void rebuild_recognition_memory();
    std::vector<CorrectionMemoryEntry> correction_memory();
    void export_correction_memory(const std::wstring& destination);
    std::vector<CorrectionExample> relevant_correction_examples(
        const std::vector<std::string>& terms, const std::string* style = nullptr);
    std::vector<Product> match_recognition_products(
        ProductType type, std::string_view name, std::string_view spec,
        std::string_view color, std::string_view code, bool complete_identity = true);
    RecognitionMatch match_recognition(const RecognizedRow& row, std::string_view style,
                                       std::atomic<bool>* cancel_flag = nullptr);
    static std::string invoice_style(const RecognitionResult& result);

    // Raw DB handle helper for internal benchmark setup only
    sqlite3* open_raw_connection_for_bench() const;

    // Public helpers used across translation units
    static std::string col_text(sqlite3_stmt* stmt, int col);
    static std::optional<std::string> col_opt_text(sqlite3_stmt* stmt, int col);
    static const char* col_cstr(sqlite3_stmt* stmt, int col) noexcept;
    static int col_bytes(sqlite3_stmt* stmt, int col) noexcept;
    static int64_t col_int64(sqlite3_stmt* stmt, int col) noexcept;

private:
    std::wstring data_dir_;
    std::shared_ptr<IClock> clock_;
    std::function<void(const std::string&)> fault_injector_;
    mutable std::recursive_mutex gate_;
    sqlite3* db_ = nullptr;
    std::string memory_notice_;

    void open_db();
    void close_db();
    sqlite3* connect_new(const std::wstring& path, bool readonly = false) const;
    void initialize();
    void migrate_v2(sqlite3* cn, bool protect);
    void migrate_v3(sqlite3* cn, bool protect);
    void migrate_v4(sqlite3* cn, bool protect);
    void migrate_v5(sqlite3* cn, bool protect);
    void migrate_v6(sqlite3* cn, bool protect);
    void protection_backup(sqlite3* source, const std::string& label);

    int cleanup_photos(sqlite3* cn);
    void log_maintenance(const std::string& message);

    Product product_by_id(sqlite3* cn, int64_t id) const;
    WholesalePartner partner_by_id(sqlite3* cn, int64_t id) const;
    DocumentRecord get_document_impl(sqlite3* cn, std::string_view id) const;
    std::optional<std::string> existing_submission(sqlite3* cn, std::string_view key) const;
    std::vector<StockImpact> build_impacts(sqlite3* cn, DocumentKind kind, const std::vector<LineInput>& lines) const;
    std::vector<StockImpact> void_impacts(sqlite3* cn, const DocumentRecord& doc) const;
    std::string write_document(sqlite3* cn, DocumentKind kind, std::string_view channel,
                               const std::vector<StockImpact>& impacts, std::string_view key,
                               const std::string* original_id = nullptr, std::string_view reason = "",
                               const std::vector<LineInput>* inputs = nullptr,
                               const std::vector<DocumentLine>* reverse = nullptr,
                               std::optional<int64_t> partner_id = std::nullopt,
                               std::string_view township_snapshot = "",
                               std::string_view partner_name_snapshot = "");

    // Recognition memory internals
    sqlite3* open_memory_db() const;
    void remember_committed_document(std::string_view doc_id);
    std::vector<CorrectionMemoryEntry> valid_corrections(sqlite3* stock_cn);
    void backup_recognition_memory(const std::wstring& dest_path);

    // SQL query builder helpers (shared by queries.cpp & excel_exporter.cpp)
    struct BuiltWhere {
        std::string doc_sql;
        std::string line_sql;
        std::vector<std::variant<int64_t, std::string>> args;
        bool has_product_filter = false;
        bool has_search = false;
    };
    static BuiltWhere build_query_where(const QueryFilter& f);

    // Lazy columnar in-memory index for large ledgers (>= 1000 lines); zero schema changes
    struct LedgerIndex;
    static void destroy_ledger_index(LedgerIndex* p) noexcept;
    mutable std::unique_ptr<LedgerIndex, void(*)(LedgerIndex*)> ledger_index_{nullptr, &destroy_ledger_index};
    mutable uint64_t mutation_epoch_ = 0;
    LedgerIndex* ensure_ledger_index() const;
};

} // namespace lsm
