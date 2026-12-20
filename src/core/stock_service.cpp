#include "core/stock_service.h"
#include "core/formatter.h"
#include "core/json.h"
#include "core/sqlite_util.h"
#include "core/zip_codec.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <map>

namespace lsm {

using sql::Arg;
using sql::DbGuard;
using sql::SqliteError;
using sql::StmtGuard;
using sql::TxGuard;

namespace {

void check_identity(ProductType type, std::string_view name, std::string_view spec,
                    std::string_view color, std::string_view code) {
    (void)Rules::unit(type);
    std::string nt = trim_utf8(name);
    if (nt.empty() || utf8_codepoint_length(name) > 120 ||
        utf8_codepoint_length(spec) > 500 ||
        utf8_codepoint_length(color) > 120 ||
        utf8_codepoint_length(code) > 120) {
        throw BusinessException("名称必填；名称、颜色、编码最多120字，规格最多500字。");
    }
    if ((type == ProductType::Battery || type == ProductType::Charger) && !trim_utf8(color).empty()) {
        throw BusinessException("电池和充电器颜色必须为空；请核对原单是否列错位。");
    }
}

std::string product_search_condition(std::string_view alias) {
    std::string a(alias);
    return "(instr(lower(COALESCE(" + a + ".Alias,'')),lower(?))>0 OR "
           "instr(lower(" + a + ".Name),lower(?))>0 OR "
           "instr(lower(" + a + ".Spec),lower(?))>0 OR "
           "instr(lower(COALESCE(" + a + ".Color,'')),lower(?))>0 OR "
           "instr(lower(COALESCE(" + a + ".MaterialCode,'')),lower(?))>0 OR "
           "instr(lower(COALESCE(" + a + ".Note,'')),lower(?))>0 OR "
           "instr(lower(COALESCE(" + a + ".FitModels,'')),lower(?))>0 OR "
           "instr(lower(COALESCE(" + a + ".Location,'')),lower(?))>0)";
}

void push_search8(std::vector<Arg>& args, const std::string& term) {
    for (int i = 0; i < 8; ++i) args.emplace_back(term);
}

} // namespace

// ---------- Static column helpers ----------

std::string StockService::col_text(sqlite3_stmt* stmt, int col) { return sql::col_str(stmt, col); }
std::optional<std::string> StockService::col_opt_text(sqlite3_stmt* stmt, int col) { return sql::col_opt(stmt, col); }
const char* StockService::col_cstr(sqlite3_stmt* stmt, int col) noexcept {
    const unsigned char* p = sqlite3_column_text(stmt, col);
    return p ? reinterpret_cast<const char*>(p) : "";
}
int StockService::col_bytes(sqlite3_stmt* stmt, int col) noexcept {
    return sqlite3_column_bytes(stmt, col);
}
int64_t StockService::col_int64(sqlite3_stmt* stmt, int col) noexcept {
    return sqlite3_column_int64(stmt, col);
}

// ---------- Lifecycle ----------

StockService::StockService(const std::wstring& data_directory,
                           std::shared_ptr<IClock> clock,
                           std::function<void(const std::string&)> fault_injector)
    : data_dir_(trim_trailing_sep_w(path_full_w(data_directory))),
      clock_(clock ? std::move(clock) : std::make_shared<SystemClock>()),
      fault_injector_(std::move(fault_injector)) {
    ensure_dir_w(data_dir_);
    ensure_dir_w(path_combine_w(data_dir_, L"photos"));
    open_db();
    initialize();
    validate_integrity();
}

StockService::~StockService() {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    close_db();
}

std::wstring StockService::database_path() const {
    return path_combine_w(data_dir_, L"stock.db");
}

std::wstring StockService::recognition_memory_path() const {
    return path_combine_w(data_dir_, L"recognition-memory.db");
}

std::wstring StockService::recognition_cache_path() const {
    return path_combine_w(data_dir_, L"recognition-cache");
}

std::string StockService::memory_notice() const {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    return memory_notice_;
}

sqlite3* StockService::connect_new(const std::wstring& path, bool readonly) const {
    sqlite3* cn = nullptr;
    int rc = SQLITE_OK;
    if (readonly) {
        std::string uri = "file:" + wide_to_utf8(path) + "?mode=ro";
        std::replace(uri.begin(), uri.end(), '\\', '/');
        rc = sqlite3_open_v2(uri.c_str(), &cn, SQLITE_OPEN_READONLY | SQLITE_OPEN_URI, nullptr);
    } else {
        rc = sqlite3_open16(path.c_str(), &cn);
    }
    if (rc != SQLITE_OK) {
        std::string msg = cn ? sqlite3_errmsg(cn) : "无法打开数据库";
        if (cn) sqlite3_close(cn);
        throw BusinessException("打不开数据库：" + msg);
    }
    sqlite3_busy_timeout(cn, 15000);
    if (!readonly) {
        sql::exec_sql(cn, "PRAGMA foreign_keys=ON; PRAGMA synchronous=FULL; PRAGMA cache_size=-4096; PRAGMA mmap_size=268435456; PRAGMA temp_store=MEMORY;");
    }
    return cn;
}

sqlite3* StockService::open_raw_connection_for_bench() const {
    return connect_new(database_path(), false);
}

void StockService::open_db() {
    if (db_) return;
    db_ = connect_new(database_path(), false);
}

void StockService::close_db() {
    ++mutation_epoch_;
    if (db_) {
        sqlite3_close(db_);
        db_ = nullptr;
    }
}

void StockService::initialize() {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    int64_t version = sql::scalar_int(db_, "PRAGMA user_version");
    if (version > 6) {
        throw BusinessException("数据库版本高于本软件版本，请使用较新版本打开。原数据未被更改。");
    }
    if (version == 6) return;
    if (version == 5) { migrate_v6(db_, true); return; }
    if (version == 4) { migrate_v5(db_, true); migrate_v6(db_, false); return; }
    if (version == 3) { migrate_v4(db_, true); migrate_v5(db_, false); migrate_v6(db_, false); return; }
    if (version == 2) { migrate_v3(db_, true); migrate_v4(db_, false); migrate_v5(db_, false); migrate_v6(db_, false); return; }
    if (version == 1) { migrate_v2(db_, true); migrate_v3(db_, false); migrate_v4(db_, false); migrate_v5(db_, false); migrate_v6(db_, false); return; }

    int64_t tables = sql::scalar_int(db_, "SELECT COUNT(*) FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%'");
    if (tables > 0) {
        throw BusinessException("无法识别数据库结构，原数据未被更改。");
    }
    sql::exec_sql(db_, "PRAGMA journal_mode=WAL;");
    {
        TxGuard tx(db_);
        sql::exec_sql(db_, R"SQL(
            CREATE TABLE Product(Id INTEGER PRIMARY KEY AUTOINCREMENT, Name TEXT NOT NULL, Spec TEXT NOT NULL, Unit TEXT NOT NULL,
                NameKey TEXT NOT NULL, SpecKey TEXT NOT NULL, Active INTEGER NOT NULL CHECK(Active IN(0,1)), UNIQUE(NameKey,SpecKey));
            CREATE TABLE StockBalance(ProductId INTEGER PRIMARY KEY REFERENCES Product(Id), Warehouse INTEGER NOT NULL, Store INTEGER NOT NULL,
                CHECK(Warehouse>=0 AND Store>=0 AND Warehouse+Store<=2147483647));
            CREATE TABLE Document(Id TEXT PRIMARY KEY, Number TEXT NOT NULL UNIQUE, Kind TEXT NOT NULL, Channel TEXT NOT NULL, Status TEXT NOT NULL,
                BusinessDate TEXT NOT NULL, OccurredAt TEXT NOT NULL, SubmissionKey TEXT NOT NULL UNIQUE, OriginalId TEXT, VoidId TEXT, VoidAt TEXT, Reason TEXT NOT NULL DEFAULT '');
            CREATE TABLE DocumentLine(Id INTEGER PRIMARY KEY, DocumentId TEXT NOT NULL REFERENCES Document(Id) ON DELETE CASCADE,
                ProductId INTEGER NOT NULL REFERENCES Product(Id), Name TEXT NOT NULL, Spec TEXT NOT NULL, Unit TEXT NOT NULL, Quantity INTEGER NOT NULL,
                WarehouseDelta INTEGER NOT NULL, StoreDelta INTEGER NOT NULL);
            CREATE TABLE Attachment(Id INTEGER PRIMARY KEY, DocumentId TEXT NOT NULL REFERENCES Document(Id) ON DELETE CASCADE, Path TEXT NOT NULL UNIQUE);
            CREATE TABLE CarryForward(ProductId INTEGER PRIMARY KEY REFERENCES Product(Id), Warehouse INTEGER NOT NULL, Store INTEGER NOT NULL);
            CREATE TABLE Metadata(Key TEXT PRIMARY KEY, Value TEXT NOT NULL);
            CREATE INDEX IX_Document_Date ON Document(BusinessDate,OccurredAt);
            CREATE INDEX IX_Line_Product ON DocumentLine(ProductId,DocumentId);
            INSERT INTO Metadata VALUES('Cutoff','0001-01-01');
            PRAGMA user_version=1;
        )SQL");
        tx.commit();
    }
    migrate_v2(db_, false);
    migrate_v3(db_, false);
    migrate_v4(db_, false);
    migrate_v5(db_, false);
    migrate_v6(db_, false);
}

void StockService::migrate_v2(sqlite3* cn, bool protect) {
    if (protect) protection_backup(cn, "before-v2");
    sql::exec_sql(cn, "PRAGMA foreign_keys=OFF;");
    struct FkRestore { sqlite3* c; ~FkRestore() { try { sql::exec_sql(c, "PRAGMA foreign_keys=ON;"); } catch (...) {} } } fk{cn};
    TxGuard tx(cn);
    std::string today = clock_->today().to_iso();
    sql::exec_sql(cn, R"SQL(
        CREATE TABLE ProductV2(Id INTEGER PRIMARY KEY AUTOINCREMENT, Name TEXT NOT NULL, Spec TEXT NOT NULL, Unit TEXT NOT NULL,
          NameKey TEXT NOT NULL, SpecKey TEXT NOT NULL, Active INTEGER NOT NULL CHECK(Active IN(0,1)),
          Type TEXT NOT NULL DEFAULT 'Unknown', Color TEXT, MaterialCode TEXT, Complete INTEGER NOT NULL DEFAULT 0 CHECK(Complete IN(0,1)),
          ColorKey TEXT NOT NULL DEFAULT '', CodeKey TEXT NOT NULL DEFAULT '', LastUsed TEXT NOT NULL);
    )SQL");
    sql::exec_sql(cn, "INSERT INTO ProductV2(Id,Name,Spec,Unit,NameKey,SpecKey,Active,LastUsed) SELECT Id,Name,Spec,Unit,NameKey,SpecKey,Active,? FROM Product;", {Arg{today}});
    sql::exec_sql(cn, R"SQL(
        DROP TABLE Product;
        ALTER TABLE ProductV2 RENAME TO Product;
        CREATE UNIQUE INDEX UX_Product_Identity ON Product(Type,NameKey,SpecKey,ColorKey,CodeKey) WHERE Complete=1;
        CREATE UNIQUE INDEX UX_Product_Legacy ON Product(NameKey,SpecKey) WHERE Complete=0;
        ALTER TABLE DocumentLine ADD COLUMN LineOrder INTEGER NOT NULL DEFAULT 0;
        ALTER TABLE DocumentLine ADD COLUMN PhotoOrder INTEGER NOT NULL DEFAULT 0;
        ALTER TABLE DocumentLine ADD COLUMN OriginalOrder TEXT NOT NULL DEFAULT '';
        ALTER TABLE DocumentLine ADD COLUMN Type TEXT NOT NULL DEFAULT 'Unknown';
        ALTER TABLE DocumentLine ADD COLUMN Color TEXT;
        ALTER TABLE DocumentLine ADD COLUMN MaterialCode TEXT;
        ALTER TABLE DocumentLine ADD COLUMN Marker TEXT NOT NULL DEFAULT '';
        ALTER TABLE DocumentLine ADD COLUMN RawUnit TEXT NOT NULL DEFAULT '';
        ALTER TABLE DocumentLine ADD COLUMN RawName TEXT NOT NULL DEFAULT '';
        ALTER TABLE DocumentLine ADD COLUMN ReviewNote TEXT NOT NULL DEFAULT '';
        ALTER TABLE Attachment ADD COLUMN Metadata TEXT NOT NULL DEFAULT '';
        CREATE TEMP TABLE LegacyLineOrder(Id INTEGER PRIMARY KEY, Number INTEGER NOT NULL);
        INSERT INTO LegacyLineOrder SELECT Id,ROW_NUMBER() OVER(PARTITION BY DocumentId ORDER BY Id) FROM DocumentLine;
        UPDATE DocumentLine SET LineOrder=(SELECT Number FROM LegacyLineOrder x WHERE x.Id=DocumentLine.Id);
        DROP TABLE LegacyLineOrder;
        CREATE UNIQUE INDEX UX_Line_Order ON DocumentLine(DocumentId,LineOrder);
        CREATE INDEX IX_Product_Filter ON Product(Type,Name,Spec,Color,MaterialCode);
        CREATE INDEX IX_Line_Filter ON DocumentLine(Type,Name,Spec,Color,MaterialCode,DocumentId);
        CREATE INDEX IX_Document_Query ON Document(BusinessDate,Kind,Status,OccurredAt,Id);
        INSERT OR REPLACE INTO Metadata VALUES('RetentionYears','5');
        PRAGMA user_version=2;
    )SQL");
    if (fault_injector_) fault_injector_("BeforeMigrationCommit");
    {
        StmtGuard chk(sql::prepare(cn, "PRAGMA foreign_key_check;"));
        if (sqlite3_step(chk) == SQLITE_ROW) throw BusinessException("迁移关联检查失败，已回滚。");
    }
    tx.commit();
}

void StockService::migrate_v3(sqlite3* cn, bool protect) {
    if (protect) protection_backup(cn, "before-v3");
    sql::exec_sql(cn, "PRAGMA foreign_keys=OFF;");
    struct FkRestore { sqlite3* c; ~FkRestore() { try { sql::exec_sql(c, "PRAGMA foreign_keys=ON;"); } catch (...) {} } } fk{cn};
    TxGuard tx(cn);
    sql::exec_sql(cn, R"SQL(
        ALTER TABLE Product ADD COLUMN Note TEXT NOT NULL DEFAULT '';
        ALTER TABLE Product ADD COLUMN PhotoPath TEXT;
        ALTER TABLE Product ADD COLUMN MissingCount INTEGER NOT NULL DEFAULT 0;
        ALTER TABLE Product ADD COLUMN MissingNote TEXT NOT NULL DEFAULT '';
        ALTER TABLE Product ADD COLUMN FitModels TEXT NOT NULL DEFAULT '';
        CREATE TABLE StockBalanceV3(ProductId INTEGER PRIMARY KEY REFERENCES Product(Id), Warehouse INTEGER NOT NULL, Store INTEGER NOT NULL,
          CHECK(Warehouse+Store<=2147483647));
        INSERT INTO StockBalanceV3 SELECT ProductId,Warehouse,Store FROM StockBalance;
        DROP TABLE StockBalance;
        ALTER TABLE StockBalanceV3 RENAME TO StockBalance;
        PRAGMA user_version=3;
    )SQL");
    if (fault_injector_) fault_injector_("BeforeMigrationCommit");
    {
        StmtGuard chk(sql::prepare(cn, "PRAGMA foreign_key_check;"));
        if (sqlite3_step(chk) == SQLITE_ROW) throw BusinessException("迁移关联检查失败，已回滚。");
    }
    tx.commit();
}

void StockService::migrate_v4(sqlite3* cn, bool protect) {
    if (protect) protection_backup(cn, "before-v4");
    sql::exec_sql(cn, "PRAGMA foreign_keys=OFF;");
    struct FkRestore { sqlite3* c; ~FkRestore() { try { sql::exec_sql(c, "PRAGMA foreign_keys=ON;"); } catch (...) {} } } fk{cn};
    TxGuard tx(cn);
    sql::exec_sql(cn, R"SQL(
        ALTER TABLE Product ADD COLUMN Location TEXT NOT NULL DEFAULT '';
        PRAGMA user_version=4;
    )SQL");
    if (fault_injector_) fault_injector_("BeforeMigrationCommit");
    {
        StmtGuard chk(sql::prepare(cn, "PRAGMA foreign_key_check;"));
        if (sqlite3_step(chk) == SQLITE_ROW) throw BusinessException("迁移关联检查失败，已回滚。");
    }
    tx.commit();
}

void StockService::migrate_v5(sqlite3* cn, bool protect) {
    if (protect) protection_backup(cn, "before-v5");
    sql::exec_sql(cn, "PRAGMA foreign_keys=OFF;");
    struct FkRestore { sqlite3* c; ~FkRestore() { try { sql::exec_sql(c, "PRAGMA foreign_keys=ON;"); } catch (...) {} } } fk{cn};
    TxGuard tx(cn);
    sql::exec_sql(cn, R"SQL(
        ALTER TABLE Product ADD COLUMN Alias TEXT NOT NULL DEFAULT '';
        PRAGMA user_version=5;
    )SQL");
    if (fault_injector_) fault_injector_("BeforeMigrationCommit");
    {
        StmtGuard chk(sql::prepare(cn, "PRAGMA foreign_key_check;"));
        if (sqlite3_step(chk) == SQLITE_ROW) throw BusinessException("迁移关联检查失败，已回滚。");
    }
    tx.commit();
}

void StockService::migrate_v6(sqlite3* cn, bool protect) {
    if (protect) protection_backup(cn, "before-v6");
    sql::exec_sql(cn, "PRAGMA foreign_keys=OFF;");
    struct FkRestore { sqlite3* c; ~FkRestore() { try { sql::exec_sql(c, "PRAGMA foreign_keys=ON;"); } catch (...) {} } } fk{cn};
    TxGuard tx(cn);
    sql::exec_sql(cn, R"SQL(
        CREATE TABLE WholesalePartner(
            Id INTEGER PRIMARY KEY AUTOINCREMENT,
            Township TEXT NOT NULL,
            StoreName TEXT NOT NULL DEFAULT '',
            Contact TEXT NOT NULL DEFAULT '',
            Note TEXT NOT NULL DEFAULT '',
            TownshipKey TEXT NOT NULL,
            StoreNameKey TEXT NOT NULL DEFAULT '',
            Active INTEGER NOT NULL DEFAULT 1 CHECK(Active IN(0,1)),
            LastUsed TEXT NOT NULL DEFAULT '',
            UNIQUE(TownshipKey, StoreNameKey)
        );
        CREATE INDEX IX_Partner_Active ON WholesalePartner(Active, LastUsed, Township, StoreName);
        ALTER TABLE Document ADD COLUMN PartnerId INTEGER NULL REFERENCES WholesalePartner(Id);
        ALTER TABLE Document ADD COLUMN TownshipSnapshot TEXT NOT NULL DEFAULT '';
        ALTER TABLE Document ADD COLUMN PartnerNameSnapshot TEXT NOT NULL DEFAULT '';
        CREATE INDEX IX_Document_Wholesale ON Document(Channel, TownshipSnapshot, BusinessDate, Status);
        PRAGMA user_version=6;
    )SQL");
    if (fault_injector_) fault_injector_("BeforeMigrationCommit");
    {
        StmtGuard chk(sql::prepare(cn, "PRAGMA foreign_key_check;"));
        if (sqlite3_step(chk) == SQLITE_ROW) throw BusinessException("迁移关联检查失败，已回滚。");
    }
    tx.commit();
}

void StockService::protection_backup(sqlite3* source, const std::string& label) {
    auto folder = path_combine_w(path_parent_w(data_dir_), L"ProtectionBackups");
    ensure_dir_w(folder);
    auto temp = path_combine_w(folder, utf8_to_wide("temp-" + new_guid_n()));
    ensure_dir_w(temp);
    struct Cleaner { std::wstring p; ~Cleaner() { delete_dir_recursive_w(p); } } cleaner{temp};

    sql::backup_sqlite_db(source, path_combine_w(temp, L"stock.db"));
    int version = static_cast<int>(sql::scalar_int(source, "PRAGMA user_version"));
    const char* photo_sql = version >= 3
        ? "SELECT Path FROM Attachment WHERE Path IS NOT NULL AND Path <> '' UNION SELECT PhotoPath FROM Product WHERE PhotoPath IS NOT NULL AND PhotoPath <> ''"
        : "SELECT Path FROM Attachment WHERE Path IS NOT NULL AND Path <> ''";
    StmtGuard s(sql::prepare(source, photo_sql));
    while (sqlite3_step(s) == SQLITE_ROW) {
        std::string rel = sql::col_str(s, 0);
        auto src_p = managed_path(rel);
        if (!file_exists_w(src_p)) continue;
        auto dst_p = path_combine_w(temp, utf8_to_wide(replace_all(rel, "/", "\\")));
        ensure_dir_w(path_parent_w(dst_p));
        CopyFileW(src_p.c_str(), dst_p.c_str(), FALSE);
    }

    JsonValue files_obj = JsonValue::make_object();
    for (const auto& f : list_files_recursive_w(temp)) {
        auto rel = wide_to_utf8(path_relative_slash_w(temp, f));
        files_obj.set(rel, JsonValue::make_string(sha256_file_hex(f)));
    }
    JsonValue manifest = JsonValue::make_object();
    manifest.set("SchemaVersion", JsonValue::make_int(version));
    manifest.set("Files", std::move(files_obj));
    write_all_text_utf8(path_combine_w(temp, L"manifest.json"), manifest.dump(false));

    auto now = clock_->now();
    char ts[32];
    std::snprintf(ts, sizeof(ts), "%04d%02d%02d-%02d%02d%02d",
        now.date.year, now.date.month, now.date.day, now.hour, now.minute, now.second);
    std::wstring archive = path_combine_w(folder, utf8_to_wide(std::string(ts) + "-" + label + "-" + new_guid_n() + ".stockbackup"));
    zip_directory(temp, archive, true);
}

// ---------- Path & Photo Helpers ----------

std::wstring StockService::managed_path(std::string_view relative) const {
    auto rel_w = utf8_to_wide(relative);
    std::replace(rel_w.begin(), rel_w.end(), L'/', L'\\');
    if (is_path_rooted_w(rel_w)) throw BusinessException("数据文件路径越界。");
    auto full = path_full_w(path_combine_w(data_dir_, rel_w));
    auto prefix = to_lower_invariant(wide_to_utf8(data_dir_ + L"\\"));
    auto full_low = to_lower_invariant(wide_to_utf8(full));
    if (!starts_with(full_low, prefix)) throw BusinessException("数据文件路径越界。");
    return full;
}

std::wstring StockService::attachment_path(std::string_view relative) const {
    std::string norm = replace_all(relative, "\\", "/");
    if (!starts_with(norm, "photos/")) throw BusinessException("货单照片路径无效。");
    return managed_path(relative);
}

ProductPhotoCheck StockService::inspect_photo(const std::optional<std::string>& relative_photo_path) const {
    ProductPhotoCheck res;
    if (!relative_photo_path.has_value() || trim_utf8(*relative_photo_path).empty()) {
        res.status = ProductPhotoStatus::None;
        res.short_label = ProductPhotoInfo::NoneShortLabel;
        res.detail_message = ProductPhotoInfo::NoneDetail;
        return res;
    }
    try {
        res.full_path = attachment_path(*relative_photo_path);
    } catch (const BusinessException&) {
        res.status = ProductPhotoStatus::InvalidPath;
        res.short_label = ProductPhotoInfo::CorruptedShortLabel;
        res.detail_message = ProductPhotoInfo::CorruptedDetail;
        return res;
    }
    int64_t fsize = 0, ticks = 0;
    if (!get_file_info_w(res.full_path, fsize, ticks)) {
        res.status = ProductPhotoStatus::Missing;
        res.short_label = ProductPhotoInfo::MissingShortLabel;
        res.detail_message = ProductPhotoInfo::MissingDetail;
        return res;
    }
    if (fsize < 8) {
        res.status = ProductPhotoStatus::Corrupted;
        res.short_label = ProductPhotoInfo::CorruptedShortLabel;
        res.detail_message = ProductPhotoInfo::CorruptedDetail;
        return res;
    }
    HANDLE h = CreateFileW(res.full_path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        res.status = ProductPhotoStatus::Corrupted;
        res.short_label = ProductPhotoInfo::CorruptedShortLabel;
        res.detail_message = ProductPhotoInfo::CorruptedDetail;
        return res;
    }
    uint8_t header[8]{};
    DWORD got = 0;
    BOOL ok = ReadFile(h, header, 8, &got, nullptr);
    CloseHandle(h);
    if (!ok || got < 8 || !ProductPhotoInfo::looks_like_supported_image(header, got)) {
        res.status = ProductPhotoStatus::Corrupted;
        res.short_label = ProductPhotoInfo::CorruptedShortLabel;
        res.detail_message = ProductPhotoInfo::CorruptedDetail;
        return res;
    }
    res.status = ProductPhotoStatus::Ready;
    res.file_length = fsize;
    res.last_write_utc_ticks = ticks;
    return res;
}

// ---------- Products ----------

Product StockService::product_by_id(sqlite3* cn, int64_t id) const {
    std::string q = std::string("SELECT ") + sql::kProductColumns +
                    " FROM Product p JOIN StockBalance b ON p.Id=b.ProductId WHERE p.Id=?";
    StmtGuard s(sql::prepare(cn, q));
    sql::bind_all(s, {Arg{id}});
    if (sqlite3_step(s) != SQLITE_ROW) throw BusinessException("货品不存在。");
    return sql::read_product(s);
}

Product StockService::get_product(int64_t id) {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    return product_by_id(db_, id);
}

std::vector<Product> StockService::products(std::string_view search, bool include_inactive) {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    std::string term = trim_utf8(search);
    std::string q = std::string("SELECT ") + sql::kProductColumns +
                    " FROM Product p JOIN StockBalance b ON p.Id=b.ProductId WHERE 1=1";
    std::vector<Arg> args;
    if (!include_inactive) q += " AND p.Active=1";
    if (!term.empty()) {
        q += " AND " + product_search_condition("p");
        push_search8(args, term);
    }
    q += " ORDER BY p.Name,p.Spec,p.Id";
    StmtGuard s(sql::prepare(db_, q));
    sql::bind_all(s, args);
    std::vector<Product> out;
    while (sqlite3_step(s) == SQLITE_ROW) out.push_back(sql::read_product(s));
    return out;
}

std::vector<Product> StockService::quick_products(std::string_view search, int limit) {
    if (limit < 1 || limit > 1000) throw BusinessException("显示数量不对。");
    std::lock_guard<std::recursive_mutex> lock(gate_);
    std::string term = trim_utf8(search);
    // Performance optimization: single aggregated LEFT JOIN instead of per-row correlated subquery
    std::string q = std::string("SELECT ") + sql::kProductColumns + R"SQL(
        FROM Product p
        JOIN StockBalance b ON b.ProductId=p.Id
        LEFT JOIN (
            SELECT l.ProductId, SUM(l.Quantity) AS SoldQty
            FROM DocumentLine l JOIN Document d ON d.Id=l.DocumentId
            WHERE d.Kind='Sale' AND d.Status='Valid'
            GROUP BY l.ProductId
        ) s ON s.ProductId=p.Id
        WHERE p.Active=1
    )SQL";
    std::vector<Arg> args;
    if (!term.empty()) {
        q += " AND " + product_search_condition("p");
        push_search8(args, term);
    }
    q += " ORDER BY COALESCE(s.SoldQty,0) DESC, p.LastUsed DESC, p.Name, p.Spec, p.Id LIMIT ?";
    args.emplace_back(static_cast<int64_t>(limit));
    StmtGuard s(sql::prepare(db_, q));
    sql::bind_all(s, args);
    std::vector<Product> out;
    while (sqlite3_step(s) == SQLITE_ROW) out.push_back(sql::read_product(s));
    return out;
}

std::vector<Product> StockService::low_stock(int64_t threshold) {
    auto all = quick_products("", 1000);
    std::vector<Product> out;
    for (auto& p : all) {
        if (p.total() <= threshold) out.push_back(std::move(p));
    }
    return out;
}

std::optional<std::string> StockService::existing_submission(sqlite3* cn, std::string_view key) const {
    if (trim_utf8(key).empty()) throw BusinessException("提交标识为空，无法记账。");
    return sql::scalar_text(cn, "SELECT Id FROM Document WHERE SubmissionKey=?", {Arg{std::string(key)}});
}

int64_t StockService::create_product_legacy(std::string_view name_in, std::string_view spec_in, std::string_view unit_in,
                                            int64_t warehouse, int64_t store, std::string_view submission_key) {
    std::string name = rules_clean(name_in);
    std::string spec = rules_clean(spec_in);
    std::string unit = rules_clean(unit_in);
    if (name.empty() || utf8_codepoint_length(name) > 120 ||
        utf8_codepoint_length(spec) > 120 ||
        unit.empty() || utf8_codepoint_length(unit) > 20) {
        throw BusinessException("名称必填且不超过120字；规格不超过120字；单位必填且不超过20字。");
    }
    Rules::validate_quantity(warehouse, true);
    Rules::validate_quantity(store, true);
    Rules::validate_balance(warehouse, store);
    std::lock_guard<std::recursive_mutex> lock(gate_);
    TxGuard tx(db_);
    if (auto old = existing_submission(db_, submission_key)) {
        return sql::scalar_int(db_, "SELECT ProductId FROM DocumentLine WHERE DocumentId=? LIMIT 1", {Arg{*old}});
    }
    std::string nk = rules_identity(name), sk = rules_identity(spec);
    if (sql::scalar_text(db_, "SELECT Id FROM Product WHERE NameKey=? AND SpecKey=?", {Arg{nk}, Arg{sk}}).has_value()) {
        throw BusinessException("同名同规格货品已存在（可能已停用），请选择或重新启用。");
    }
    std::string today = clock_->today().to_iso();
    sql::exec_sql(db_, "INSERT INTO Product(Name,Spec,Unit,NameKey,SpecKey,Active,LastUsed) VALUES(?,?,?,?,?,1,?)",
        {Arg{name}, Arg{spec}, Arg{unit}, Arg{nk}, Arg{sk}, Arg{today}});
    int64_t id = sqlite3_last_insert_rowid(db_);
    sql::exec_sql(db_, "INSERT INTO StockBalance VALUES(?,0,0)", {Arg{id}});
    sql::exec_sql(db_, "INSERT INTO CarryForward VALUES(?,0,0)", {Arg{id}});
    Product p = product_by_id(db_, id);
    write_document(db_, DocumentKind::Opening, "期初", {{p, warehouse, store}}, submission_key);
    tx.commit();
    return id;
}

int64_t StockService::create_product(ProductType type, std::string_view name_in, std::string_view spec_in,
                                     std::string_view color_in, std::string_view code_in,
                                     int64_t warehouse, int64_t store, std::string_view submission_key) {
    check_identity(type, name_in, spec_in, color_in, code_in);
    Rules::validate_quantity(warehouse, true);
    Rules::validate_quantity(store, true);
    Rules::validate_balance(warehouse, store);
    std::lock_guard<std::recursive_mutex> lock(gate_);
    TxGuard tx(db_);
    if (auto old = existing_submission(db_, submission_key)) {
        return sql::scalar_int(db_, "SELECT ProductId FROM DocumentLine WHERE DocumentId=? LIMIT 1", {Arg{*old}});
    }
    std::string name = trim_utf8(name_in), spec = trim_utf8(spec_in), color = trim_utf8(color_in), code = trim_utf8(code_in);
    try {
        sql::exec_sql(db_,
            "INSERT INTO Product(Name,Spec,Unit,NameKey,SpecKey,Active,Type,Color,MaterialCode,Complete,ColorKey,CodeKey,LastUsed) "
            "VALUES(?,?,?,?,?,1,?,?,?,1,?,?,?)",
            {Arg{name}, Arg{spec}, Arg{Rules::unit(type)}, Arg{rules_exact_identity(name)}, Arg{rules_exact_identity(spec)},
             Arg{to_string(type)}, Arg{color}, Arg{code}, Arg{rules_exact_identity(color)}, Arg{rules_exact_identity(code)},
             Arg{clock_->today().to_iso()}});
    } catch (const SqliteError& ex) {
        if (ex.code == SQLITE_CONSTRAINT) {
            throw BusinessException("相同资料的货品已存在，请选择已有货品；如果已停用，请先在库存首页启用。");
        }
        throw;
    }
    int64_t id = sqlite3_last_insert_rowid(db_);
    sql::exec_sql(db_, "INSERT INTO StockBalance VALUES(?,0,0)", {Arg{id}});
    sql::exec_sql(db_, "INSERT INTO CarryForward VALUES(?,0,0)", {Arg{id}});
    write_document(db_, DocumentKind::Opening, "期初", {{product_by_id(db_, id), warehouse, store}}, submission_key);
    tx.commit();
    return id;
}

int64_t StockService::create_accessory(std::string_view name_in, std::string_view note, std::string_view fit_models,
                                       int64_t warehouse, int64_t store,
                                       const std::wstring* photo_source, std::string_view key_in) {
    std::string name = rules_clean(name_in);
    if (name.empty() || utf8_codepoint_length(name) > 120) {
        throw BusinessException("配件至少写个型号或名字（最多120字）。");
    }
    Rules::validate_quantity(warehouse, true);
    Rules::validate_quantity(store, true);
    Rules::validate_balance(warehouse, store);
    std::string key = trim_utf8(key_in).empty() ? new_guid_n() : std::string(key_in);
    int64_t id = 0;
    {
        std::lock_guard<std::recursive_mutex> lock(gate_);
        TxGuard tx(db_);
        if (auto old = existing_submission(db_, key)) {
            return sql::scalar_int(db_, "SELECT ProductId FROM DocumentLine WHERE DocumentId=? LIMIT 1", {Arg{*old}});
        }
        try {
            sql::exec_sql(db_,
                "INSERT INTO Product(Name,Spec,Unit,NameKey,SpecKey,Active,Type,Color,MaterialCode,Complete,ColorKey,CodeKey,LastUsed,Note,FitModels) "
                "VALUES(?,'','件',?,'',1,'Accessory',NULL,NULL,0,'','',?,?,?)",
                {Arg{name}, Arg{rules_identity(name)}, Arg{clock_->today().to_iso()}, Arg{trim_utf8(note)}, Arg{trim_utf8(fit_models)}});
        } catch (const SqliteError& ex) {
            if (ex.code == SQLITE_CONSTRAINT) {
                throw BusinessException("已经有同型号的配件了，直接搜出来用就行（如果停用了请先启用）。");
            }
            throw;
        }
        id = sqlite3_last_insert_rowid(db_);
        sql::exec_sql(db_, "INSERT INTO StockBalance VALUES(?,0,0)", {Arg{id}});
        sql::exec_sql(db_, "INSERT INTO CarryForward VALUES(?,0,0)", {Arg{id}});
        write_document(db_, DocumentKind::Opening, "期初", {{product_by_id(db_, id), warehouse, store}}, key);
        tx.commit();
    }
    if (photo_source && !photo_source->empty()) {
        set_product_photo(id, *photo_source);
    }
    return id;
}

int64_t StockService::purchase_new_product(ProductType type, std::string_view name, std::string_view spec,
                                           std::string_view color, std::string_view code,
                                           int64_t quantity, std::string_view key) {
    Rules::validate_quantity(quantity, true);
    std::string k(key);
    int64_t id = create_product(type, name, spec, color, code, 0, 0, k + "-create");
    if (quantity > 0) {
        commit(DocumentKind::Purchase, "厂家", {{id, quantity}}, k + "-buy");
    }
    return id;
}

void StockService::complete_product(int64_t id, ProductType type, std::string_view name_in, std::string_view spec_in,
                                    std::string_view color_in, std::string_view code_in, bool active) {
    check_identity(type, name_in, spec_in, color_in, code_in);
    std::lock_guard<std::recursive_mutex> lock(gate_);
    TxGuard tx(db_);
    (void)product_by_id(db_, id);
    std::string name = trim_utf8(name_in), spec = trim_utf8(spec_in), color = trim_utf8(color_in), code = trim_utf8(code_in);
    try {
        sql::exec_sql(db_,
            "UPDATE Product SET Name=?,Spec=?,Unit=?,NameKey=?,SpecKey=?,Type=?,Color=?,MaterialCode=?,"
            "ColorKey=?,CodeKey=?,Complete=1,Active=?,LastUsed=? WHERE Id=?",
            {Arg{name}, Arg{spec}, Arg{Rules::unit(type)}, Arg{rules_exact_identity(name)}, Arg{rules_exact_identity(spec)},
             Arg{to_string(type)}, Arg{color}, Arg{code}, Arg{rules_exact_identity(color)}, Arg{rules_exact_identity(code)},
             Arg{active ? 1LL : 0LL}, Arg{clock_->today().to_iso()}, Arg{id}});
    } catch (const SqliteError& ex) {
        if (ex.code == SQLITE_CONSTRAINT) {
            throw BusinessException("已有货品使用了相同的类型、名称、规格、颜色和编码。请检查资料，库存不会自动合并。");
        }
        throw;
    }
    tx.commit();
}

void StockService::update_product(int64_t id, std::string_view name_in, std::string_view spec_in, bool active) {
    if (trim_utf8(name_in).empty() || utf8_codepoint_length(name_in) > 120 || utf8_codepoint_length(spec_in) > 500) {
        throw BusinessException("名称必填且最多120字；完整规格最多500字。");
    }
    std::lock_guard<std::recursive_mutex> lock(gate_);
    TxGuard tx(db_);
    Product p = product_by_id(db_, id);
    std::string name = p.complete ? rules_exact_identity(name_in) : rules_clean(name_in);
    std::string spec = p.complete ? rules_exact_identity(spec_in) : rules_clean(spec_in);
    bool changed_id = (name != p.name || spec != p.spec);
    if (changed_id && (p.total() != 0 || sql::scalar_int(db_, "SELECT COUNT(*) FROM DocumentLine WHERE ProductId=?", {Arg{id}}) > 0)) {
        throw BusinessException("这个货品已有库存或历史单据。请在库存首页点“编辑”，核实并勾选资料修改说明后保存。");
    }
    if (changed_id && sql::scalar_text(db_, "SELECT Id FROM Product WHERE NameKey=? AND SpecKey=? AND Id<>?",
            {Arg{rules_identity(name)}, Arg{rules_identity(spec)}, Arg{id}}).has_value()) {
        throw BusinessException("同名同规格货品已经存在。");
    }
    sql::exec_sql(db_, "UPDATE Product SET Name=?,Spec=?,NameKey=?,SpecKey=?,Active=? WHERE Id=?",
        {Arg{name}, Arg{spec},
         Arg{p.complete ? rules_exact_identity(name) : rules_identity(name)},
         Arg{p.complete ? rules_exact_identity(spec) : rules_identity(spec)},
         Arg{active ? 1LL : 0LL}, Arg{id}});
    tx.commit();
}

void StockService::update_product_extras(int64_t product_id, std::string_view note, std::string_view fit_models,
                                         const std::string* location, const std::string* alias) {
    std::optional<std::string> clean_loc;
    if (location) {
        clean_loc = trim_utf8(*location);
        if (utf8_codepoint_length(*clean_loc) > 120) {
            throw BusinessException("「放在哪」最多写 120 字，写简短好记的位置就行。");
        }
    }
    std::optional<std::string> clean_alias;
    if (alias) {
        clean_alias = ProductNameFormatter::clean_single_line(*alias);
        if (utf8_codepoint_length(*clean_alias) > ProductNameFormatter::MaxAliasLength) {
            throw BusinessException("「俗名」最多写 80 字，写简短好记的叫法就行。");
        }
    }
    std::lock_guard<std::recursive_mutex> lock(gate_);
    (void)product_by_id(db_, product_id);
    if (clean_loc && clean_alias) {
        sql::exec_sql(db_, "UPDATE Product SET Note=?,FitModels=?,Location=?,Alias=? WHERE Id=?",
            {Arg{trim_utf8(note)}, Arg{trim_utf8(fit_models)}, Arg{*clean_loc}, Arg{*clean_alias}, Arg{product_id}});
    } else if (clean_loc) {
        sql::exec_sql(db_, "UPDATE Product SET Note=?,FitModels=?,Location=? WHERE Id=?",
            {Arg{trim_utf8(note)}, Arg{trim_utf8(fit_models)}, Arg{*clean_loc}, Arg{product_id}});
    } else if (clean_alias) {
        sql::exec_sql(db_, "UPDATE Product SET Note=?,FitModels=?,Alias=? WHERE Id=?",
            {Arg{trim_utf8(note)}, Arg{trim_utf8(fit_models)}, Arg{*clean_alias}, Arg{product_id}});
    } else {
        sql::exec_sql(db_, "UPDATE Product SET Note=?,FitModels=? WHERE Id=?",
            {Arg{trim_utf8(note)}, Arg{trim_utf8(fit_models)}, Arg{product_id}});
    }
}

void StockService::update_product_alias(int64_t product_id, std::string_view alias) {
    std::string clean_alias = ProductNameFormatter::clean_single_line(alias);
    if (utf8_codepoint_length(clean_alias) > ProductNameFormatter::MaxAliasLength) {
        throw BusinessException("「俗名」最多写 80 字，写简短好记的叫法就行。");
    }
    std::lock_guard<std::recursive_mutex> lock(gate_);
    (void)product_by_id(db_, product_id);
    sql::exec_sql(db_, "UPDATE Product SET Alias=? WHERE Id=?", {Arg{clean_alias}, Arg{product_id}});
}

void StockService::remember_fit_model(int64_t product_id, std::string_view model) {
    std::string m = trim_utf8(model);
    if (m.empty()) return;
    Product p = get_product(product_id);
    auto models = split_utf8(p.fit_models, "、", true, true);
    if (std::find(models.begin(), models.end(), m) == models.end()) {
        models.push_back(std::move(m));
        update_product_extras(product_id, p.note, join_utf8(models, "、"));
    }
}

void StockService::set_missing_mark(int64_t product_id, int64_t missing_count, std::string_view note) {
    if (missing_count < 0) throw BusinessException("缺件数量不能是负数。");
    std::lock_guard<std::recursive_mutex> lock(gate_);
    (void)product_by_id(db_, product_id);
    sql::exec_sql(db_, "UPDATE Product SET MissingCount=?,MissingNote=? WHERE Id=?",
        {Arg{missing_count}, Arg{trim_utf8(note)}, Arg{product_id}});
}

void StockService::set_product_photo(int64_t product_id, const std::wstring& source_path) {
    if (!file_exists_w(source_path)) throw BusinessException("找不到选中的照片文件，请重新选一张。");
    auto ext_w = path_extension_lower_w(source_path);
    if (ext_w != L".jpg" && ext_w != L".jpeg" && ext_w != L".png") {
        throw BusinessException("照片只支持JPG和PNG。");
    }
    std::lock_guard<std::recursive_mutex> lock(gate_);
    (void)product_by_id(db_, product_id);
    std::string rel = "photos/product-" + std::to_string(product_id) + "-" + new_guid_n() + wide_to_utf8(ext_w);
    auto target = managed_path(rel);
    ensure_dir_w(path_parent_w(target));
    if (!CopyFileW(source_path.c_str(), target.c_str(), FALSE)) {
        throw BusinessException("复制照片文件失败，请重新选一张。");
    }
    try {
        sql::exec_sql(db_, "UPDATE Product SET PhotoPath=? WHERE Id=?", {Arg{rel}, Arg{product_id}});
    } catch (...) {
        DeleteFileW(target.c_str());
        throw;
    }
}

ProductRecentActivity StockService::get_product_recent_activity(int64_t product_id) {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    auto query_last = [&](DocumentKind kind) -> std::optional<ProductLastMovement> {
        StmtGuard s(sql::prepare(db_, R"SQL(
            SELECT d.BusinessDate, COALESCE(SUM(l.Quantity), 0), MAX(l.Unit)
            FROM Document d
            JOIN DocumentLine l ON l.DocumentId = d.Id
            WHERE l.ProductId = ? AND d.Kind = ? AND d.Status = 'Valid'
            GROUP BY d.Id, d.BusinessDate, d.OccurredAt
            ORDER BY julianday(d.OccurredAt) DESC, d.Id DESC
            LIMIT 1
        )SQL"));
        sql::bind_all(s, {Arg{product_id}, Arg{to_string(kind)}});
        if (sqlite3_step(s) != SQLITE_ROW) return std::nullopt;
        ProductLastMovement m;
        m.date = DateOnly::parse_or_min(sql::col_str(s, 0));
        m.quantity = sqlite3_column_int64(s, 1);
        m.unit = sql::col_str(s, 2);
        return m;
    };
    return {query_last(DocumentKind::Purchase), query_last(DocumentKind::Sale)};
}

std::vector<std::string> StockService::product_terms(std::string_view field, std::string_view search, int limit) {
    if (field != "Name" && field != "Spec" && field != "Color") throw BusinessException("字段无效。");
    if (limit < 1 || limit > 100) throw BusinessException("数量范围无效。");
    std::lock_guard<std::recursive_mutex> lock(gate_);
    std::string col(field);
    std::string q = "SELECT Value FROM ("
                    "  SELECT DISTINCT TRIM(" + col + ") AS Value FROM Product WHERE " + col + " IS NOT NULL AND TRIM(" + col + ")<>''"
                    ") WHERE (?='' OR instr(lower(Value),lower(?))>0) "
                    "ORDER BY CASE WHEN lower(Value)=lower(?) THEN 0 WHEN instr(lower(Value),lower(?))=1 THEN 1 ELSE 2 END, Value COLLATE NOCASE, Value LIMIT ?";
    std::string s = trim_utf8(search);
    StmtGuard st(sql::prepare(db_, q));
    sql::bind_all(st, {Arg{s}, Arg{s}, Arg{s}, Arg{s}, Arg{static_cast<int64_t>(limit)}});
    std::vector<std::string> out;
    while (sqlite3_step(st) == SQLITE_ROW) out.push_back(sql::col_str(st, 0));
    return out;
}

// ---------- Documents & Stock Mutations ----------

DateOnly StockService::cutoff() {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    auto v = sql::scalar_text(db_, "SELECT Value FROM Metadata WHERE Key='Cutoff'");
    return DateOnly::parse_or_min(v.value_or("0001-01-01"));
}

DocumentRecord StockService::get_document_impl(sqlite3* cn, std::string_view id) const {
    DocumentRecord doc;
    {
        StmtGuard s(sql::prepare(cn,
            "SELECT Id,Number,Kind,Channel,Status,BusinessDate,OccurredAt,OriginalId,VoidId,VoidAt,Reason,PartnerId,TownshipSnapshot,PartnerNameSnapshot "
            "FROM Document WHERE Id=?"));
        sql::bind_all(s, {Arg{std::string(id)}});
        if (sqlite3_step(s) != SQLITE_ROW) throw BusinessException("单据不存在或已过保留期。");
        doc.id = sql::col_str(s, 0);
        doc.number = sql::col_str(s, 1);
        parse_document_kind(sql::col_str(s, 2), doc.kind);
        doc.channel = sql::col_str(s, 3);
        doc.status = parse_record_status(sql::col_str(s, 4));
        doc.business_date = DateOnly::parse_or_min(sql::col_str(s, 5));
        doc.occurred_at = sql::col_str(s, 6);
        doc.original_id = sql::col_opt(s, 7);
        doc.void_id = sql::col_opt(s, 8);
        doc.void_at = sql::col_opt(s, 9);
        doc.reason = sql::col_str(s, 10);
        if (sqlite3_column_type(s, 11) != SQLITE_NULL) doc.partner_id = sqlite3_column_int64(s, 11);
        doc.township_snapshot = sql::col_str(s, 12);
        doc.partner_name_snapshot = sql::col_str(s, 13);
    }
    {
        std::string lq = std::string("SELECT ") + sql::kLineColumns + " FROM DocumentLine l WHERE l.DocumentId=? ORDER BY l.LineOrder";
        StmtGuard s(sql::prepare(cn, lq));
        sql::bind_all(s, {Arg{doc.id}});
        while (sqlite3_step(s) == SQLITE_ROW) doc.lines.push_back(sql::read_line(s));
    }
    {
        StmtGuard s(sql::prepare(cn, "SELECT Path FROM Attachment WHERE DocumentId=? ORDER BY Id"));
        sql::bind_all(s, {Arg{doc.id}});
        while (sqlite3_step(s) == SQLITE_ROW) doc.attachments.push_back(sql::col_str(s, 0));
    }
    return doc;
}

DocumentRecord StockService::get_document(std::string_view id) {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    return get_document_impl(db_, id);
}

std::vector<StockImpact> StockService::build_impacts(sqlite3* cn, DocumentKind kind, const std::vector<LineInput>& lines) const {
    if (kind != DocumentKind::Purchase && kind != DocumentKind::Sale) throw BusinessException("业务类型无效。");
    if (lines.empty()) throw BusinessException("请至少添加一种货品。");
    std::map<int64_t, int64_t> totals;
    for (const auto& l : lines) {
        Rules::validate_quantity(l.quantity, kind == DocumentKind::Purchase);
        totals[l.product_id] += l.quantity;
    }
    std::vector<StockImpact> results;
    for (const auto& [pid, qty] : totals) {
        Rules::validate_quantity(qty, kind == DocumentKind::Purchase);
        Product p = product_by_id(cn, pid);
        if (!p.active) throw BusinessException(p.display() + " 已停用，请先启用。");
        if (kind == DocumentKind::Sale && qty > p.warehouse && !p.allow_negative()) {
            throw BusinessException(p.display() + "：需要" + std::to_string(qty) + "，仓库可用" + std::to_string(p.warehouse) + "。请先调整分布。");
        }
        StockImpact impact{p, kind == DocumentKind::Purchase ? qty : -qty, 0};
        Rules::validate_balance_for(p.type, impact.warehouse_after(), impact.store_after());
        results.push_back(std::move(impact));
    }
    return results;
}

std::vector<StockImpact> StockService::preview(DocumentKind kind, const std::vector<LineInput>& lines) {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    return build_impacts(db_, kind, lines);
}

std::string StockService::write_document(sqlite3* cn, DocumentKind kind, std::string_view channel,
                                         const std::vector<StockImpact>& impacts, std::string_view key,
                                         const std::string* original_id, std::string_view reason,
                                         const std::vector<LineInput>* inputs,
                                         const std::vector<DocumentLine>* reverse,
                                         std::optional<int64_t> partner_id,
                                         std::string_view township_snapshot,
                                         std::string_view partner_name_snapshot) {
    std::string id = new_guid_n();
    auto now = clock_->now();
    std::string id_upper = to_upper_invariant(id.substr(0, 8));
    std::string number = now.to_doc_number_prefix() + "-" + id_upper;
    DateOnly bdate = now.date;
    DateOnly cut = DateOnly::parse_or_min(sql::scalar_text(cn, "SELECT Value FROM Metadata WHERE Key='Cutoff'").value_or("0001-01-01"));
    if (bdate < cut) throw BusinessException("本机日期早于已清理的记录范围，请修正系统日期后再记账。");

    sql::exec_sql(cn,
        "INSERT INTO Document(Id,Number,Kind,Channel,Status,BusinessDate,OccurredAt,SubmissionKey,OriginalId,Reason,PartnerId,TownshipSnapshot,PartnerNameSnapshot) "
        "VALUES(?,?,?,?,'Valid',?,?,?,?,?,?,?,?)",
        {Arg{id}, Arg{number}, Arg{to_string(kind)}, Arg{std::string(channel)}, Arg{bdate.to_iso()},
         Arg{now.to_iso_o()}, Arg{std::string(key)},
         original_id ? Arg{*original_id} : Arg{std::monostate{}},
         Arg{std::string(reason)},
         partner_id ? Arg{*partner_id} : Arg{std::monostate{}},
         Arg{std::string(township_snapshot)}, Arg{std::string(partner_name_snapshot)}});

    std::vector<DocumentLine> detail;
    if (reverse) {
        for (const auto& l : *reverse) {
            DocumentLine c = l;
            c.warehouse_delta = -l.warehouse_delta;
            c.store_delta = -l.store_delta;
            detail.push_back(std::move(c));
        }
    } else if (inputs) {
        for (size_t i = 0; i < inputs->size(); ++i) {
            const auto& inp = (*inputs)[i];
            auto it = std::find_if(impacts.begin(), impacts.end(), [&](const auto& imp) { return imp.product.id == inp.product_id; });
            const auto& p = it->product;
            DocumentLine l;
            l.product_id = p.id;
            l.name = p.name;
            l.spec = p.spec;
            l.unit = p.unit;
            l.quantity = inp.quantity;
            l.warehouse_delta = (kind == DocumentKind::Purchase) ? inp.quantity : -inp.quantity;
            l.store_delta = 0;
            l.line_order = static_cast<int>(i + 1);
            l.photo_order = inp.photo_order;
            l.original_order = inp.original_order;
            l.type = p.type;
            l.color = p.color;
            l.material_code = p.material_code;
            l.marker = inp.marker;
            l.raw_unit = inp.raw_unit;
            l.raw_name = inp.raw_name;
            l.review_note = inp.review_note;
            detail.push_back(std::move(l));
        }
    } else {
        for (size_t i = 0; i < impacts.size(); ++i) {
            const auto& imp = impacts[i];
            DocumentLine l;
            l.product_id = imp.product.id;
            l.name = imp.product.name;
            l.spec = imp.product.spec;
            l.unit = imp.product.unit;
            if (kind == DocumentKind::Opening) l.quantity = imp.warehouse_delta + imp.store_delta;
            else if (kind == DocumentKind::Adjust) l.quantity = std::abs(imp.warehouse_delta) + std::abs(imp.store_delta);
            else l.quantity = std::abs(imp.warehouse_delta);
            l.warehouse_delta = imp.warehouse_delta;
            l.store_delta = imp.store_delta;
            l.line_order = static_cast<int>(i + 1);
            l.type = imp.product.type;
            l.color = imp.product.color;
            l.material_code = imp.product.material_code;
            detail.push_back(std::move(l));
        }
    }

    StmtGuard ins(sql::prepare(cn,
        "INSERT INTO DocumentLine(DocumentId,ProductId,Name,Spec,Unit,Quantity,WarehouseDelta,StoreDelta,LineOrder,PhotoOrder,OriginalOrder,Type,Color,MaterialCode,Marker,RawUnit,RawName,ReviewNote) "
        "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)"));
    for (const auto& l : detail) {
        sqlite3_reset(ins);
        sqlite3_clear_bindings(ins);
        sql::bind_all(ins, {
            Arg{id}, Arg{l.product_id}, Arg{l.name}, Arg{l.spec}, Arg{l.unit},
            Arg{l.quantity}, Arg{l.warehouse_delta}, Arg{l.store_delta},
            Arg{static_cast<int64_t>(l.line_order)}, Arg{static_cast<int64_t>(l.photo_order)},
            Arg{l.original_order}, Arg{to_string(l.type)},
            l.color ? Arg{*l.color} : Arg{std::monostate{}},
            l.material_code ? Arg{*l.material_code} : Arg{std::monostate{}},
            Arg{l.marker}, Arg{l.raw_unit}, Arg{l.raw_name}, Arg{l.review_note}
        });
        if (sqlite3_step(ins) != SQLITE_DONE) throw SqliteError(sqlite3_errcode(cn), sqlite3_errmsg(cn));
    }

    std::string today = clock_->today().to_iso();
    for (const auto& imp : impacts) {
        Rules::validate_balance_for(imp.product.type, imp.warehouse_after(), imp.store_after());
        sql::exec_sql(cn, "UPDATE StockBalance SET Warehouse=?,Store=? WHERE ProductId=?",
            {Arg{imp.warehouse_after()}, Arg{imp.store_after()}, Arg{imp.product.id}});
        sql::exec_sql(cn, "UPDATE Product SET LastUsed=? WHERE Id=?", {Arg{today}, Arg{imp.product.id}});
        if (fault_injector_) fault_injector_("AfterBalance");
    }
    return id;
}

std::string StockService::commit(DocumentKind kind, std::string_view channel, const std::vector<LineInput>& lines,
                                 std::string_view submission_key,
                                 const std::vector<std::wstring>& photos,
                                 const std::map<std::wstring, std::string>& photo_metadata,
                                 std::optional<int64_t> partner_id,
                                 std::string_view reason_in) {
    if ((kind == DocumentKind::Purchase && channel != "厂家") ||
        (kind == DocumentKind::Sale && channel != "零售" && channel != "批发")) {
        throw BusinessException("请选择有效渠道。");
    }
    std::string reason = trim_utf8(reason_in);
    if (utf8_codepoint_length(reason) > 500) throw BusinessException("备注最多写 500 字。");
    if (partner_id.has_value() && (kind != DocumentKind::Sale || channel != "批发")) {
        throw BusinessException("只有批发单才能关联乡镇门店。");
    }

    std::string committed_id;
    {
        std::lock_guard<std::recursive_mutex> lock(gate_);
        TxGuard tx(db_);
        if (auto existing = existing_submission(db_, submission_key)) {
            tx.rollback();
            remember_committed_document(*existing);
            return *existing;
        }
        std::string township_snap, partner_name_snap;
        if (partner_id.has_value()) {
            auto partner = partner_by_id(db_, *partner_id);
            if (!partner.active) throw BusinessException("「" + partner.display() + "」已停用，请先启用或改选其他乡镇门店。");
            township_snap = partner.township;
            partner_name_snap = partner.store_name;
        }
        auto impacts = build_impacts(db_, kind, lines);
        committed_id = write_document(db_, kind, channel, impacts, submission_key, nullptr, reason, &lines, nullptr,
            partner_id, township_snap, partner_name_snap);
        if (partner_id.has_value()) {
            sql::exec_sql(db_, "UPDATE WholesalePartner SET LastUsed=? WHERE Id=?",
                {Arg{clock_->today().to_iso()}, Arg{*partner_id}});
        }

        std::vector<std::wstring> copied;
        std::vector<std::wstring> unique_photos;
        for (const auto& p : photos) {
            if (std::find(unique_photos.begin(), unique_photos.end(), p) == unique_photos.end()) {
                unique_photos.push_back(p);
            }
        }
        try {
            for (const auto& path : unique_photos) {
                auto ext = path_extension_lower_w(path);
                if (ext != L".jpg" && ext != L".jpeg" && ext != L".png") {
                    throw BusinessException("附件只支持JPG和PNG图片。");
                }
                std::string rel = "photos/" + new_guid_n() + wide_to_utf8(ext);
                auto target = managed_path(rel);
                ensure_dir_w(path_parent_w(target));
                if (!CopyFileW(path.c_str(), target.c_str(), FALSE)) {
                    throw BusinessException("保存货单照片失败，请检查磁盘空间。");
                }
                copied.push_back(target);
                std::string meta;
                auto it = photo_metadata.find(path);
                if (it != photo_metadata.end()) meta = it->second;
                sql::exec_sql(db_, "INSERT INTO Attachment(DocumentId,Path,Metadata) VALUES(?,?,?)",
                    {Arg{committed_id}, Arg{rel}, Arg{meta}});
            }
            if (fault_injector_) fault_injector_("BeforeCommit");
            tx.commit();
        } catch (...) {
            for (const auto& c : copied) DeleteFileW(c.c_str());
            throw;
        }
    }
    remember_committed_document(committed_id);
    return committed_id;
}

QuickSaleResult StockService::sell_one(int64_t product_id, std::string_view key, std::string_view channel) {
    Product before = get_product(product_id);
    std::string id = commit(DocumentKind::Sale, channel, {{product_id, 1}}, key);
    Product after = get_product(product_id);
    std::optional<std::string> warning;
    if (after.warehouse < 0) {
        warning = "提醒：" + before.display() + " 仓库已经卖到 " + std::to_string(after.warehouse) + " 了，记得补录进货或盘点。";
    } else if (after.is_low_stock()) {
        warning = "提醒：" + before.display() + " 只剩 " + std::to_string(after.total()) + " 了，记得补货。";
    }
    return {std::move(id), std::move(after), std::move(warning)};
}

std::string StockService::undo_document(std::string_view document_id, std::string_view key) {
    return void_document(document_id, "点错了，撤销", key);
}

StockImpact StockService::preview_transfer(int64_t product_id, int64_t quantity, bool warehouse_to_store) {
    Rules::validate_quantity(quantity);
    std::lock_guard<std::recursive_mutex> lock(gate_);
    Product p = product_by_id(db_, product_id);
    if (!p.active) throw BusinessException("货品已停用，请先启用。");
    StockImpact imp{p, warehouse_to_store ? -quantity : quantity, warehouse_to_store ? quantity : -quantity};
    Rules::validate_balance_for(p.type, imp.warehouse_after(), imp.store_after());
    return imp;
}

std::string StockService::transfer(int64_t product_id, int64_t quantity, bool warehouse_to_store, std::string_view key) {
    Rules::validate_quantity(quantity);
    std::lock_guard<std::recursive_mutex> lock(gate_);
    TxGuard tx(db_);
    if (auto old = existing_submission(db_, key)) return *old;
    Product p = product_by_id(db_, product_id);
    if (!p.active) throw BusinessException("货品已停用，请先启用。");
    StockImpact imp{p, warehouse_to_store ? -quantity : quantity, warehouse_to_store ? quantity : -quantity};
    Rules::validate_balance_for(p.type, imp.warehouse_after(), imp.store_after());
    std::string id = write_document(db_, DocumentKind::Transfer, warehouse_to_store ? "仓库→店面" : "店面→仓库", {imp}, key);
    tx.commit();
    return id;
}

std::vector<StockImpact> StockService::void_impacts(sqlite3* cn, const DocumentRecord& doc) const {
    if ((doc.kind != DocumentKind::Purchase && doc.kind != DocumentKind::Sale) || doc.status == RecordStatus::Voided) {
        throw BusinessException("该单据不能作废或已经作废。");
    }
    std::map<int64_t, std::pair<int64_t, int64_t>> deltas;
    for (const auto& l : doc.lines) {
        deltas[l.product_id].first -= l.warehouse_delta;
        deltas[l.product_id].second -= l.store_delta;
    }
    std::vector<StockImpact> result;
    for (const auto& [pid, dw_ds] : deltas) {
        Product p = product_by_id(cn, pid);
        StockImpact imp{p, dw_ds.first, dw_ds.second};
        Rules::validate_balance_for(p.type, imp.warehouse_after(), imp.store_after());
        result.push_back(std::move(imp));
    }
    return result;
}

std::vector<StockImpact> StockService::preview_void(std::string_view id) {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    return void_impacts(db_, get_document_impl(db_, id));
}

std::string StockService::void_document(std::string_view id, std::string_view reason_in, std::string_view key) {
    std::string reason = trim_utf8(reason_in);
    if (reason.empty() || utf8_codepoint_length(reason) > 500) throw BusinessException("请填写作废原因（1到500字）。");
    std::lock_guard<std::recursive_mutex> lock(gate_);
    TxGuard tx(db_);
    if (auto old = existing_submission(db_, key)) return *old;
    DocumentRecord doc = get_document_impl(db_, id);
    auto impacts = void_impacts(db_, doc);
    std::string orig_id(id);
    std::string reversal = write_document(db_, DocumentKind::Void, doc.channel, impacts, key, &orig_id, reason,
        nullptr, &doc.lines, doc.partner_id, doc.township_snapshot, doc.partner_name_snapshot);
    sql::exec_sql(db_, "UPDATE Document SET Status='Voided',VoidId=?,VoidAt=?,Reason=? WHERE Id=?",
        {Arg{reversal}, Arg{clock_->now().to_iso_o()}, Arg{reason}, Arg{orig_id}});
    if (fault_injector_) fault_injector_("BeforeCommit");
    tx.commit();
    return reversal;
}

std::string StockService::adjust_stock(int64_t product_id, int64_t warehouse_actual, int64_t store_actual,
                                       std::string_view reason_in, std::string_view key) {
    std::string reason = trim_utf8(reason_in);
    if (reason.empty() || utf8_codepoint_length(reason) > 500) {
        throw BusinessException("请写一句盘点原因，比如“数过了”或“拆件用了”。");
    }
    Rules::validate_quantity(warehouse_actual, true);
    Rules::validate_quantity(store_actual, true);
    std::lock_guard<std::recursive_mutex> lock(gate_);
    TxGuard tx(db_);
    if (auto old = existing_submission(db_, key)) return *old;
    Product p = product_by_id(db_, product_id);
    StockImpact imp{p, warehouse_actual - p.warehouse, store_actual - p.store};
    Rules::validate_balance_for(p.type, warehouse_actual, store_actual);
    std::string id = write_document(db_, DocumentKind::Adjust, "盘点", {imp}, key, nullptr, reason);
    tx.commit();
    return id;
}

// ---------- Wholesale Partners ----------

WholesalePartner StockService::partner_by_id(sqlite3* cn, int64_t id) const {
    StmtGuard s(sql::prepare(cn, "SELECT Id,Township,StoreName,Contact,Note,Active,LastUsed FROM WholesalePartner WHERE Id=?"));
    sql::bind_all(s, {Arg{id}});
    if (sqlite3_step(s) != SQLITE_ROW) throw BusinessException("找不到这个乡镇门店，可能还没建档。");
    return {
        sqlite3_column_int64(s, 0), sql::col_str(s, 1), sql::col_str(s, 2),
        sql::col_str(s, 3), sql::col_str(s, 4), sqlite3_column_int64(s, 5) != 0, sql::col_str(s, 6)
    };
}

WholesalePartner StockService::get_partner(int64_t id) {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    return partner_by_id(db_, id);
}

std::vector<WholesalePartner> StockService::list_partners(std::string_view search, bool include_inactive) {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    std::string s = trim_utf8(search);
    std::string q = "SELECT Id,Township,StoreName,Contact,Note,Active,LastUsed FROM WholesalePartner WHERE 1=1";
    std::vector<Arg> args;
    if (!include_inactive) q += " AND Active=1";
    if (!s.empty()) {
        q += " AND (instr(lower(Township),lower(?))>0 OR instr(lower(StoreName),lower(?))>0 OR "
             "instr(lower(Contact),lower(?))>0 OR instr(lower(Note),lower(?))>0)";
        for (int i = 0; i < 4; ++i) args.emplace_back(s);
    }
    q += " ORDER BY Active DESC, LastUsed DESC, Township, StoreName, Id";
    StmtGuard st(sql::prepare(db_, q));
    sql::bind_all(st, args);
    std::vector<WholesalePartner> out;
    while (sqlite3_step(st) == SQLITE_ROW) {
        out.push_back({
            sqlite3_column_int64(st, 0), sql::col_str(st, 1), sql::col_str(st, 2),
            sql::col_str(st, 3), sql::col_str(st, 4), sqlite3_column_int64(st, 5) != 0, sql::col_str(st, 6)
        });
    }
    return out;
}

std::vector<std::string> StockService::list_townships(bool include_inactive) {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    std::vector<std::string> out;
    auto add = [&](std::string val) {
        if (!val.empty() && std::find(out.begin(), out.end(), val) == out.end()) out.push_back(std::move(val));
    };
    {
        std::string q = include_inactive
            ? "SELECT DISTINCT Township FROM WholesalePartner WHERE Township<>''"
            : "SELECT DISTINCT Township FROM WholesalePartner WHERE Active=1 AND Township<>''";
        StmtGuard st(sql::prepare(db_, q));
        while (sqlite3_step(st) == SQLITE_ROW) add(sql::col_str(st, 0));
    }
    {
        StmtGuard st(sql::prepare(db_, "SELECT DISTINCT TownshipSnapshot FROM Document WHERE Channel='批发' AND TownshipSnapshot<>''"));
        while (sqlite3_step(st) == SQLITE_ROW) add(sql::col_str(st, 0));
    }
    std::sort(out.begin(), out.end());
    return out;
}

namespace {
void validate_partner_fields(std::string& township, std::string& store_name, std::string& contact, std::string& note) {
    township = rules_clean(township);
    store_name = rules_clean(store_name);
    contact = rules_clean(contact);
    note = trim_utf8(note);
    if (township.empty() || utf8_codepoint_length(township) > 60)
        throw BusinessException("请填写乡镇名称（1到60字），比如“王集镇”。");
    if (utf8_codepoint_length(store_name) > 80) throw BusinessException("门店/老板称呼最多 80 字。");
    if (utf8_codepoint_length(contact) > 60) throw BusinessException("联系方式最多 60 字。");
    if (utf8_codepoint_length(note) > 200) throw BusinessException("备注最多 200 字。");
}
} // namespace

int64_t StockService::create_partner(std::string_view t_in, std::string_view s_in, std::string_view c_in, std::string_view n_in) {
    std::string t(t_in), s(s_in), c(c_in), n(n_in);
    validate_partner_fields(t, s, c, n);
    std::lock_guard<std::recursive_mutex> lock(gate_);
    try {
        sql::exec_sql(db_,
            "INSERT INTO WholesalePartner(Township,StoreName,Contact,Note,TownshipKey,StoreNameKey,Active,LastUsed) "
            "VALUES(?,?,?,?,?,?,1,'')",
            {Arg{t}, Arg{s}, Arg{c}, Arg{n}, Arg{rules_identity(t)}, Arg{rules_identity(s)}});
        return sqlite3_last_insert_rowid(db_);
    } catch (const SqliteError& ex) {
        if (ex.code == SQLITE_CONSTRAINT) {
            throw BusinessException("「" + (s.empty() ? t : (t + " · " + s)) + "」已经在档案里了，直接选它就行（如果停用了请去管理页启用）。");
        }
        throw;
    }
}

void StockService::update_partner(int64_t id, std::string_view t_in, std::string_view s_in,
                                  std::string_view c_in, std::string_view n_in, bool active) {
    std::string t(t_in), s(s_in), c(c_in), n(n_in);
    validate_partner_fields(t, s, c, n);
    std::lock_guard<std::recursive_mutex> lock(gate_);
    (void)partner_by_id(db_, id);
    try {
        sql::exec_sql(db_,
            "UPDATE WholesalePartner SET Township=?,StoreName=?,Contact=?,Note=?,TownshipKey=?,StoreNameKey=?,Active=? WHERE Id=?",
            {Arg{t}, Arg{s}, Arg{c}, Arg{n}, Arg{rules_identity(t)}, Arg{rules_identity(s)}, Arg{active ? 1LL : 0LL}, Arg{id}});
    } catch (const SqliteError& ex) {
        if (ex.code == SQLITE_CONSTRAINT) {
            throw BusinessException("已经有同乡镇、同门店名的档案了，请换个名字再保存。");
        }
        throw;
    }
}

} // namespace lsm
