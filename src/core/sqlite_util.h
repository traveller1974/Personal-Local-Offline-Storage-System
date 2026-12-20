#pragma once

#include "core/types.h"
#include "core/utf8_util.h"
#include <winsqlite/winsqlite3.h>

#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace lsm::sql {

using Arg = std::variant<std::monostate, int64_t, std::string>;

struct StmtGuard {
    sqlite3_stmt* s = nullptr;
    explicit StmtGuard(sqlite3_stmt* stmt = nullptr) : s(stmt) {}
    ~StmtGuard() { if (s) sqlite3_finalize(s); }
    StmtGuard(const StmtGuard&) = delete;
    StmtGuard& operator=(const StmtGuard&) = delete;
    StmtGuard(StmtGuard&& o) noexcept : s(o.s) { o.s = nullptr; }
    StmtGuard& operator=(StmtGuard&& o) noexcept {
        if (this != &o) { if (s) sqlite3_finalize(s); s = o.s; o.s = nullptr; }
        return *this;
    }
    operator sqlite3_stmt*() const noexcept { return s; }
};

struct DbGuard {
    sqlite3* db = nullptr;
    explicit DbGuard(sqlite3* d = nullptr) : db(d) {}
    ~DbGuard() { if (db) sqlite3_close(db); }
    DbGuard(const DbGuard&) = delete;
    DbGuard& operator=(const DbGuard&) = delete;
    operator sqlite3*() const noexcept { return db; }
};

class SqliteError : public std::runtime_error {
public:
    int code = 0;
    SqliteError(int c, const std::string& msg) : std::runtime_error(msg), code(c) {}
};

inline void bind_one(sqlite3_stmt* stmt, int idx, const Arg& arg) {
    if (std::holds_alternative<std::monostate>(arg)) {
        sqlite3_bind_null(stmt, idx);
    } else if (std::holds_alternative<int64_t>(arg)) {
        sqlite3_bind_int64(stmt, idx, std::get<int64_t>(arg));
    } else {
        const auto& str = std::get<std::string>(arg);
        sqlite3_bind_text(stmt, idx, str.c_str(), static_cast<int>(str.size()), SQLITE_TRANSIENT);
    }
}

inline sqlite3_stmt* prepare(sqlite3* db, std::string_view sql_str) {
    sqlite3_stmt* stmt = nullptr;
    int rc = sqlite3_prepare_v2(db, sql_str.data(), static_cast<int>(sql_str.size()), &stmt, nullptr);
    if (rc != SQLITE_OK) {
        throw SqliteError(rc, sqlite3_errmsg(db));
    }
    return stmt;
}

inline void bind_all(sqlite3_stmt* stmt, const std::vector<Arg>& args) {
    for (size_t i = 0; i < args.size(); ++i) {
        bind_one(stmt, static_cast<int>(i + 1), args[i]);
    }
}

inline int exec_sql(sqlite3* db, std::string_view sql_str, const std::vector<Arg>& args = {}) {
    if (args.empty()) {
        std::string tmp(sql_str);
        char* err = nullptr;
        int rc = sqlite3_exec(db, tmp.c_str(), nullptr, nullptr, &err);
        if (rc != SQLITE_OK) {
            std::string msg = err ? err : sqlite3_errmsg(db);
            if (err) sqlite3_free(err);
            throw SqliteError(rc, msg);
        }
        return sqlite3_changes(db);
    }
    StmtGuard s(prepare(db, sql_str));
    bind_all(s, args);
    int rc = sqlite3_step(s);
    if (rc != SQLITE_DONE && rc != SQLITE_ROW) {
        throw SqliteError(rc, sqlite3_errmsg(db));
    }
    return sqlite3_changes(db);
}

inline int64_t scalar_int(sqlite3* db, std::string_view sql_str, const std::vector<Arg>& args = {}, int64_t def = 0) {
    StmtGuard s(prepare(db, sql_str));
    bind_all(s, args);
    if (sqlite3_step(s) == SQLITE_ROW && sqlite3_column_type(s, 0) != SQLITE_NULL) {
        return sqlite3_column_int64(s, 0);
    }
    return def;
}

inline std::optional<std::string> scalar_text(sqlite3* db, std::string_view sql_str, const std::vector<Arg>& args = {}) {
    StmtGuard s(prepare(db, sql_str));
    bind_all(s, args);
    if (sqlite3_step(s) == SQLITE_ROW && sqlite3_column_type(s, 0) != SQLITE_NULL) {
        const char* p = reinterpret_cast<const char*>(sqlite3_column_text(s, 0));
        int n = sqlite3_column_bytes(s, 0);
        return std::string(p ? p : "", static_cast<size_t>(n));
    }
    return std::nullopt;
}

inline std::string col_str(sqlite3_stmt* s, int col) {
    if (sqlite3_column_type(s, col) == SQLITE_NULL) return {};
    const char* p = reinterpret_cast<const char*>(sqlite3_column_text(s, col));
    int n = sqlite3_column_bytes(s, col);
    return p ? std::string(p, static_cast<size_t>(n)) : std::string{};
}

inline std::optional<std::string> col_opt(sqlite3_stmt* s, int col) {
    if (sqlite3_column_type(s, col) == SQLITE_NULL) return std::nullopt;
    const char* p = reinterpret_cast<const char*>(sqlite3_column_text(s, col));
    int n = sqlite3_column_bytes(s, col);
    return p ? std::optional<std::string>(std::string(p, static_cast<size_t>(n))) : std::nullopt;
}

struct TxGuard {
    sqlite3* db = nullptr;
    bool active = false;
    explicit TxGuard(sqlite3* d, bool immediate = true) : db(d) {
        exec_sql(db, immediate ? "BEGIN IMMEDIATE;" : "BEGIN DEFERRED;");
        active = true;
    }
    ~TxGuard() {
        if (active && db) {
            try { exec_sql(db, "ROLLBACK;"); } catch (...) {}
        }
    }
    void commit() {
        if (active) {
            exec_sql(db, "COMMIT;");
            active = false;
        }
    }
    void rollback() {
        if (active) {
            exec_sql(db, "ROLLBACK;");
            active = false;
        }
    }
};

inline void backup_sqlite_db(sqlite3* source, const std::wstring& dest_path) {
    sqlite3* target = nullptr;
    int rc = sqlite3_open16(dest_path.c_str(), &target);
    if (rc != SQLITE_OK) {
        std::string msg = target ? sqlite3_errmsg(target) : "无法创建备份数据库";
        if (target) sqlite3_close(target);
        throw SqliteError(rc, msg);
    }
    DbGuard tg(target);
    sqlite3_backup* bk = sqlite3_backup_init(target, "main", source, "main");
    if (!bk) {
        throw SqliteError(sqlite3_errcode(target), sqlite3_errmsg(target));
    }
    int brc = sqlite3_backup_step(bk, -1);
    int frc = sqlite3_backup_finish(bk);
    if (brc != SQLITE_DONE || frc != SQLITE_OK) {
        throw SqliteError(frc != SQLITE_OK ? frc : brc, sqlite3_errmsg(target));
    }
}

inline constexpr const char* kProductColumns =
    "p.Id,p.Name,p.Spec,p.Unit,p.Active,b.Warehouse,b.Store,p.Type,p.Color,p.MaterialCode,"
    "p.Complete,p.Note,p.PhotoPath,p.MissingCount,p.MissingNote,p.FitModels,p.Location,p.Alias";

inline Product read_product(sqlite3_stmt* r) {
    Product p;
    p.id = sqlite3_column_int64(r, 0);
    p.name = col_str(r, 1);
    p.spec = col_str(r, 2);
    p.unit = col_str(r, 3);
    p.active = sqlite3_column_int64(r, 4) != 0;
    p.warehouse = sqlite3_column_int64(r, 5);
    p.store = sqlite3_column_int64(r, 6);
    parse_product_type(col_str(r, 7), p.type);
    p.color = col_opt(r, 8);
    p.material_code = col_opt(r, 9);
    p.complete = sqlite3_column_int64(r, 10) != 0;
    p.note = col_str(r, 11);
    p.photo_path = col_opt(r, 12);
    p.missing_count = sqlite3_column_int64(r, 13);
    p.missing_note = col_str(r, 14);
    p.fit_models = col_str(r, 15);
    p.location = col_str(r, 16);
    p.alias = col_str(r, 17);
    return p;
}

inline constexpr const char* kLineColumns =
    "l.ProductId,l.Name,l.Spec,l.Unit,l.Quantity,l.WarehouseDelta,l.StoreDelta,"
    "l.LineOrder,l.PhotoOrder,l.OriginalOrder,l.Type,l.Color,l.MaterialCode,"
    "l.Marker,l.RawUnit,l.RawName,l.ReviewNote";

inline DocumentLine read_line(sqlite3_stmt* r) {
    DocumentLine l;
    l.product_id = sqlite3_column_int64(r, 0);
    l.name = col_str(r, 1);
    l.spec = col_str(r, 2);
    l.unit = col_str(r, 3);
    l.quantity = sqlite3_column_int64(r, 4);
    l.warehouse_delta = sqlite3_column_int64(r, 5);
    l.store_delta = sqlite3_column_int64(r, 6);
    l.line_order = static_cast<int>(sqlite3_column_int64(r, 7));
    l.photo_order = static_cast<int>(sqlite3_column_int64(r, 8));
    l.original_order = col_str(r, 9);
    parse_product_type(col_str(r, 10), l.type);
    l.color = col_opt(r, 11);
    l.material_code = col_opt(r, 12);
    l.marker = col_str(r, 13);
    l.raw_unit = col_str(r, 14);
    l.raw_name = col_str(r, 15);
    l.review_note = col_str(r, 16);
    return l;
}

} // namespace lsm::sql
