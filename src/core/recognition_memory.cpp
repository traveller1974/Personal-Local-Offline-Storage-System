#include "core/stock_service.h"
#include "core/formatter.h"
#include "core/json.h"
#include "core/sqlite_util.h"

#include <algorithm>
#include <set>

namespace lsm {

using sql::Arg;
using sql::DbGuard;
using sql::StmtGuard;
using sql::TxGuard;

namespace {

JsonValue serialize_recognized_row(const RecognizedRow& r) {
    JsonValue o = JsonValue::make_object();
    o.set("OriginalOrder", JsonValue::make_string(r.original_order));
    o.set("RawName", JsonValue::make_string(r.raw_name));
    o.set("Name", JsonValue::make_string(r.name));
    o.set("MaterialCode", JsonValue::make_string(r.material_code));
    o.set("Spec", JsonValue::make_string(r.spec));
    o.set("Color", JsonValue::make_string(r.color));
    o.set("Type", JsonValue::make_string(to_string(r.type)));
    o.set("SectionEvidence", JsonValue::make_string(r.section_evidence));
    o.set("RawQuantity", JsonValue::make_string(r.raw_quantity));
    o.set("RawUnit", JsonValue::make_string(r.raw_unit));
    o.set("Marker", JsonValue::make_string(r.marker));
    o.set("RowId", JsonValue::make_string(r.row_id));
    o.set("QuantityColumn", JsonValue::make_string(r.quantity_column));
    JsonValue iss = JsonValue::make_array();
    for (const auto& s : r.issues) iss.push(JsonValue::make_string(s));
    o.set("Issues", std::move(iss));
    return o;
}

RecognizedRow deserialize_recognized_row(const JsonValue& o) {
    RecognizedRow r;
    auto gs = [&](const char* k1, const char* k2) -> std::string {
        if (const auto* p = o.find(k1); p && p->is_string()) return p->str_val;
        if (const auto* p = o.find(k2); p && p->is_string()) return p->str_val;
        return {};
    };
    r.original_order = gs("OriginalOrder", "originalOrder");
    r.raw_name = gs("RawName", "rawName");
    r.name = gs("Name", "name");
    r.material_code = gs("MaterialCode", "materialCode");
    r.spec = gs("Spec", "spec");
    r.color = gs("Color", "color");
    std::string ts = gs("Type", "type");
    if (const auto* tp = o.find("Type"); tp && tp->is_number()) r.type = static_cast<ProductType>(tp->num_int);
    else parse_product_type(ts, r.type);
    r.section_evidence = gs("SectionEvidence", "sectionEvidence");
    r.raw_quantity = gs("RawQuantity", "rawQuantity");
    r.raw_unit = gs("RawUnit", "rawUnit");
    r.marker = gs("Marker", "marker");
    r.row_id = gs("RowId", "rowId");
    r.quantity_column = gs("QuantityColumn", "quantityColumn");
    return r;
}

JsonValue serialize_doc_line(const DocumentLine& l) {
    JsonValue o = JsonValue::make_object();
    o.set("ProductId", JsonValue::make_int(l.product_id));
    o.set("Name", JsonValue::make_string(l.name));
    o.set("Spec", JsonValue::make_string(l.spec));
    o.set("Unit", JsonValue::make_string(l.unit));
    o.set("Quantity", JsonValue::make_int(l.quantity));
    o.set("WarehouseDelta", JsonValue::make_int(l.warehouse_delta));
    o.set("StoreDelta", JsonValue::make_int(l.store_delta));
    o.set("LineOrder", JsonValue::make_int(l.line_order));
    o.set("Type", JsonValue::make_string(to_string(l.type)));
    if (l.color) o.set("Color", JsonValue::make_string(*l.color));
    else o.set("Color", JsonValue::make_null());
    if (l.material_code) o.set("MaterialCode", JsonValue::make_string(*l.material_code));
    else o.set("MaterialCode", JsonValue::make_null());
    return o;
}

DocumentLine deserialize_doc_line(const JsonValue& o) {
    DocumentLine l;
    l.product_id = o.get_int("ProductId", 0);
    l.name = o.get_string("Name");
    l.spec = o.get_string("Spec");
    l.unit = o.get_string("Unit");
    l.quantity = o.get_int("Quantity", 0);
    l.warehouse_delta = o.get_int("WarehouseDelta", 0);
    l.store_delta = o.get_int("StoreDelta", 0);
    l.line_order = static_cast<int>(o.get_int("LineOrder", 0));
    if (const auto* tp = o.find("Type")) {
        if (tp->is_number()) l.type = static_cast<ProductType>(tp->num_int);
        else if (tp->is_string()) parse_product_type(tp->str_val, l.type);
    }
    if (const auto* cp = o.find("Color"); cp && cp->is_string()) l.color = cp->str_val;
    if (const auto* mp = o.find("MaterialCode"); mp && mp->is_string()) l.material_code = mp->str_val;
    return l;
}

std::string original_identity(const RecognizedRow& row) {
    JsonValue arr = JsonValue::make_array();
    arr.push(JsonValue::make_string(to_string(row.type)));
    arr.push(JsonValue::make_string(rules_exact_identity(row.name)));
    arr.push(JsonValue::make_string(rules_exact_identity(row.spec)));
    arr.push(JsonValue::make_string(rules_exact_identity(row.color)));
    arr.push(JsonValue::make_string(rules_exact_identity(row.material_code)));
    return arr.dump(false);
}

} // namespace

sqlite3* StockService::open_memory_db() const {
    auto p = recognition_memory_path();
    sqlite3* cn = nullptr;
    if (sqlite3_open16(p.c_str(), &cn) != SQLITE_OK) {
        std::string msg = cn ? sqlite3_errmsg(cn) : "无法打开核对记录数据库";
        if (cn) sqlite3_close(cn);
        throw std::runtime_error(msg);
    }
    sqlite3_busy_timeout(cn, 5000);
    if (sql::scalar_int(cn, "PRAGMA user_version") > 1) {
        sqlite3_close(cn);
        throw std::runtime_error("核对记录来自较新版本，请升级软件。");
    }
    sql::exec_sql(cn, R"SQL(
        CREATE TABLE IF NOT EXISTS Correction(
            DocumentId TEXT NOT NULL, RowId TEXT NOT NULL, Style TEXT NOT NULL,
            Original TEXT NOT NULL, Final TEXT NOT NULL, HumanConfirmed INTEGER NOT NULL,
            Enabled INTEGER NOT NULL DEFAULT 1, RecordedAt TEXT NOT NULL,
            PRIMARY KEY(DocumentId,RowId)
        );
        CREATE TABLE IF NOT EXISTS Setting(Key TEXT PRIMARY KEY, Value TEXT NOT NULL);
        PRAGMA user_version=1;
    )SQL");
    return cn;
}

bool StockService::learning_enabled() {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    DbGuard mem(open_memory_db());
    return sql::scalar_text(mem, "SELECT Value FROM Setting WHERE Key='enabled'").value_or("true") != "false";
}

void StockService::set_learning_enabled(bool enabled) {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    DbGuard mem(open_memory_db());
    sql::exec_sql(mem, "INSERT INTO Setting VALUES('enabled',?) ON CONFLICT(Key) DO UPDATE SET Value=excluded.Value",
        {Arg{enabled ? "true" : "false"}});
}

void StockService::set_correction_enabled(std::string_view doc_id, std::string_view row_id, bool enabled) {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    DbGuard mem(open_memory_db());
    sql::exec_sql(mem, "UPDATE Correction SET Enabled=? WHERE DocumentId=? AND RowId=?",
        {Arg{enabled ? 1LL : 0LL}, Arg{std::string(doc_id)}, Arg{std::string(row_id)}});
}

void StockService::remember_committed_document(std::string_view doc_id) {
    try {
        if (fault_injector_) fault_injector_("BeforeMemoryWrite");
        DocumentRecord doc;
        std::vector<std::string> metas;
        bool learn = true;
        {
            std::lock_guard<std::recursive_mutex> lock(gate_);
            doc = get_document_impl(db_, doc_id);
            if (doc.kind != DocumentKind::Purchase || doc.status != RecordStatus::Valid) return;
            DbGuard mem_chk(open_memory_db());
            learn = sql::scalar_text(mem_chk, "SELECT Value FROM Setting WHERE Key='enabled'").value_or("true") != "false";
            if (!learn) return;
            StmtGuard s(sql::prepare(db_, "SELECT Metadata FROM Attachment WHERE DocumentId=?"));
            sql::bind_all(s, {Arg{std::string(doc_id)}});
            while (sqlite3_step(s) == SQLITE_ROW) {
                std::string m = sql::col_str(s, 0);
                if (!m.empty()) metas.push_back(std::move(m));
            }
        }
        if (metas.empty()) return;

        std::lock_guard<std::recursive_mutex> lock(gate_);
        DbGuard mem(open_memory_db());
        TxGuard tx(mem);
        for (const auto& meta_str : metas) {
            JsonValue meta = JsonValue::parse(meta_str);
            const JsonValue* fb = meta.find("feedback");
            if (!fb || !fb->is_object()) continue;
            if (fb->get_int("Version", fb->get_int("version", 0)) != 1) continue;
            std::string style = fb->get_string("Style", fb->get_string("style"));
            const JsonValue* rows = fb->find("Rows");
            if (!rows) rows = fb->find("rows");
            if (!rows || !rows->is_array()) continue;
            for (const auto& rj : rows->arr_val) {
                int line_order = static_cast<int>(rj.get_int("LineOrder", rj.get_int("lineOrder", 0)));
                auto it = std::find_if(doc.lines.begin(), doc.lines.end(), [&](const auto& l) { return l.line_order == line_order; });
                if (it == doc.lines.end()) continue;
                std::string rid = rj.get_string("RowId", rj.get_string("rowId"));
                bool hc = rj.get_bool("HumanConfirmed", rj.get_bool("humanConfirmed", false));
                const JsonValue* orig_j = rj.find("Original");
                if (!orig_j) orig_j = rj.find("original");
                RecognizedRow orig = orig_j ? deserialize_recognized_row(*orig_j) : RecognizedRow{};
                sql::exec_sql(mem,
                    "INSERT INTO Correction(DocumentId,RowId,Style,Original,Final,HumanConfirmed,RecordedAt) "
                    "VALUES(?,?,?,?,?,?,?) ON CONFLICT(DocumentId,RowId) DO NOTHING",
                    {Arg{doc.id}, Arg{rid}, Arg{style}, Arg{serialize_recognized_row(orig).dump(false)},
                     Arg{serialize_doc_line(*it).dump(false)}, Arg{hc ? 1LL : 0LL}, Arg{doc.occurred_at}});
            }
        }
        tx.commit();
        memory_notice_.clear();
    } catch (...) {
        std::lock_guard<std::recursive_mutex> lock(gate_);
        memory_notice_ = "本次入库已成功。纠错记忆暂未保存，可在设置中点“补记已入库的修正”。";
    }
}

void StockService::rebuild_recognition_memory() {
    std::vector<std::string> ids;
    {
        std::lock_guard<std::recursive_mutex> lock(gate_);
        StmtGuard s(sql::prepare(db_,
            "SELECT DISTINCT d.Id FROM Document d JOIN Attachment a ON a.DocumentId=d.Id "
            "WHERE d.Kind='Purchase' AND d.Status='Valid' AND a.Metadata LIKE '%\"feedback\"%'"));
        while (sqlite3_step(s) == SQLITE_ROW) ids.push_back(sql::col_str(s, 0));
    }
    for (const auto& id : ids) remember_committed_document(id);
}

std::vector<CorrectionMemoryEntry> StockService::correction_memory() {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    DbGuard mem(open_memory_db());
    StmtGuard s(sql::prepare(mem,
        "SELECT DocumentId,RowId,Style,Original,Final,HumanConfirmed,Enabled,RecordedAt "
        "FROM Correction ORDER BY RecordedAt DESC,RowId"));
    std::vector<CorrectionMemoryEntry> out;
    while (sqlite3_step(s) == SQLITE_ROW) {
        CorrectionMemoryEntry e;
        e.document_id = sql::col_str(s, 0);
        e.row_id = sql::col_str(s, 1);
        e.style = sql::col_str(s, 2);
        try { e.original = deserialize_recognized_row(JsonValue::parse(sql::col_str(s, 3))); } catch (...) {}
        try { e.final_line = deserialize_doc_line(JsonValue::parse(sql::col_str(s, 4))); } catch (...) {}
        e.human_confirmed = sqlite3_column_int64(s, 5) != 0;
        e.enabled = sqlite3_column_int64(s, 6) != 0;
        e.recorded_at = sql::col_str(s, 7);
        out.push_back(std::move(e));
    }
    return out;
}

void StockService::export_correction_memory(const std::wstring& destination) {
    JsonValue arr = JsonValue::make_array();
    for (const auto& e : correction_memory()) {
        JsonValue o = JsonValue::make_object();
        o.set("DocumentId", JsonValue::make_string(e.document_id));
        o.set("RowId", JsonValue::make_string(e.row_id));
        o.set("HumanConfirmed", JsonValue::make_bool(e.human_confirmed));
        o.set("Enabled", JsonValue::make_bool(e.enabled));
        o.set("RecordedAt", JsonValue::make_string(e.recorded_at));
        JsonValue orig = JsonValue::make_object();
        orig.set("Name", JsonValue::make_string(e.original.name));
        orig.set("Spec", JsonValue::make_string(e.original.spec));
        orig.set("Color", JsonValue::make_string(e.original.color));
        orig.set("MaterialCode", JsonValue::make_string(e.original.material_code));
        o.set("识别", std::move(orig));
        JsonValue fin = JsonValue::make_object();
        fin.set("Name", JsonValue::make_string(e.final_line.name));
        fin.set("Spec", JsonValue::make_string(e.final_line.spec));
        fin.set("Color", JsonValue::make_string(e.final_line.color.value_or("")));
        fin.set("MaterialCode", JsonValue::make_string(e.final_line.material_code.value_or("")));
        fin.set("Quantity", JsonValue::make_int(e.final_line.quantity));
        o.set("确认", std::move(fin));
        arr.push(std::move(o));
    }
    write_all_text_utf8(destination, arr.dump(true));
}

std::vector<CorrectionMemoryEntry> StockService::valid_corrections(sqlite3* stock_cn) {
    std::set<std::string> valid_docs;
    {
        StmtGuard s(sql::prepare(stock_cn, "SELECT Id FROM Document WHERE Status='Valid' AND Kind='Purchase'"));
        while (sqlite3_step(s) == SQLITE_ROW) valid_docs.insert(sql::col_str(s, 0));
    }
    std::vector<CorrectionMemoryEntry> out;
    for (auto& e : correction_memory()) {
        if (!e.enabled || !e.human_confirmed || !valid_docs.count(e.document_id)) continue;
        if (e.original.name.empty() && e.original.material_code.empty()) continue;
        try {
            Product p = product_by_id(stock_cn, e.final_line.product_id);
            if (p.active && (p.complete || p.type == ProductType::Accessory) &&
                p.type == e.final_line.type && p.name == e.final_line.name && p.spec == e.final_line.spec &&
                p.color.value_or("") == e.final_line.color.value_or("") &&
                p.material_code.value_or("") == e.final_line.material_code.value_or("")) {
                out.push_back(std::move(e));
            }
        } catch (...) {}
    }
    return out;
}

std::string StockService::invoice_style(const RecognitionResult& result) {
    std::set<std::string> keys;
    for (const auto& r : result.rows) {
        keys.insert(trim_utf8(r.section_evidence) + "|" + trim_utf8(r.raw_unit) + "|" + trim_utf8(r.quantity_column));
    }
    JsonValue arr = JsonValue::make_array();
    for (const auto& k : keys) arr.push(JsonValue::make_string(k));
    return arr.dump(false);
}

std::vector<CorrectionExample> StockService::relevant_correction_examples(
    const std::vector<std::string>& terms, const std::string* style) {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    try {
        if (!learning_enabled()) return {};
        std::vector<std::string> search;
        for (const auto& t : terms) {
            std::string e = rules_exact_identity(t);
            if (utf8_codepoint_length(e) >= 2 && std::find(search.begin(), search.end(), e) == search.end()) {
                search.push_back(std::move(e));
            }
        }
        if (search.empty() && !style) return {};
        std::vector<CorrectionExample> out;
        std::set<std::pair<std::string, int64_t>> seen;
        for (const auto& e : valid_corrections(db_)) {
            if (style && e.style != *style) continue;
            if (!search.empty()) {
                bool match = false;
                for (const auto& t : search) {
                    if (contains(e.original.name, t) || contains(e.final_line.name, t) || e.original.material_code == t) {
                        match = true;
                        break;
                    }
                }
                if (!match) continue;
            }
            if (!seen.insert({original_identity(e.original), e.final_line.product_id}).second) continue;
            out.push_back({e.original.name, e.original.spec, e.original.color,
                           e.final_line.name, e.final_line.spec, e.final_line.color.value_or(""),
                           e.final_line.material_code.value_or(""), e.final_line.type});
            if (out.size() >= 3) break;
        }
        return out;
    } catch (...) {
        return {};
    }
}

std::vector<Product> StockService::match_recognition_products(
    ProductType type, std::string_view name, std::string_view spec,
    std::string_view color, std::string_view code, bool complete_identity) {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    std::vector<Product> out;
    if (complete_identity) {
        std::string q = std::string("SELECT ") + sql::kProductColumns +
                        " FROM Product p JOIN StockBalance b ON p.Id=b.ProductId "
                        "WHERE p.Active=1 AND p.Complete=1 AND p.Type=? AND p.NameKey=? AND p.SpecKey=? AND p.ColorKey=? AND p.CodeKey=?";
        StmtGuard s(sql::prepare(db_, q));
        sql::bind_all(s, {Arg{to_string(type)}, Arg{rules_exact_identity(name)}, Arg{rules_exact_identity(spec)},
                          Arg{rules_exact_identity(color)}, Arg{rules_exact_identity(code)}});
        while (sqlite3_step(s) == SQLITE_ROW) out.push_back(sql::read_product(s));
    } else {
        std::string q = std::string("SELECT ") + sql::kProductColumns +
                        " FROM Product p JOIN StockBalance b ON p.Id=b.ProductId "
                        "WHERE p.Active=1 AND p.NameKey IN (?,?) AND p.SpecKey IN (?,?)";
        StmtGuard s(sql::prepare(db_, q));
        sql::bind_all(s, {Arg{rules_exact_identity(name)}, Arg{rules_identity(name)},
                          Arg{rules_exact_identity(spec)}, Arg{rules_identity(spec)}});
        while (sqlite3_step(s) == SQLITE_ROW) out.push_back(sql::read_product(s));
    }
    return out;
}

RecognitionMatch StockService::match_recognition(const RecognizedRow& row, std::string_view style, std::atomic<bool>* cancel_flag) {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    if (cancel_flag && cancel_flag->load()) throw OperationCancelledException();

    // 1. Exact Complete=1 match
    auto exact = match_recognition_products(row.type, row.name, row.spec, row.color, row.material_code, true);
    if (exact.size() == 1) return {exact, exact[0], "货品资料"};

    // 2. Single-line cleaned retry
    std::string clean_spec = ProductNameFormatter::clean_single_line(row.spec);
    if (clean_spec != row.spec) {
        auto cleaned = match_recognition_products(row.type,
            ProductNameFormatter::clean_single_line(row.name), clean_spec,
            ProductNameFormatter::clean_single_line(row.color), row.material_code, true);
        if (cleaned.size() == 1) return {cleaned, cleaned[0], "货品资料"};
    }

    // 3. Unique MaterialCode match with compatibility check
    if (!row.material_code.empty()) {
        std::string q = std::string("SELECT ") + sql::kProductColumns +
                        " FROM Product p JOIN StockBalance b ON p.Id=b.ProductId WHERE p.Active=1 AND p.Complete=1 AND p.CodeKey=?";
        StmtGuard s(sql::prepare(db_, q));
        sql::bind_all(s, {Arg{rules_exact_identity(row.material_code)}});
        std::vector<Product> coded;
        while (sqlite3_step(s) == SQLITE_ROW) coded.push_back(sql::read_product(s));
        auto compat = [](std::string_view rec, std::string_view act) {
            return rec.empty() || rules_exact_identity(ProductNameFormatter::clean_single_line(rec)) ==
                                  rules_exact_identity(ProductNameFormatter::clean_single_line(act));
        };
        if (coded.size() == 1 && (row.type == ProductType::Unknown || row.type == coded[0].type) &&
            compat(row.name, coded[0].name) && compat(row.spec, coded[0].spec) && compat(row.color, coded[0].color.value_or(""))) {
            return {coded, coded[0], "货品编码"};
        }
    }

    // 4. Correction memory (auto-select only if confirmed across >= 2 distinct docs)
    try {
        if (learning_enabled()) {
            std::string oid = original_identity(row);
            std::set<int64_t> targets;
            std::set<std::string> docs;
            for (const auto& e : valid_corrections(db_)) {
                if (e.style == style && original_identity(e.original) == oid) {
                    targets.insert(e.final_line.product_id);
                    docs.insert(e.document_id);
                }
            }
            if (targets.size() == 1) {
                Product p = product_by_id(db_, *targets.begin());
                std::optional<Product> sel = (docs.size() >= 2) ? std::optional<Product>(p) : std::nullopt;
                return {{p}, sel, "以前的核对记录"};
            }
            if (targets.size() > 1) {
                std::vector<Product> cands;
                for (int64_t tid : targets) cands.push_back(product_by_id(db_, tid));
                return {std::move(cands), std::nullopt, "以前的核对记录有不同选择，请选择货品"};
            }
        }
    } catch (...) {}

    // 5. Loose accessory match (only non-coded, non-colored, non-generic)
    if (row.type == ProductType::Accessory && row.material_code.empty() && row.color.empty() &&
        (!ProductNameFormatter::is_generic_accessory_name(row.name) || !row.spec.empty())) {
        std::string model = !row.spec.empty() ? row.spec : row.name;
        std::string q = std::string("SELECT ") + sql::kProductColumns +
                        " FROM Product p JOIN StockBalance b ON p.Id=b.ProductId "
                        "WHERE p.Active=1 AND p.Type='Accessory' AND (p.NameKey=? OR p.SpecKey=?)";
        StmtGuard s(sql::prepare(db_, q));
        sql::bind_all(s, {Arg{rules_identity(model)}, Arg{rules_exact_identity(model)}});
        std::vector<Product> found;
        while (sqlite3_step(s) == SQLITE_ROW) found.push_back(sql::read_product(s));
        if (found.size() == 1) return {found, found[0], "配件型号"};
        if (found.size() > 1) return {found, std::nullopt, "有几个同型号配件，请选择"};
    }

    // 6. Fallback search
    std::string search = !row.name.empty() ? row.name : row.spec;
    std::vector<Product> cands;
    if (!search.empty()) {
        for (auto& p : product_page(std::nullopt, search, false, 0, 100).items) {
            if ((p.complete || p.type == ProductType::Accessory) && p.active) {
                cands.push_back(std::move(p));
                if (cands.size() >= 20) break;
            }
        }
    }
    return {std::move(cands), std::nullopt, "请选择货品"};
}

void StockService::backup_recognition_memory(const std::wstring& dest_path) {
    if (!file_exists_w(recognition_memory_path())) return;
    DbGuard mem(open_memory_db());
    sql::backup_sqlite_db(mem, dest_path);
}

} // namespace lsm
