#include "core/stock_service.h"
#include "core/json.h"
#include "core/sqlite_util.h"
#include "core/zip_codec.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <map>
#include <set>

namespace lsm {

using sql::Arg;
using sql::DbGuard;
using sql::SqliteError;
using sql::StmtGuard;
using sql::TxGuard;

void StockService::validate_integrity() {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    if (sql::scalar_text(db_, "PRAGMA integrity_check;").value_or("") != "ok") {
        throw BusinessException("数据库完整性检查失败，请从备份恢复。原数据未被改写。");
    }
    {
        StmtGuard s(sql::prepare(db_, "PRAGMA foreign_key_check;"));
        if (sqlite3_step(s) == SQLITE_ROW) {
            throw BusinessException("数据库关联检查失败，请从备份恢复。");
        }
    }
    if (sql::scalar_int(db_,
        "SELECT COUNT(*) FROM Product p LEFT JOIN StockBalance b ON p.Id=b.ProductId "
        "LEFT JOIN CarryForward c ON p.Id=c.ProductId WHERE b.ProductId IS NULL OR c.ProductId IS NULL") != 0) {
        throw BusinessException("货品缺少余额或结转记录，请从备份恢复。");
    }

    StmtGuard chk(sql::prepare(db_, R"SQL(
        SELECT p.Id,p.Type,b.Warehouse,b.Store,
            COALESCE(c.Warehouse,0)+COALESCE(SUM(l.WarehouseDelta),0),
            COALESCE(c.Store,0)+COALESCE(SUM(l.StoreDelta),0)
        FROM Product p JOIN StockBalance b ON p.Id=b.ProductId
        LEFT JOIN CarryForward c ON p.Id=c.ProductId LEFT JOIN DocumentLine l ON p.Id=l.ProductId
        GROUP BY p.Id,p.Type,b.Warehouse,b.Store,c.Warehouse,c.Store
    )SQL"));
    while (sqlite3_step(chk) == SQLITE_ROW) {
        ProductType pt = ProductType::Unknown;
        parse_product_type(sql::col_str(chk, 1), pt);
        int64_t w = sqlite3_column_int64(chk, 2);
        int64_t s = sqlite3_column_int64(chk, 3);
        int64_t calc_w = sqlite3_column_int64(chk, 4);
        int64_t calc_s = sqlite3_column_int64(chk, 5);
        if (w > Rules::MaxQuantity || s > Rules::MaxQuantity || w + s > Rules::MaxQuantity) {
            throw BusinessException("库存合计超过允许上限，操作未记账。");
        }
        if (pt != ProductType::Accessory && (w < 0 || s < 0)) {
            throw BusinessException("仓库或店面库存不足，操作未记账。请先调整库存分布或核对单据。");
        }
        if (w != calc_w || s != calc_s) {
            throw BusinessException("库存余额与流水不一致，请从备份恢复。禁止继续记账。");
        }
    }
}

MaintenanceResult StockService::maintain() {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    validate_integrity();
    DateOnly cut = clock_->today().add_years(-3);
    DateOnly prev = DateOnly::parse_or_min(sql::scalar_text(db_, "SELECT Value FROM Metadata WHERE Key='Cutoff'").value_or("0001-01-01"));
    if (cut < prev) cut = prev;
    if (sql::scalar_text(db_, "SELECT Value FROM Metadata WHERE Key='RetentionYears'").value_or("") != "3") {
        protection_backup(db_, "before-three-year-retention");
    }

    int deleted = 0;
    {
        TxGuard tx(db_);
        std::string cut_iso = cut.to_iso();
        std::vector<std::tuple<int64_t, int64_t, int64_t>> sums;
        {
            StmtGuard s(sql::prepare(db_,
                "SELECT l.ProductId,SUM(l.WarehouseDelta),SUM(l.StoreDelta) FROM DocumentLine l "
                "JOIN Document d ON d.Id=l.DocumentId WHERE d.BusinessDate<? GROUP BY l.ProductId"));
            sql::bind_all(s, {Arg{cut_iso}});
            while (sqlite3_step(s) == SQLITE_ROW) {
                sums.emplace_back(sqlite3_column_int64(s, 0), sqlite3_column_int64(s, 1), sqlite3_column_int64(s, 2));
            }
        }
        for (const auto& [pid, dw, ds] : sums) {
            sql::exec_sql(db_, "UPDATE CarryForward SET Warehouse=Warehouse+?,Store=Store+? WHERE ProductId=?",
                {Arg{dw}, Arg{ds}, Arg{pid}});
        }
        deleted = sql::exec_sql(db_, "DELETE FROM Document WHERE BusinessDate<?", {Arg{cut_iso}});
        sql::exec_sql(db_, "UPDATE Metadata SET Value=? WHERE Key='Cutoff'", {Arg{cut_iso}});
        if (fault_injector_) fault_injector_("BeforeMaintenanceCommit");

        int64_t mismatch = sql::scalar_int(db_, R"SQL(
            SELECT COUNT(*) FROM StockBalance b JOIN CarryForward c ON c.ProductId=b.ProductId
            WHERE b.Warehouse<>c.Warehouse+COALESCE((SELECT SUM(WarehouseDelta) FROM DocumentLine WHERE ProductId=b.ProductId),0)
               OR b.Store<>c.Store+COALESCE((SELECT SUM(StoreDelta) FROM DocumentLine WHERE ProductId=b.ProductId),0)
        )SQL");
        if (mismatch != 0) throw BusinessException("结转校验失败，清理已回滚。");

        sql::exec_sql(db_, "UPDATE Metadata SET Value='3' WHERE Key='RetentionYears'");
        sql::exec_sql(db_,
            "DELETE FROM CarryForward WHERE ProductId IN ("
            "SELECT p.Id FROM Product p JOIN StockBalance b ON b.ProductId=p.Id "
            "WHERE b.Warehouse=0 AND b.Store=0 AND p.LastUsed<? AND NOT EXISTS(SELECT 1 FROM DocumentLine l WHERE l.ProductId=p.Id))",
            {Arg{cut_iso}});
        sql::exec_sql(db_, "DELETE FROM StockBalance WHERE ProductId NOT IN (SELECT ProductId FROM CarryForward)");
        sql::exec_sql(db_, "DELETE FROM Product WHERE Id NOT IN (SELECT ProductId FROM StockBalance)");
        tx.commit();
    }
    int deleted_photos = cleanup_photos(db_);
    return {cut, deleted, deleted_photos};
}

int StockService::cleanup_photos(sqlite3* cn) {
    std::set<std::string> used;
    StmtGuard s(sql::prepare(cn, "SELECT Path FROM Attachment UNION SELECT PhotoPath FROM Product WHERE PhotoPath IS NOT NULL"));
    while (sqlite3_step(s) == SQLITE_ROW) {
        std::string rel = sql::col_str(s, 0);
        if (!rel.empty()) {
            try { used.insert(to_lower_invariant(wide_to_utf8(managed_path(rel)))); } catch (...) {}
        }
    }
    int count = 0;
    auto photo_dir = path_combine_w(data_dir_, L"photos");
    for (const auto& file : list_files_w(photo_dir, L"*")) {
        auto low = to_lower_invariant(wide_to_utf8(file));
        if (used.count(low)) continue;
        if (DeleteFileW(file.c_str())) {
            ++count;
        } else {
            log_maintenance("图片清理将在下次重试：" + wide_to_utf8(path_filename_w(file)));
        }
    }
    sql::exec_sql(cn, "PRAGMA wal_checkpoint(TRUNCATE);");
    return count;
}

void StockService::log_diagnostic_note(const std::string& message) {
    log_maintenance(message);
}

void StockService::log_maintenance(const std::string& message) {
    try {
        auto p = path_combine_w(data_dir_, L"maintenance.log");
        HANDLE h = CreateFileW(p.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return;
        std::string line = clock_->now().to_iso_o() + " " + message + "\r\n";
        DWORD w = 0;
        WriteFile(h, line.data(), static_cast<DWORD>(line.size()), &w, nullptr);
        CloseHandle(h);
    } catch (...) {}
}

void StockService::backup(const std::wstring& destination_in) {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    validate_integrity();
    auto dest = path_full_w(destination_in);
    auto data_prefix = to_lower_invariant(wide_to_utf8(data_dir_ + L"\\"));
    if (starts_with(to_lower_invariant(wide_to_utf8(dest)), data_prefix)) {
        throw BusinessException("备份请保存在应用数据目录之外。");
    }
    ensure_dir_w(path_parent_w(dest));

    auto temp = path_combine_w(path_combine_w(path_parent_w(data_dir_), L"Temp"), utf8_to_wide("backup-" + new_guid_n()));
    ensure_dir_w(temp);
    auto pending = dest + L"." + utf8_to_wide(new_guid_n()) + L".tmp";
    struct Cleaner {
        std::wstring t, p;
        ~Cleaner() { delete_dir_recursive_w(t); if (file_exists_w(p)) DeleteFileW(p.c_str()); }
    } cleaner{temp, pending};

    sql::backup_sqlite_db(db_, path_combine_w(temp, L"stock.db"));
    {
        StmtGuard s(sql::prepare(db_, "SELECT Path FROM Attachment UNION SELECT PhotoPath FROM Product WHERE PhotoPath IS NOT NULL"));
        while (sqlite3_step(s) == SQLITE_ROW) {
            std::string rel = sql::col_str(s, 0);
            auto src_p = managed_path(rel);
            auto dst_p = path_combine_w(temp, utf8_to_wide(replace_all(rel, "/", "\\")));
            ensure_dir_w(path_parent_w(dst_p));
            if (!CopyFileW(src_p.c_str(), dst_p.c_str(), FALSE)) {
                throw BusinessException("备份复制照片失败：" + rel);
            }
        }
    }
    backup_recognition_memory(path_combine_w(temp, L"recognition-memory.db"));

    JsonValue files_obj = JsonValue::make_object();
    for (const auto& f : list_files_recursive_w(temp)) {
        auto rel = wide_to_utf8(path_relative_slash_w(temp, f));
        files_obj.set(rel, JsonValue::make_string(sha256_file_hex(f)));
    }
    JsonValue manifest = JsonValue::make_object();
    manifest.set("SchemaVersion", JsonValue::make_int(6));
    manifest.set("Files", std::move(files_obj));
    write_all_text_utf8(path_combine_w(temp, L"manifest.json"), manifest.dump(false));

    zip_directory(temp, pending, true);
    if (!MoveFileExW(pending.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        throw BusinessException("保存备份文件失败。");
    }
}

void StockService::restore(const std::wstring& archive) {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    auto parent = path_parent_w(data_dir_);
    auto staging = path_combine_w(parent, utf8_to_wide("restore-" + new_guid_n()));
    auto rollback = path_combine_w(parent, utf8_to_wide("rollback-" + new_guid_n()));
    ensure_dir_w(staging);
    bool swapped = false;
    struct StagingClean { std::wstring s; ~StagingClean() { if (dir_exists_w(s)) delete_dir_recursive_w(s); } } sc{staging};

    try {
        {
            ZipReader zr(archive);
            zr.extract_all_safe(staging);
        }
        auto db_file = path_combine_w(staging, L"stock.db");
        auto mf_file = path_combine_w(staging, L"manifest.json");
        if (!file_exists_w(db_file) || !file_exists_w(mf_file)) {
            throw BusinessException("备份缺少数据库或清单。");
        }
        JsonValue manifest;
        try {
            manifest = JsonValue::parse(read_all_text_utf8(mf_file));
        } catch (...) {
            throw BusinessException("备份清单无效。");
        }
        int64_t schema_ver = manifest.get_int("SchemaVersion", -1);
        if (schema_ver < 1 || schema_ver > 6) throw BusinessException("备份版本不兼容。");

        const JsonValue* files_node = manifest.find("Files");
        if (!files_node || !files_node->is_object()) throw BusinessException("备份清单无效。");

        std::map<std::string, std::string> expected;
        for (const auto& [k, v] : files_node->obj_val) {
            if (!v.is_string()) throw BusinessException("备份清单无效。");
            expected[k] = v.str_val;
        }
        std::map<std::string, std::string> actual;
        for (const auto& f : list_files_recursive_w(staging)) {
            if (to_lower_invariant(wide_to_utf8(f)) == to_lower_invariant(wide_to_utf8(mf_file))) continue;
            auto rel = wide_to_utf8(path_relative_slash_w(staging, f));
            actual[rel] = sha256_file_hex(f);
        }
        if (actual != expected) {
            throw BusinessException("备份校验失败，文件损坏或被修改。");
        }
        {
            DbGuard ro(connect_new(db_file, true));
            int64_t uv = sql::scalar_int(ro, "PRAGMA user_version");
            if (uv < 1 || uv > 6) throw BusinessException("备份数据库结构版本不兼容。");
        }
        {
            StockService candidate(staging, clock_);
            candidate.validate_integrity();
            {
                StmtGuard s(sql::prepare(candidate.db_, "SELECT Path FROM Attachment UNION SELECT PhotoPath FROM Product WHERE PhotoPath IS NOT NULL"));
                while (sqlite3_step(s) == SQLITE_ROW) {
                    if (!file_exists_w(candidate.managed_path(sql::col_str(s, 0)))) {
                        throw BusinessException("备份缺少货单或货品照片。");
                    }
                }
            }
            candidate.maintain();
        }
        DeleteFileW(mf_file.c_str());

        close_db();
        if (!MoveFileExW(data_dir_.c_str(), rollback.c_str(), MOVEFILE_WRITE_THROUGH)) {
            open_db();
            throw BusinessException("无法暂存当前数据目录，可能被其他程序占用。");
        }
        if (!MoveFileExW(staging.c_str(), data_dir_.c_str(), MOVEFILE_WRITE_THROUGH)) {
            MoveFileExW(rollback.c_str(), data_dir_.c_str(), MOVEFILE_WRITE_THROUGH);
            open_db();
            throw BusinessException("恢复目录切换失败，原数据已保留。");
        }
        swapped = true;
        open_db();
        validate_integrity();
        delete_dir_recursive_w(rollback);
    } catch (const BusinessException&) {
        if (swapped && dir_exists_w(rollback)) {
            close_db();
            MoveFileExW(data_dir_.c_str(), staging.c_str(), MOVEFILE_WRITE_THROUGH);
            MoveFileExW(rollback.c_str(), data_dir_.c_str(), MOVEFILE_WRITE_THROUGH);
            open_db();
        }
        throw;
    } catch (const std::exception& ex) {
        if (swapped && dir_exists_w(rollback)) {
            close_db();
            MoveFileExW(data_dir_.c_str(), staging.c_str(), MOVEFILE_WRITE_THROUGH);
            MoveFileExW(rollback.c_str(), data_dir_.c_str(), MOVEFILE_WRITE_THROUGH);
            open_db();
        }
        throw BusinessException(std::string("恢复失败，原数据已保留。") + ex.what());
    }
}

std::optional<std::wstring> StockService::auto_backup_if_due(int keep) {
    auto folder = path_combine_w(path_parent_w(data_dir_), L"AutoBackups");
    ensure_dir_w(folder);
    auto today_path = path_combine_w(folder, utf8_to_wide("auto-" + clock_->today().to_compact() + ".stockbackup"));
    if (file_exists_w(today_path)) return std::nullopt;
    backup(today_path);
    auto files = list_files_w(folder, L"auto-*.stockbackup");
    std::sort(files.begin(), files.end(), std::greater<std::wstring>());
    size_t keep_count = static_cast<size_t>(std::max(keep, 1));
    for (size_t i = keep_count; i < files.size(); ++i) {
        DeleteFileW(files[i].c_str());
    }
    return today_path;
}

void StockService::export_diagnostic_package(const std::wstring& destination,
                                             const std::vector<std::pair<std::string, std::string>>& settings_summary) {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    std::string integrity = "正常";
    try { validate_integrity(); }
    catch (const BusinessException& ex) { integrity = ex.what(); }

    JsonValue settings = JsonValue::make_object();
    for (const auto& [k, v] : settings_summary) {
        if (contains_icase(k, "key") || contains_icase(k, "secret") || contains_icase(k, "token")) continue;
        settings.set(k, JsonValue::make_string(v));
    }

    JsonValue info = JsonValue::make_object();
    info.set("生成时间", JsonValue::make_string(clock_->now().to_iso_o()));
    info.set("数据库版本", JsonValue::make_int(sql::scalar_int(db_, "PRAGMA user_version")));
    info.set("完整性", JsonValue::make_string(integrity));
    info.set("货品种数", JsonValue::make_int(sql::scalar_int(db_, "SELECT COUNT(*) FROM Product")));
    info.set("单据数", JsonValue::make_int(sql::scalar_int(db_, "SELECT COUNT(*) FROM Document")));
    info.set("照片数", JsonValue::make_int(sql::scalar_int(db_, "SELECT COUNT(*) FROM Attachment")));
    info.set("保留起始日期", JsonValue::make_string(cutoff().to_iso()));
    info.set("设置摘要", std::move(settings));

    std::string log_tail = "暂无日志。";
    auto log_path = path_combine_w(data_dir_, L"maintenance.log");
    if (file_exists_w(log_path)) {
        try {
            auto text = read_all_text_utf8(log_path);
            auto lines = split_utf8(replace_all(text, "\r\n", "\n"), "\n", false, false);
            if (lines.size() > 200) lines.erase(lines.begin(), lines.end() - 200);
            log_tail = join_utf8(lines, "\n");
        } catch (...) {}
    }

    auto full = path_full_w(destination);
    ensure_dir_w(path_parent_w(full));
    auto pending = full + L"." + utf8_to_wide(new_guid_n()) + L".tmp.zip";
    try {
        ZipWriter zw(pending);
        zw.add_entry_str("诊断说明.json", info.dump(true), true);
        zw.add_entry_str("维护日志.txt", log_tail, true);
        zw.add_entry_str("说明.txt", "这个包不含密钥、不含库存明细和照片，只给家人排查问题用。", true);
        zw.finish();
        if (!MoveFileExW(pending.c_str(), full.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            throw BusinessException("保存诊断包失败。");
        }
    } catch (...) {
        if (file_exists_w(pending)) DeleteFileW(pending.c_str());
        throw;
    }
}

Preconfig Preconfig::parse(std::string_view json) {
    JsonValue doc;
    try { doc = JsonValue::parse(json); }
    catch (...) { throw BusinessException("这个预配置不完整，请让家人重新发一份。"); }
    if (!doc.is_object()) throw BusinessException("这个预配置不完整，请让家人重新发一份。");
    Preconfig cfg;
    cfg.default_provider = doc.get_string("DefaultProvider");
    if (cfg.default_provider != "Qwen" && cfg.default_provider != "DeepSeek") {
        throw BusinessException("这个预配置不完整，请让家人重新发一份。");
    }
    cfg.qwen_endpoint = doc.get_string("QwenEndpoint");
    if (!starts_with(to_lower_invariant(cfg.qwen_endpoint), "https://") || cfg.qwen_endpoint.size() <= 10) {
        throw BusinessException("预配置里的服务地址不对，请让家人重新发一份。");
    }
    cfg.workspace = trim_utf8(doc.get_string("Workspace"));
    cfg.supplement_enabled = doc.get_bool("SupplementEnabled", false);
    cfg.qwen_key = trim_utf8(doc.get_string("QwenKey"));
    cfg.deepseek_key = trim_utf8(doc.get_string("DeepSeekKey"));
    return cfg;
}

std::string Preconfig::template_json() {
    JsonValue v = JsonValue::make_object();
    v.set("DefaultProvider", JsonValue::make_string("Qwen"));
    v.set("QwenEndpoint", JsonValue::make_string("https://dashscope.aliyuncs.com/api/v1/services/aigc/multimodal-generation/generation"));
    v.set("Workspace", JsonValue::make_string(""));
    v.set("SupplementEnabled", JsonValue::make_bool(false));
    v.set("QwenKey", JsonValue::make_string("在这里填千问密钥"));
    v.set("DeepSeekKey", JsonValue::make_string("在这里填DeepSeek密钥"));
    return v.dump(true);
}

int StockService::seed_sample_data() {
    {
        std::lock_guard<std::recursive_mutex> lock(gate_);
        for (const auto& p : products("", true)) {
            if (starts_with(p.note, "示例数据")) return 0;
        }
    }
    struct SampleItem { ProductType type; const char* name; const char* spec; const char* color; int64_t w; int64_t s; };
    static constexpr SampleItem kSamples[] = {
        {ProductType::Vehicle, "示例小车", "A1型", "红色", 5, 2},
        {ProductType::Vehicle, "示例小车", "A1型", "蓝色", 3, 1},
        {ProductType::Battery, "示例电池", "48V20Ah", "", 10, 4},
        {ProductType::Charger, "示例充电器", "48V", "", 8, 3},
    };
    for (const auto& s : kSamples) {
        std::string key = std::string("sample-") + s.name + s.spec + s.color;
        int64_t id = create_product(s.type, s.name, s.spec, s.color, "", s.w, s.s, key);
        update_product_extras(id, SampleNote, "");
    }
    int64_t acc = create_accessory("示例刹车片", SampleNote, "示例小车 A1型", 20, 5, nullptr, "sample-accessory");
    update_product_extras(acc, SampleNote, "示例小车 A1型");
    return 5;
}

int StockService::clear_sample_data() {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    TxGuard tx(db_);
    std::vector<int64_t> ids;
    {
        StmtGuard s(sql::prepare(db_, "SELECT Id FROM Product WHERE Note LIKE '示例数据%'"));
        while (sqlite3_step(s) == SQLITE_ROW) ids.push_back(sqlite3_column_int64(s, 0));
    }
    if (ids.empty()) { tx.rollback(); return 0; }
    std::string list;
    for (size_t i = 0; i < ids.size(); ++i) {
        if (i > 0) list.push_back(',');
        list += std::to_string(ids[i]);
    }
    int64_t mixed = sql::scalar_int(db_,
        "SELECT COUNT(*) FROM DocumentLine WHERE ProductId NOT IN (" + list +
        ") AND DocumentId IN (SELECT DocumentId FROM DocumentLine WHERE ProductId IN (" + list + "))");
    if (mixed > 0) {
        throw BusinessException("示例货品已经和真实单据混在一起了，请让家人来处理，先不要清空。");
    }
    sql::exec_sql(db_, "DELETE FROM Attachment WHERE DocumentId IN (SELECT DocumentId FROM DocumentLine WHERE ProductId IN (" + list + "))");
    sql::exec_sql(db_, "DELETE FROM Document WHERE Id IN (SELECT DocumentId FROM DocumentLine WHERE ProductId IN (" + list + "))");
    sql::exec_sql(db_, "DELETE FROM DocumentLine WHERE ProductId IN (" + list + ")");
    sql::exec_sql(db_, "DELETE FROM StockBalance WHERE ProductId IN (" + list + ")");
    sql::exec_sql(db_, "DELETE FROM CarryForward WHERE ProductId IN (" + list + ")");
    sql::exec_sql(db_, "DELETE FROM Product WHERE Id IN (" + list + ")");
    tx.commit();
    validate_integrity();
    return static_cast<int>(ids.size());
}

} // namespace lsm
