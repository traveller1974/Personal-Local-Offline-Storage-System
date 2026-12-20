#include "core/stock_service.h"
#include "core/sqlite_util.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace lsm {

using sql::Arg;
using sql::StmtGuard;
using sql::TxGuard;

namespace {

std::vector<Arg> to_sql_args(const std::vector<std::variant<int64_t, std::string>>& src) {
    std::vector<Arg> out;
    out.reserve(src.size());
    for (const auto& v : src) {
        if (std::holds_alternative<int64_t>(v)) out.emplace_back(std::get<int64_t>(v));
        else out.emplace_back(std::get<std::string>(v));
    }
    return out;
}

std::string identity_where(std::string_view alias, const std::optional<ProductFilter>& f,
                           std::vector<std::variant<int64_t, std::string>>& args) {
    if (!f.has_value()) return "1=1";
    std::string a(alias);
    std::vector<std::string> conds;
    auto add_many = [&](const std::string& col, const std::vector<std::string>& vals) {
        if (vals.empty()) return;
        std::string in = a + "." + col + " IN (";
        for (size_t i = 0; i < vals.size(); ++i) {
            if (i > 0) in.push_back(',');
            in.push_back('?');
            args.emplace_back(vals[i]);
        }
        in.push_back(')');
        conds.push_back(std::move(in));
    };

    if (!f->types.empty()) {
        std::vector<std::string> ts;
        for (auto t : f->types) ts.push_back(to_string(t));
        add_many("Type", ts);
    }
    add_many("Name", f->names);
    add_many("Spec", f->specs);
    size_t before = conds.size();
    add_many("Color", f->colors);
    if (f->missing_color) {
        if (conds.size() > before) conds.back() = "(" + conds.back() + " OR " + a + ".Color IS NULL)";
        else conds.push_back(a + ".Color IS NULL");
    }
    if (!f->code.empty()) {
        args.emplace_back(f->code);
        conds.push_back("instr(lower(COALESCE(" + a + ".MaterialCode,'')),lower(?))>0");
    }
    return conds.empty() ? "1=1" : join_utf8(conds, " AND ");
}

std::string product_search_where(std::string_view alias, std::string_view search,
                                 std::vector<std::variant<int64_t, std::string>>& args) {
    std::string term = trim_utf8(search);
    if (term.empty()) return "1=1";
    std::string a(alias);
    for (int i = 0; i < 8; ++i) args.emplace_back(term);
    return "(instr(lower(COALESCE(" + a + ".Alias,'')),lower(?))>0 OR "
           "instr(lower(" + a + ".Name),lower(?))>0 OR "
           "instr(lower(" + a + ".Spec),lower(?))>0 OR "
           "instr(lower(COALESCE(" + a + ".Color,'')),lower(?))>0 OR "
           "instr(lower(COALESCE(" + a + ".MaterialCode,'')),lower(?))>0 OR "
           "instr(lower(COALESCE(" + a + ".Note,'')),lower(?))>0 OR "
           "instr(lower(COALESCE(" + a + ".FitModels,'')),lower(?))>0 OR "
           "instr(lower(COALESCE(" + a + ".Location,'')),lower(?))>0)";
}

} // namespace

// ---------- Lazy Columnar In-Memory Ledger Index ----------

struct StockService::LedgerIndex {
    struct StringPool {
        std::vector<std::string> items;
        std::unordered_map<std::string, uint32_t> map;

        explicit StringPool(bool reserve_null_slot = false) {
            if (reserve_null_slot) items.emplace_back(); // slot 0 = SQL NULL sentinel
        }
        uint32_t intern(const char* p, int len) {
            if (!p || len <= 0) {
                auto it = map.find("");
                if (it != map.end()) return it->second;
                uint32_t id = static_cast<uint32_t>(items.size());
                items.emplace_back();
                map.emplace(items.back(), id);
                return id;
            }
            std::string s(p, static_cast<size_t>(len));
            auto it = map.find(s);
            if (it != map.end()) return it->second;
            uint32_t id = static_cast<uint32_t>(items.size());
            map.emplace(s, id);
            items.push_back(std::move(s));
            return id;
        }
        uint32_t intern_view(std::string_view sv) {
            return intern(sv.data(), static_cast<int>(sv.size()));
        }
        bool find_id(std::string_view sv, uint32_t& out) const {
            std::string s(sv);
            auto it = map.find(s);
            if (it == map.end()) return false;
            out = it->second;
            return true;
        }
        const std::string& get(uint32_t id) const noexcept { return items[id]; }
    };

    struct DocBucket {
        int32_t date_int = 0;
        uint8_t kind = 0;
        uint8_t status = 0;
        uint32_t channel_id = 0;
        uint32_t township_id = 0;
        int64_t partner_id = -1; // -1 = NULL
    };

    struct BucketKeyHash {
        size_t operator()(const DocBucket& b) const noexcept {
            uint64_t h = static_cast<uint64_t>(b.date_int) * 0x9e3779b97f4a7c15ULL;
            h ^= (static_cast<uint64_t>(b.kind) << 1) ^ (static_cast<uint64_t>(b.status) << 5);
            h ^= static_cast<uint64_t>(b.channel_id) * 0xbf58476d1ce4e5b9ULL;
            h ^= static_cast<uint64_t>(b.township_id) * 0x94d049bb133111ebULL;
            h ^= static_cast<uint64_t>(b.partner_id) * 0x2545f4914f6cdd1dULL;
            return static_cast<size_t>(h ^ (h >> 32));
        }
    };
    struct BucketKeyEq {
        bool operator()(const DocBucket& a, const DocBucket& b) const noexcept {
            return a.date_int == b.date_int && a.kind == b.kind && a.status == b.status &&
                   a.channel_id == b.channel_id && a.township_id == b.township_id &&
                   a.partner_id == b.partner_id;
        }
    };

    struct DocEntry {
        std::string id;
        uint32_t bucket_id = 0;
        bool has_line = false;
    };

    struct ProdKey {
        uint8_t type = 0;
        uint32_t name_id = 0;
        uint32_t spec_id = 0;
        uint32_t color_id = 0; // 0 = SQL NULL
        uint32_t code_id = 0;
        uint32_t unit_id = 0;
    };

    struct ProdKeyHash {
        size_t operator()(const ProdKey& p) const noexcept {
            uint64_t h = static_cast<uint64_t>(p.type) * 0x9e3779b97f4a7c15ULL;
            h ^= static_cast<uint64_t>(p.name_id) * 0xbf58476d1ce4e5b9ULL;
            h ^= static_cast<uint64_t>(p.spec_id) * 0x94d049bb133111ebULL;
            h ^= static_cast<uint64_t>(p.color_id) * 0x2545f4914f6cdd1dULL;
            h ^= static_cast<uint64_t>(p.code_id) * 0x517cc1b727220a95ULL;
            h ^= static_cast<uint64_t>(p.unit_id) * 0xd6e8feb86659fd93ULL;
            return static_cast<size_t>(h ^ (h >> 32));
        }
    };
    struct ProdKeyEq {
        bool operator()(const ProdKey& a, const ProdKey& b) const noexcept {
            return a.type == b.type && a.name_id == b.name_id && a.spec_id == b.spec_id &&
                   a.color_id == b.color_id && a.code_id == b.code_id && a.unit_id == b.unit_id;
        }
    };

    struct RollupEntry {
        uint32_t bucket_id = 0;
        uint32_t prod_key = 0;
        int64_t quantity = 0;
    };

    int64_t data_version = -1;
    int total_changes = -1;
    uint64_t mutation_epoch = 0;

    StringPool names;
    StringPool specs;
    StringPool colors{true}; // slot 0 = NULL
    StringPool codes;
    StringPool units;
    StringPool channels;
    StringPool townships;

    std::vector<DocBucket> buckets;
    std::vector<DocEntry> docs;
    std::vector<ProdKey> prod_keys;
    std::vector<std::vector<uint32_t>> key_to_doc_ranks;
    std::vector<RollupEntry> rollup;

    static int32_t date_to_int(const char* s, int len) noexcept {
        if (!s || len < 10) return 0;
        auto d = [](char c) -> int32_t { return (c >= '0' && c <= '9') ? (c - '0') : 0; };
        return (d(s[0]) * 1000 + d(s[1]) * 100 + d(s[2]) * 10 + d(s[3])) * 10000 +
               (d(s[5]) * 10 + d(s[6])) * 100 +
               (d(s[8]) * 10 + d(s[9]));
    }
    static int32_t date_to_int(DateOnly d) noexcept {
        return d.year * 10000 + d.month * 100 + d.day;
    }

    static bool bucket_matches_filter(const DocBucket& b, const QueryFilter& f,
                                      int32_t start_i, int32_t end_i,
                                      bool filter_channel, uint32_t channel_id,
                                      bool filter_township, bool township_empty, uint32_t township_id,
                                      uint32_t empty_township_id, bool require_valid_ps) noexcept {
        if (b.date_int < start_i || b.date_int > end_i) return false;
        auto k = static_cast<DocumentKind>(b.kind);
        auto st = static_cast<RecordStatus>(b.status);
        if (require_valid_ps) {
            if (st != RecordStatus::Valid) return false;
            if (k != DocumentKind::Purchase && k != DocumentKind::Sale) return false;
        } else {
            if (!f.inventory && k != DocumentKind::Purchase && k != DocumentKind::Sale) return false;
            if (f.status == StatusFilter::Valid && st != RecordStatus::Valid) return false;
            if (f.status == StatusFilter::Voided && st != RecordStatus::Voided) return false;
        }
        if (f.kind.has_value() && k != *f.kind) return false;
        if (filter_channel && b.channel_id != channel_id) return false;
        if (filter_township) {
            uint32_t want = township_empty ? empty_township_id : township_id;
            if (b.township_id != want) return false;
        }
        if (f.partner_id.has_value() && b.partner_id != *f.partner_id) return false;
        return true;
    }

    std::vector<uint8_t> build_pk_mask(const std::optional<ProductFilter>& pf) const {
        size_t n = prod_keys.size();
        if (!pf.has_value()) return std::vector<uint8_t>(n, 1);
        const auto& f = *pf;
        bool has_any = !f.types.empty() || !f.names.empty() || !f.specs.empty() ||
                       !f.colors.empty() || f.missing_color || !f.code.empty();
        if (!has_any) return std::vector<uint8_t>(n, 1);

        uint8_t type_ok[8]{};
        if (f.types.empty()) {
            std::memset(type_ok, 1, sizeof(type_ok));
        } else {
            for (auto t : f.types) {
                auto ti = static_cast<size_t>(t);
                if (ti < 8) type_ok[ti] = 1;
            }
        }

        std::vector<uint8_t> name_ok(names.items.size(), f.names.empty() ? 1 : 0);
        if (!f.names.empty()) {
            for (const auto& s : f.names) {
                uint32_t id = 0;
                if (names.find_id(s, id)) name_ok[id] = 1;
            }
        }
        std::vector<uint8_t> spec_ok(specs.items.size(), f.specs.empty() ? 1 : 0);
        if (!f.specs.empty()) {
            for (const auto& s : f.specs) {
                uint32_t id = 0;
                if (specs.find_id(s, id)) spec_ok[id] = 1;
            }
        }
        bool filter_color = !f.colors.empty() || f.missing_color;
        std::vector<uint8_t> color_ok(colors.items.size(), filter_color ? 0 : 1);
        if (filter_color) {
            if (f.missing_color) color_ok[0] = 1;
            for (const auto& s : f.colors) {
                uint32_t id = 0;
                if (colors.find_id(s, id)) color_ok[id] = 1;
            }
        }
        std::vector<uint8_t> code_ok(codes.items.size(), f.code.empty() ? 1 : 0);
        if (!f.code.empty()) {
            for (size_t i = 0; i < codes.items.size(); ++i) {
                if (contains_icase(codes.items[i], f.code)) code_ok[i] = 1;
            }
        }

        std::vector<uint8_t> mask(n, 0);
        for (size_t i = 0; i < n; ++i) {
            const auto& pk = prod_keys[i];
            if (pk.type < 8 && type_ok[pk.type] && name_ok[pk.name_id] &&
                spec_ok[pk.spec_id] && color_ok[pk.color_id] && code_ok[pk.code_id]) {
                mask[i] = 1;
            }
        }
        return mask;
    }

    std::vector<uint8_t> build_bucket_mask(const QueryFilter& f, bool require_valid_ps) const {
        int32_t si = date_to_int(f.start);
        int32_t ei = date_to_int(f.end);
        bool filter_ch = f.channel.has_value() && !f.channel->empty();
        uint32_t ch_id = 0;
        if (filter_ch && !channels.find_id(*f.channel, ch_id)) {
            return std::vector<uint8_t>(buckets.size(), 0);
        }
        bool filter_tw = f.township.has_value();
        bool tw_empty = filter_tw && (*f.township == StockService::UnknownTownshipLabel || f.township->empty());
        uint32_t tw_id = 0, empty_tw_id = 0;
        if (filter_tw) {
            if (tw_empty) {
                if (!townships.find_id("", empty_tw_id)) return std::vector<uint8_t>(buckets.size(), 0);
            } else if (!townships.find_id(*f.township, tw_id)) {
                return std::vector<uint8_t>(buckets.size(), 0);
            }
        }
        std::vector<uint8_t> mask(buckets.size(), 0);
        for (size_t i = 0; i < buckets.size(); ++i) {
            if (bucket_matches_filter(buckets[i], f, si, ei, filter_ch, ch_id,
                                      filter_tw, tw_empty, tw_id, empty_tw_id, require_valid_ps)) {
                mask[i] = 1;
            }
        }
        return mask;
    }
};

void StockService::destroy_ledger_index(LedgerIndex* p) noexcept {
    delete p;
}

StockService::LedgerIndex* StockService::ensure_ledger_index() const {
    int64_t dv = sql::scalar_int(db_, "PRAGMA data_version;");
    int tc = sqlite3_total_changes(db_);
    if (ledger_index_ && ledger_index_->data_version == dv &&
        ledger_index_->total_changes == tc &&
        ledger_index_->mutation_epoch == mutation_epoch_) {
        return ledger_index_.get();
    }

    int64_t line_count = sql::scalar_int(db_, "SELECT COUNT(*) FROM DocumentLine;");
    if (line_count < 1000) {
        ledger_index_.reset();
        return nullptr;
    }

    auto idx = std::unique_ptr<LedgerIndex, void(*)(LedgerIndex*)>(new LedgerIndex(), &destroy_ledger_index);
    idx->data_version = dv;
    idx->total_changes = tc;
    idx->mutation_epoch = mutation_epoch_;

    // 1. Load Documents in exact display order (OccurredAt DESC, Id DESC)
    std::unordered_map<LedgerIndex::DocBucket, uint32_t, LedgerIndex::BucketKeyHash, LedgerIndex::BucketKeyEq> bucket_map;
    std::unordered_map<std::string, uint32_t> doc_rank_map;
    {
        int64_t doc_count = sql::scalar_int(db_, "SELECT COUNT(*) FROM Document;");
        idx->docs.reserve(static_cast<size_t>(doc_count));
        doc_rank_map.reserve(static_cast<size_t>(doc_count) * 2 + 16);

        StmtGuard s(sql::prepare(db_,
            "SELECT Id,BusinessDate,Kind,Status,Channel,TownshipSnapshot,PartnerId "
            "FROM Document ORDER BY OccurredAt DESC, Id DESC"));
        while (sqlite3_step(s) == SQLITE_ROW) {
            const char* id_p = reinterpret_cast<const char*>(sqlite3_column_text(s, 0));
            int id_n = sqlite3_column_bytes(s, 0);
            std::string id(id_p ? id_p : "", static_cast<size_t>(id_n));

            const char* bd_p = reinterpret_cast<const char*>(sqlite3_column_text(s, 1));
            int bd_n = sqlite3_column_bytes(s, 1);

            const char* k_p = reinterpret_cast<const char*>(sqlite3_column_text(s, 2));
            int k_n = sqlite3_column_bytes(s, 2);
            DocumentKind dk = DocumentKind::Purchase;
            parse_document_kind(std::string_view(k_p ? k_p : "", static_cast<size_t>(k_n)), dk);

            const char* st_p = reinterpret_cast<const char*>(sqlite3_column_text(s, 3));
            int st_n = sqlite3_column_bytes(s, 3);
            RecordStatus rs = parse_record_status(std::string_view(st_p ? st_p : "", static_cast<size_t>(st_n)));

            const char* ch_p = reinterpret_cast<const char*>(sqlite3_column_text(s, 4));
            int ch_n = sqlite3_column_bytes(s, 4);

            const char* tw_p = reinterpret_cast<const char*>(sqlite3_column_text(s, 5));
            int tw_n = sqlite3_column_bytes(s, 5);

            int64_t pid = (sqlite3_column_type(s, 6) == SQLITE_NULL) ? -1 : sqlite3_column_int64(s, 6);

            LedgerIndex::DocBucket bk;
            bk.date_int = LedgerIndex::date_to_int(bd_p, bd_n);
            bk.kind = static_cast<uint8_t>(dk);
            bk.status = static_cast<uint8_t>(rs);
            bk.channel_id = idx->channels.intern(ch_p, ch_n);
            bk.township_id = idx->townships.intern(tw_p, tw_n);
            bk.partner_id = pid;

            uint32_t bid = 0;
            auto bit = bucket_map.find(bk);
            if (bit == bucket_map.end()) {
                bid = static_cast<uint32_t>(idx->buckets.size());
                idx->buckets.push_back(bk);
                bucket_map.emplace(bk, bid);
            } else {
                bid = bit->second;
            }

            uint32_t rank = static_cast<uint32_t>(idx->docs.size());
            doc_rank_map.emplace(id, rank);
            idx->docs.push_back({std::move(id), bid, false});
        }
    }

    // 2. Scan DocumentLine sequentially once to populate key_to_doc_ranks + rollup
    {
        std::unordered_map<LedgerIndex::ProdKey, uint32_t, LedgerIndex::ProdKeyHash, LedgerIndex::ProdKeyEq> pk_map;
        std::unordered_map<uint64_t, int64_t> rollup_map;
        rollup_map.reserve(4096);

        StmtGuard s(sql::prepare(db_,
            "SELECT DocumentId,Type,Name,Spec,Color,MaterialCode,Unit,Quantity FROM DocumentLine"));
        while (sqlite3_step(s) == SQLITE_ROW) {
            const char* did_p = reinterpret_cast<const char*>(sqlite3_column_text(s, 0));
            int did_n = sqlite3_column_bytes(s, 0);
            std::string did(did_p ? did_p : "", static_cast<size_t>(did_n));
            auto dit = doc_rank_map.find(did);
            if (dit == doc_rank_map.end()) continue;
            uint32_t rank = dit->second;
            idx->docs[rank].has_line = true;

            const char* tp_p = reinterpret_cast<const char*>(sqlite3_column_text(s, 1));
            int tp_n = sqlite3_column_bytes(s, 1);
            ProductType pt = ProductType::Unknown;
            parse_product_type(std::string_view(tp_p ? tp_p : "", static_cast<size_t>(tp_n)), pt);

            uint32_t name_id = idx->names.intern(reinterpret_cast<const char*>(sqlite3_column_text(s, 2)), sqlite3_column_bytes(s, 2));
            uint32_t spec_id = idx->specs.intern(reinterpret_cast<const char*>(sqlite3_column_text(s, 3)), sqlite3_column_bytes(s, 3));
            uint32_t color_id = 0;
            if (sqlite3_column_type(s, 4) != SQLITE_NULL) {
                color_id = idx->colors.intern(reinterpret_cast<const char*>(sqlite3_column_text(s, 4)), sqlite3_column_bytes(s, 4));
            }
            uint32_t code_id = idx->codes.intern(reinterpret_cast<const char*>(sqlite3_column_text(s, 5)), sqlite3_column_bytes(s, 5));
            uint32_t unit_id = idx->units.intern(reinterpret_cast<const char*>(sqlite3_column_text(s, 6)), sqlite3_column_bytes(s, 6));
            int64_t qty = sqlite3_column_int64(s, 7);

            LedgerIndex::ProdKey pk{static_cast<uint8_t>(pt), name_id, spec_id, color_id, code_id, unit_id};
            uint32_t pk_id = 0;
            auto pit = pk_map.find(pk);
            if (pit == pk_map.end()) {
                pk_id = static_cast<uint32_t>(idx->prod_keys.size());
                idx->prod_keys.push_back(pk);
                idx->key_to_doc_ranks.emplace_back();
                pk_map.emplace(pk, pk_id);
            } else {
                pk_id = pit->second;
            }
            idx->key_to_doc_ranks[pk_id].push_back(rank);

            uint64_t rkey = (static_cast<uint64_t>(idx->docs[rank].bucket_id) << 32) | pk_id;
            rollup_map[rkey] += qty;
        }

        // Deduplicate & sort doc_rank lists per prod_key
        for (auto& vec : idx->key_to_doc_ranks) {
            std::sort(vec.begin(), vec.end());
            vec.erase(std::unique(vec.begin(), vec.end()), vec.end());
            vec.shrink_to_fit();
        }
        idx->rollup.reserve(rollup_map.size());
        for (const auto& [rkey, qsum] : rollup_map) {
            idx->rollup.push_back({static_cast<uint32_t>(rkey >> 32), static_cast<uint32_t>(rkey & 0xFFFFFFFFu), qsum});
        }
    }

    ledger_index_ = std::move(idx);
    return ledger_index_.get();
}

StockService::BuiltWhere StockService::build_query_where(const QueryFilter& f) {
    if (f.start > f.end) throw BusinessException("开始日期不能晚于结束日期。");
    BuiltWhere w;
    w.args.emplace_back(f.start.to_iso());
    w.args.emplace_back(f.end.to_iso());
    w.doc_sql = "d.BusinessDate>=? AND d.BusinessDate<=?";
    if (!f.inventory) w.doc_sql += " AND d.Kind IN ('Purchase','Sale')";
    if (f.kind.has_value()) { w.doc_sql += " AND d.Kind=?"; w.args.emplace_back(to_string(*f.kind)); }
    if (f.channel.has_value() && !f.channel->empty()) { w.doc_sql += " AND d.Channel=?"; w.args.emplace_back(*f.channel); }
    if (f.township.has_value()) {
        if (*f.township == UnknownTownshipLabel || f.township->empty()) {
            w.doc_sql += " AND d.TownshipSnapshot=''";
        } else {
            w.doc_sql += " AND d.TownshipSnapshot=?";
            w.args.emplace_back(*f.township);
        }
    }
    if (f.partner_id.has_value()) { w.doc_sql += " AND d.PartnerId=?"; w.args.emplace_back(*f.partner_id); }
    if (f.status != StatusFilter::All) {
        w.doc_sql += " AND d.Status=?";
        w.args.emplace_back(f.status == StatusFilter::Valid ? "Valid" : "Voided");
    }

    w.has_product_filter = f.products.has_value() && (
        !f.products->types.empty() || !f.products->names.empty() ||
        !f.products->specs.empty() || !f.products->colors.empty() ||
        !f.products->code.empty() || f.products->missing_color);

    std::string line_cond = identity_where("l", f.products, w.args);
    std::string term = trim_utf8(f.search);
    if (!term.empty()) {
        w.has_search = true;
        // 5 line fields + 3 doc fields
        for (int i = 0; i < 8; ++i) w.args.emplace_back(term);
        std::string s_cond =
            "((instr(lower(l.Name),lower(?))>0 OR instr(lower(l.Spec),lower(?))>0 OR "
            "instr(lower(COALESCE(l.Color,'')),lower(?))>0 OR instr(lower(COALESCE(l.MaterialCode,'')),lower(?))>0 OR "
            "EXISTS(SELECT 1 FROM Product p WHERE p.Id=l.ProductId AND instr(lower(COALESCE(p.Alias,'')),lower(?))>0)) OR "
            "instr(lower(COALESCE(d.TownshipSnapshot,'')),lower(?))>0 OR "
            "instr(lower(COALESCE(d.PartnerNameSnapshot,'')),lower(?))>0 OR "
            "instr(lower(COALESCE(d.Reason,'')),lower(?))>0)";
        line_cond += " AND " + s_cond;
    }
    w.line_sql = line_cond;
    return w;
}

PageResult<Product> StockService::product_page(const std::optional<ProductFilter>& filter,
                                               std::string_view search, bool include_inactive,
                                               int page, int size) {
    if (page < 0 || size < 1 || size > 1000) throw BusinessException("分页范围无效。");
    std::lock_guard<std::recursive_mutex> lock(gate_);
    std::vector<std::variant<int64_t, std::string>> args;
    std::string where = identity_where("p", filter, args) + " AND " + product_search_where("p", search, args);
    if (!include_inactive) where += " AND p.Active=1";

    auto sql_args = to_sql_args(args);
    int64_t count = sql::scalar_int(db_, "SELECT COUNT(*) FROM Product p WHERE " + where, sql_args);
    sql_args.emplace_back(static_cast<int64_t>(size));
    sql_args.emplace_back(static_cast<int64_t>(page) * size);
    std::string q = std::string("SELECT ") + sql::kProductColumns +
                    " FROM Product p JOIN StockBalance b ON b.ProductId=p.Id WHERE " + where +
                    " ORDER BY p.Name,p.Spec,p.Id LIMIT ? OFFSET ?";
    StmtGuard s(sql::prepare(db_, q));
    sql::bind_all(s, sql_args);
    std::vector<Product> items;
    while (sqlite3_step(s) == SQLITE_ROW) items.push_back(sql::read_product(s));
    return {std::move(items), count};
}

PageResult<DocumentRecord> StockService::query_page(const QueryFilter& filter, int page, int size) {
    if (page < 0 || size < 1 || size > 1000) throw BusinessException("分页范围无效。");
    std::lock_guard<std::recursive_mutex> lock(gate_);

    // Build separate line-only args and doc-only args for optimal index driving
    if (filter.start > filter.end) throw BusinessException("开始日期不能晚于结束日期。");
    std::vector<std::variant<int64_t, std::string>> doc_args, line_args;
    doc_args.emplace_back(filter.start.to_iso());
    doc_args.emplace_back(filter.end.to_iso());
    std::string doc_sql = "d.BusinessDate>=? AND d.BusinessDate<=?";
    if (!filter.inventory) doc_sql += " AND d.Kind IN ('Purchase','Sale')";
    if (filter.kind.has_value()) { doc_sql += " AND d.Kind=?"; doc_args.emplace_back(to_string(*filter.kind)); }
    if (filter.channel.has_value() && !filter.channel->empty()) { doc_sql += " AND d.Channel=?"; doc_args.emplace_back(*filter.channel); }
    if (filter.township.has_value()) {
        if (*filter.township == UnknownTownshipLabel || filter.township->empty()) doc_sql += " AND d.TownshipSnapshot=''";
        else { doc_sql += " AND d.TownshipSnapshot=?"; doc_args.emplace_back(*filter.township); }
    }
    if (filter.partner_id.has_value()) { doc_sql += " AND d.PartnerId=?"; doc_args.emplace_back(*filter.partner_id); }
    if (filter.status != StatusFilter::All) {
        doc_sql += " AND d.Status=?";
        doc_args.emplace_back(filter.status == StatusFilter::Valid ? "Valid" : "Voided");
    }

    bool has_pf = filter.products.has_value() && (
        !filter.products->types.empty() || !filter.products->names.empty() ||
        !filter.products->specs.empty() || !filter.products->colors.empty() ||
        !filter.products->code.empty() || filter.products->missing_color);
    std::string term = trim_utf8(filter.search);
    bool has_search = !term.empty();

    std::string line_only = identity_where("l", filter.products, line_args);
    std::string line_with_doc = line_only;
    std::vector<std::variant<int64_t, std::string>> line_with_doc_args = line_args;
    if (has_search) {
        for (int i = 0; i < 8; ++i) line_with_doc_args.emplace_back(term);
        line_with_doc += " AND ((instr(lower(l.Name),lower(?))>0 OR instr(lower(l.Spec),lower(?))>0 OR "
                         "instr(lower(COALESCE(l.Color,'')),lower(?))>0 OR instr(lower(COALESCE(l.MaterialCode,'')),lower(?))>0 OR "
                         "EXISTS(SELECT 1 FROM Product p WHERE p.Id=l.ProductId AND instr(lower(COALESCE(p.Alias,'')),lower(?))>0)) OR "
                         "instr(lower(COALESCE(d.TownshipSnapshot,'')),lower(?))>0 OR "
                         "instr(lower(COALESCE(d.PartnerNameSnapshot,'')),lower(?))>0 OR "
                         "instr(lower(COALESCE(d.Reason,'')),lower(?))>0)";
    }

    int64_t count = 0;
    std::vector<std::string> ids;

    if (!has_search) {
        if (auto* idx = ensure_ledger_index()) {
            auto bmask = idx->build_bucket_mask(filter, false);
            size_t nd = idx->docs.size();
            std::vector<uint8_t> doc_ok(nd, 0);
            for (size_t i = 0; i < nd; ++i) {
                if (bmask[idx->docs[i].bucket_id] && idx->docs[i].has_line) doc_ok[i] = 1;
            }

            if (has_pf) {
                auto pmask = idx->build_pk_mask(filter.products);
                std::vector<uint8_t> matched(nd, 0);
                for (size_t k = 0; k < pmask.size(); ++k) {
                    if (!pmask[k]) continue;
                    for (uint32_t rank : idx->key_to_doc_ranks[k]) {
                        if (doc_ok[rank]) matched[rank] = 1;
                    }
                }
                int64_t skip = static_cast<int64_t>(page) * size;
                for (size_t i = 0; i < nd; ++i) {
                    if (!matched[i]) continue;
                    if (count >= skip && static_cast<int>(ids.size()) < size) {
                        ids.push_back(idx->docs[i].id);
                    }
                    ++count;
                }
            } else {
                int64_t skip = static_cast<int64_t>(page) * size;
                for (size_t i = 0; i < nd; ++i) {
                    if (!doc_ok[i]) continue;
                    if (count >= skip && static_cast<int>(ids.size()) < size) {
                        ids.push_back(idx->docs[i].id);
                    }
                    ++count;
                }
            }
            // Jump straight to batch fetch
            if (ids.empty()) return {{}, count};
            goto batch_fetch;
        }
    }

    if (has_pf && !has_search) {
        // Fast path: drive from covering index IX_Line_Filter(Type,Name,Spec,Color,MaterialCode,DocumentId)
        std::string matching_cte = "WITH MatchedDocs(DocId) AS (SELECT DISTINCT l.DocumentId FROM DocumentLine l WHERE " + line_only + ") ";
        std::vector<Arg> combined_args = to_sql_args(line_args);
        for (auto& a : to_sql_args(doc_args)) combined_args.push_back(std::move(a));

        count = sql::scalar_int(db_, matching_cte + "SELECT COUNT(*) FROM MatchedDocs m JOIN Document d ON d.Id=m.DocId WHERE " + doc_sql, combined_args);
        if (count > 0) {
            combined_args.emplace_back(static_cast<int64_t>(size));
            combined_args.emplace_back(static_cast<int64_t>(page) * size);
            StmtGuard s(sql::prepare(db_, matching_cte +
                "SELECT d.Id FROM MatchedDocs m JOIN Document d ON d.Id=m.DocId WHERE " + doc_sql +
                " ORDER BY d.OccurredAt DESC, d.Id DESC LIMIT ? OFFSET ?"));
            sql::bind_all(s, combined_args);
            while (sqlite3_step(s) == SQLITE_ROW) ids.push_back(sql::col_str(s, 0));
        }
    } else if (!has_pf && !has_search) {
        // Ultra-fast path: no line filter at all — query Document directly using IX_Document_Query!
        auto dargs = to_sql_args(doc_args);
        count = sql::scalar_int(db_, "SELECT COUNT(*) FROM Document d WHERE " + doc_sql +
            " AND EXISTS(SELECT 1 FROM DocumentLine l WHERE l.DocumentId=d.Id)", dargs);
        if (count > 0) {
            dargs.emplace_back(static_cast<int64_t>(size));
            dargs.emplace_back(static_cast<int64_t>(page) * size);
            StmtGuard s(sql::prepare(db_, "SELECT d.Id FROM Document d WHERE " + doc_sql +
                " AND EXISTS(SELECT 1 FROM DocumentLine l WHERE l.DocumentId=d.Id) "
                "ORDER BY d.OccurredAt DESC, d.Id DESC LIMIT ? OFFSET ?"));
            sql::bind_all(s, dargs);
            while (sqlite3_step(s) == SQLITE_ROW) ids.push_back(sql::col_str(s, 0));
        }
    } else {
        auto combined_args = to_sql_args(doc_args);
        for (auto& a : to_sql_args(line_with_doc_args)) combined_args.push_back(std::move(a));
        std::string where = doc_sql + " AND EXISTS(SELECT 1 FROM DocumentLine l WHERE l.DocumentId=d.Id AND " + line_with_doc + ")";
        count = sql::scalar_int(db_, "SELECT COUNT(*) FROM Document d WHERE " + where, combined_args);
        if (count > 0) {
            combined_args.emplace_back(static_cast<int64_t>(size));
            combined_args.emplace_back(static_cast<int64_t>(page) * size);
            StmtGuard s(sql::prepare(db_, "SELECT d.Id FROM Document d WHERE " + where +
                " ORDER BY d.OccurredAt DESC, d.Id DESC LIMIT ? OFFSET ?"));
            sql::bind_all(s, combined_args);
            while (sqlite3_step(s) == SQLITE_ROW) ids.push_back(sql::col_str(s, 0));
        }
    }

    if (ids.empty()) return {{}, count};

batch_fetch:
    // Batch fetch Documents, matching DocumentLines, and Attachments in 3 queries (no N+1!)
    std::string placeholders;
    std::vector<Arg> id_args;
    for (size_t i = 0; i < ids.size(); ++i) {
        if (i > 0) placeholders.push_back(',');
        placeholders.push_back('?');
        id_args.emplace_back(ids[i]);
    }

    std::unordered_map<std::string, DocumentRecord> doc_map;
    doc_map.reserve(ids.size());
    {
        StmtGuard s(sql::prepare(db_,
            "SELECT Id,Number,Kind,Channel,Status,BusinessDate,OccurredAt,OriginalId,VoidId,VoidAt,Reason,PartnerId,TownshipSnapshot,PartnerNameSnapshot "
            "FROM Document WHERE Id IN (" + placeholders + ")"));
        sql::bind_all(s, id_args);
        while (sqlite3_step(s) == SQLITE_ROW) {
            DocumentRecord doc;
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
            doc_map.emplace(doc.id, std::move(doc));
        }
    }
    {
        std::vector<Arg> line_batch_args = id_args;
        std::string lq;
        if (!has_search) {
            if (has_pf) {
                for (auto& a : to_sql_args(line_args)) line_batch_args.push_back(std::move(a));
            }
            lq = std::string("SELECT l.DocumentId,") + sql::kLineColumns +
                 " FROM DocumentLine l INDEXED BY UX_Line_Order WHERE l.DocumentId IN (" + placeholders + ")" +
                 (has_pf ? (" AND " + line_only) : "") +
                 " ORDER BY l.DocumentId, l.LineOrder";
        } else {
            for (auto& a : to_sql_args(line_with_doc_args)) line_batch_args.push_back(std::move(a));
            lq = std::string("SELECT l.DocumentId,") + sql::kLineColumns +
                 " FROM DocumentLine l INDEXED BY UX_Line_Order JOIN Document d ON d.Id=l.DocumentId WHERE l.DocumentId IN (" + placeholders + ") AND " +
                 line_with_doc + " ORDER BY l.DocumentId, l.LineOrder";
        }
        StmtGuard s(sql::prepare(db_, lq));
        sql::bind_all(s, line_batch_args);
        while (sqlite3_step(s) == SQLITE_ROW) {
            std::string did = sql::col_str(s, 0);
            DocumentLine l;
            l.product_id = sqlite3_column_int64(s, 1);
            l.name = sql::col_str(s, 2);
            l.spec = sql::col_str(s, 3);
            l.unit = sql::col_str(s, 4);
            l.quantity = sqlite3_column_int64(s, 5);
            l.warehouse_delta = sqlite3_column_int64(s, 6);
            l.store_delta = sqlite3_column_int64(s, 7);
            l.line_order = static_cast<int>(sqlite3_column_int64(s, 8));
            l.photo_order = static_cast<int>(sqlite3_column_int64(s, 9));
            l.original_order = sql::col_str(s, 10);
            parse_product_type(sql::col_str(s, 11), l.type);
            l.color = sql::col_opt(s, 12);
            l.material_code = sql::col_opt(s, 13);
            l.marker = sql::col_str(s, 14);
            l.raw_unit = sql::col_str(s, 15);
            l.raw_name = sql::col_str(s, 16);
            l.review_note = sql::col_str(s, 17);
            if (auto it = doc_map.find(did); it != doc_map.end()) it->second.lines.push_back(std::move(l));
        }
    }
    {
        StmtGuard s(sql::prepare(db_, "SELECT DocumentId,Path FROM Attachment WHERE DocumentId IN (" + placeholders + ") ORDER BY Id"));
        sql::bind_all(s, id_args);
        while (sqlite3_step(s) == SQLITE_ROW) {
            std::string did = sql::col_str(s, 0);
            if (auto it = doc_map.find(did); it != doc_map.end()) it->second.attachments.push_back(sql::col_str(s, 1));
        }
    }

    std::vector<DocumentRecord> ordered;
    ordered.reserve(ids.size());
    for (const auto& id : ids) {
        if (auto it = doc_map.find(id); it != doc_map.end()) ordered.push_back(std::move(it->second));
    }
    return {std::move(ordered), count};
}

std::vector<DocumentRecord> StockService::query(const QueryFilter& filter) {
    std::vector<DocumentRecord> out;
    int page = 0;
    while (true) {
        auto batch = query_page(filter, page++, 1000);
        for (auto& d : batch.items) out.push_back(std::move(d));
        if (static_cast<int64_t>(out.size()) >= batch.count || batch.items.empty()) break;
    }
    return out;
}

std::vector<SummaryRow> StockService::summarize(const GroupFields& fields,
                                                const std::optional<ProductFilter>& products,
                                                std::string_view search,
                                                const std::optional<QueryFilter>& ledger,
                                                std::atomic<bool>* cancel_flag) {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    std::string alias = ledger.has_value() ? "l" : "p";
    std::string name_e = fields.name ? (alias + ".Name") : "''";
    std::string spec_e = fields.spec ? (alias + ".Spec") : "''";
    std::string color_e = fields.color ? ("COALESCE(" + alias + ".Color,'未记录')") : "''";
    std::string group = name_e + "," + spec_e + "," + color_e + "," + alias + ".Type," + alias + ".Unit";

    std::string q;
    std::vector<Arg> args;
    if (!ledger.has_value()) {
        std::vector<std::variant<int64_t, std::string>> raw_args;
        std::string where = identity_where("p", products, raw_args) + " AND " + product_search_where("p", search, raw_args);
        args = to_sql_args(raw_args);
        q = "SELECT " + group + ",SUM(b.Warehouse),SUM(b.Store),0,'','' FROM Product p JOIN StockBalance b ON b.ProductId=p.Id WHERE " +
            where + " GROUP BY " + group;
    } else {
        bool has_search = !trim_utf8(ledger->search).empty();
        if (!has_search) {
            if (auto* idx = ensure_ledger_index()) {
                if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
                    throw OperationCancelledException();
                }
                auto bmask = idx->build_bucket_mask(*ledger, true);
                auto pmask = idx->build_pk_mask(ledger->products);

                struct SumKey {
                    uint8_t type = 0;
                    uint8_t kind = 0;
                    uint32_t name_id = 0;
                    uint32_t spec_id = 0;
                    uint32_t color_id = 0;
                    uint32_t unit_id = 0;
                    uint32_t channel_id = 0;
                    bool operator==(const SumKey& o) const noexcept {
                        return type == o.type && kind == o.kind && name_id == o.name_id &&
                               spec_id == o.spec_id && color_id == o.color_id &&
                               unit_id == o.unit_id && channel_id == o.channel_id;
                    }
                };
                struct SumKeyHash {
                    size_t operator()(const SumKey& k) const noexcept {
                        uint64_t h = (static_cast<uint64_t>(k.type) << 8) | k.kind;
                        h = h * 0x9e3779b97f4a7c15ULL ^ (static_cast<uint64_t>(k.name_id) * 0xbf58476d1ce4e5b9ULL);
                        h ^= static_cast<uint64_t>(k.spec_id) * 0x94d049bb133111ebULL;
                        h ^= static_cast<uint64_t>(k.color_id) * 0x2545f4914f6cdd1dULL;
                        h ^= static_cast<uint64_t>(k.unit_id) * 0x517cc1b727220a95ULL;
                        h ^= static_cast<uint64_t>(k.channel_id) * 0xd6e8feb86659fd93ULL;
                        return static_cast<size_t>(h ^ (h >> 32));
                    }
                };
                std::unordered_map<SumKey, int64_t, SumKeyHash> agg;
                agg.reserve(64);

                for (const auto& re : idx->rollup) {
                    if (!bmask[re.bucket_id] || !pmask[re.prod_key]) continue;
                    const auto& b = idx->buckets[re.bucket_id];
                    const auto& pk = idx->prod_keys[re.prod_key];
                    SumKey sk{
                        pk.type, b.kind,
                        fields.name ? pk.name_id : UINT32_MAX,
                        fields.spec ? pk.spec_id : UINT32_MAX,
                        fields.color ? pk.color_id : UINT32_MAX,
                        pk.unit_id, b.channel_id
                    };
                    agg[sk] += re.quantity;
                }

                std::vector<SummaryRow> out;
                out.reserve(agg.size());
                for (const auto& [sk, qsum] : agg) {
                    SummaryRow r;
                    r.name = (fields.name && sk.name_id != UINT32_MAX) ? idx->names.get(sk.name_id) : "";
                    r.spec = (fields.spec && sk.spec_id != UINT32_MAX) ? idx->specs.get(sk.spec_id) : "";
                    if (fields.color) {
                        r.color = (sk.color_id == 0) ? "未记录" : idx->colors.get(sk.color_id);
                    }
                    r.type = static_cast<ProductType>(sk.type);
                    r.unit = idx->units.get(sk.unit_id);
                    r.quantity = qsum;
                    r.kind = to_string(static_cast<DocumentKind>(sk.kind));
                    r.channel = idx->channels.get(sk.channel_id);
                    out.push_back(std::move(r));
                }
                return out;
            }
        }
        auto w = build_query_where(*ledger);
        args = to_sql_args(w.args);
        if (w.has_product_filter && !w.has_search) {
            // Optimal join order: drive from IX_Line_Filter into Document PK
            q = "SELECT " + group + ",0,0,SUM(l.Quantity),d.Kind,d.Channel FROM DocumentLine l "
                "JOIN Document d ON d.Id=l.DocumentId WHERE " + w.line_sql + " AND " + w.doc_sql +
                " AND d.Status='Valid' AND d.Kind IN ('Purchase','Sale') GROUP BY " + group + ",d.Kind,d.Channel";
            // Re-order args: line args first, then doc args
            std::vector<std::variant<int64_t, std::string>> line_a, doc_a;
            doc_a.emplace_back(ledger->start.to_iso());
            doc_a.emplace_back(ledger->end.to_iso());
            if (ledger->kind.has_value()) doc_a.emplace_back(to_string(*ledger->kind));
            if (ledger->channel.has_value() && !ledger->channel->empty()) doc_a.emplace_back(*ledger->channel);
            if (ledger->township.has_value() && *ledger->township != UnknownTownshipLabel && !ledger->township->empty())
                doc_a.emplace_back(*ledger->township);
            if (ledger->partner_id.has_value()) doc_a.emplace_back(*ledger->partner_id);
            if (ledger->status != StatusFilter::All)
                doc_a.emplace_back(ledger->status == StatusFilter::Valid ? "Valid" : "Voided");
            (void)identity_where("l", ledger->products, line_a);
            args.clear();
            for (auto& a : to_sql_args(line_a)) args.push_back(std::move(a));
            for (auto& a : to_sql_args(doc_a)) args.push_back(std::move(a));
        } else {
            q = "SELECT " + group + ",0,0,SUM(l.Quantity),d.Kind,d.Channel FROM Document d "
                "JOIN DocumentLine l ON l.DocumentId=d.Id WHERE " + w.doc_sql + " AND " + w.line_sql +
                " AND d.Status='Valid' AND d.Kind IN ('Purchase','Sale') GROUP BY " + group + ",d.Kind,d.Channel";
        }
    }

    StmtGuard s(sql::prepare(db_, q));
    sql::bind_all(s, args);
    std::vector<SummaryRow> out;
    while (true) {
        if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
            sqlite3_interrupt(db_);
            throw OperationCancelledException();
        }
        int rc = sqlite3_step(s);
        if (rc == SQLITE_DONE) break;
        if (rc != SQLITE_ROW) throw sql::SqliteError(rc, sqlite3_errmsg(db_));
        SummaryRow r;
        r.name = sql::col_str(s, 0);
        r.spec = sql::col_str(s, 1);
        r.color = sql::col_str(s, 2);
        parse_product_type(sql::col_str(s, 3), r.type);
        r.unit = sql::col_str(s, 4);
        r.warehouse = sqlite3_column_int64(s, 5);
        r.store = sqlite3_column_int64(s, 6);
        r.quantity = sqlite3_column_int64(s, 7);
        r.kind = sql::col_str(s, 8);
        r.channel = sql::col_str(s, 9);
        out.push_back(std::move(r));
    }
    return out;
}

void StockService::stream_ledger_rows(const QueryFilter& filter,
                                      const std::function<void(sqlite3_stmt*)>& cb,
                                      std::atomic<bool>* cancel_flag) {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    auto w = build_query_where(filter);
    std::string q;
    std::vector<Arg> args;
    if (!w.has_product_filter && !w.has_search) {
        q = std::string("WITH SortedDocs AS MATERIALIZED (") +
            "SELECT Id,Number,OccurredAt,Kind,Channel,Status,COALESCE(VoidAt,'') AS VoidAt,Reason,TownshipSnapshot,PartnerNameSnapshot "
            "FROM Document d WHERE " + w.doc_sql + " ORDER BY d.OccurredAt DESC, d.Id DESC) "
            "SELECT " + sql::kLineColumns +
            ",d.Number,d.OccurredAt,d.Kind,d.Channel,d.Status,d.VoidAt,d.Reason,d.TownshipSnapshot,d.PartnerNameSnapshot,d.Id "
            "FROM SortedDocs d CROSS JOIN DocumentLine l ON l.DocumentId=d.Id";
        args = to_sql_args(w.args);
    } else {
        q = std::string("SELECT ") + sql::kLineColumns +
            ",d.Number,d.OccurredAt,d.Kind,d.Channel,d.Status,COALESCE(d.VoidAt,''),d.Reason,d.TownshipSnapshot,d.PartnerNameSnapshot,d.Id "
            "FROM Document d JOIN DocumentLine l ON l.DocumentId=d.Id WHERE " +
            w.doc_sql + " AND " + w.line_sql +
            " ORDER BY d.OccurredAt DESC, d.Id DESC, l.LineOrder";
        args = to_sql_args(w.args);
    }
    TxGuard tx(db_, false);
    StmtGuard s(sql::prepare(db_, q));
    sql::bind_all(s, args);
    int row_idx = 0;
    while (true) {
        if (cancel_flag && ((++row_idx & 63) == 0) && cancel_flag->load(std::memory_order_relaxed)) {
            sqlite3_interrupt(db_);
            throw OperationCancelledException();
        }
        int rc = sqlite3_step(s);
        if (rc == SQLITE_DONE) break;
        if (rc != SQLITE_ROW) {
            if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) throw OperationCancelledException();
            throw sql::SqliteError(rc, sqlite3_errmsg(db_));
        }
        cb(s);
    }
}

void StockService::stream_inventory_rows(const std::optional<ProductFilter>& filter,
                                         std::string_view search,
                                         const std::function<void(sqlite3_stmt*)>& cb,
                                         std::atomic<bool>* cancel_flag) {
    std::lock_guard<std::recursive_mutex> lock(gate_);
    std::vector<std::variant<int64_t, std::string>> raw_args;
    std::string where = identity_where("p", filter, raw_args) + " AND " + product_search_where("p", search, raw_args);
    std::string q = std::string("SELECT ") + sql::kProductColumns +
                    " FROM Product p JOIN StockBalance b ON b.ProductId=p.Id WHERE " + where +
                    " ORDER BY p.Name,p.Spec,p.Id";
    StmtGuard s(sql::prepare(db_, q));
    sql::bind_all(s, to_sql_args(raw_args));
    int row_idx = 0;
    while (true) {
        if (cancel_flag && ((++row_idx & 63) == 0) && cancel_flag->load(std::memory_order_relaxed)) {
            sqlite3_interrupt(db_);
            throw OperationCancelledException();
        }
        int rc = sqlite3_step(s);
        if (rc == SQLITE_DONE) break;
        if (rc != SQLITE_ROW) throw sql::SqliteError(rc, sqlite3_errmsg(db_));
        cb(s);
    }
}

std::vector<WholesaleTownshipSummary> StockService::summarize_wholesale_by_township(
    DateOnly start, DateOnly end, std::string_view search,
    const std::optional<ProductFilter>& products,
    const std::optional<std::string>& township) {
    QueryFilter f;
    f.start = start;
    f.end = end;
    f.kind = DocumentKind::Sale;
    f.channel = std::string("批发");
    f.search = std::string(search);
    f.status = StatusFilter::Valid;
    f.inventory = false;
    f.products = products;
    f.township = township;

    std::lock_guard<std::recursive_mutex> lock(gate_);
    auto w = build_query_where(f);
    std::string q = "SELECT d.Id, d.BusinessDate, d.PartnerId, d.TownshipSnapshot, d.PartnerNameSnapshot, l.Type, l.Quantity "
                    "FROM Document d JOIN DocumentLine l ON l.DocumentId=d.Id WHERE " +
                    w.doc_sql + " AND " + w.line_sql;
    StmtGuard s(sql::prepare(db_, q));
    sql::bind_all(s, to_sql_args(w.args));

    struct StoreAgg {
        std::optional<int64_t> partner_id;
        std::string store_name;
        std::set<std::string> docs;
        int64_t veh = 0, bat = 0, chg = 0, acc = 0, total = 0;
        DateOnly last_date{1, 1, 1};
    };
    struct TownshipAgg {
        std::set<std::string> docs;
        std::map<std::pair<std::optional<int64_t>, std::string>, StoreAgg> stores;
        int64_t veh = 0, bat = 0, chg = 0, acc = 0, total = 0;
        DateOnly last_date{1, 1, 1};
    };
    std::map<std::string, TownshipAgg> groups;

    while (sqlite3_step(s) == SQLITE_ROW) {
        std::string doc_id = sql::col_str(s, 0);
        DateOnly dt = DateOnly::parse_or_min(sql::col_str(s, 1));
        std::optional<int64_t> pid;
        if (sqlite3_column_type(s, 2) != SQLITE_NULL) pid = sqlite3_column_int64(s, 2);
        std::string tw = trim_utf8(sql::col_str(s, 3));
        if (tw.empty()) tw = UnknownTownshipLabel;
        std::string sn = trim_utf8(sql::col_str(s, 4));
        ProductType pt = ProductType::Unknown;
        parse_product_type(sql::col_str(s, 5), pt);
        int64_t qty = sqlite3_column_int64(s, 6);

        auto& tg = groups[tw];
        tg.docs.insert(doc_id);
        tg.total += qty;
        if (dt > tg.last_date) tg.last_date = dt;
        if (pt == ProductType::Vehicle) tg.veh += qty;
        else if (pt == ProductType::Battery) tg.bat += qty;
        else if (pt == ProductType::Charger) tg.chg += qty;
        else tg.acc += qty;

        auto& sg = tg.stores[{pid, sn}];
        sg.partner_id = pid;
        sg.store_name = sn;
        sg.docs.insert(doc_id);
        sg.total += qty;
        if (dt > sg.last_date) sg.last_date = dt;
        if (pt == ProductType::Vehicle) sg.veh += qty;
        else if (pt == ProductType::Battery) sg.bat += qty;
        else if (pt == ProductType::Charger) sg.chg += qty;
        else sg.acc += qty;
    }

    std::vector<WholesaleTownshipSummary> out;
    for (auto& [tw, tg] : groups) {
        WholesaleTownshipSummary ts;
        ts.township = tw;
        ts.document_count = static_cast<int64_t>(tg.docs.size());
        ts.store_count = static_cast<int>(tg.stores.size());
        ts.vehicle_count = tg.veh;
        ts.battery_count = tg.bat;
        ts.charger_count = tg.chg;
        ts.accessory_count = tg.acc;
        ts.total_quantity = tg.total;
        ts.last_date = tg.last_date;
        for (auto& [_, sg] : tg.stores) {
            ts.stores.push_back({
                sg.partner_id, tw, sg.store_name, static_cast<int64_t>(sg.docs.size()),
                sg.veh, sg.bat, sg.chg, sg.acc, sg.total, sg.last_date
            });
        }
        std::sort(ts.stores.begin(), ts.stores.end(), [](const auto& a, const auto& b) {
            if (a.total_quantity != b.total_quantity) return a.total_quantity > b.total_quantity;
            if (a.document_count != b.document_count) return a.document_count > b.document_count;
            return a.store_display() < b.store_display();
        });
        out.push_back(std::move(ts));
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
        if (a.total_quantity != b.total_quantity) return a.total_quantity > b.total_quantity;
        if (a.document_count != b.document_count) return a.document_count > b.document_count;
        return a.township < b.township;
    });
    return out;
}

std::vector<WholesalePartner> StockService::list_dormant_partners(DateOnly start, DateOnly end) {
    if (start > end) throw BusinessException("开始日期不能晚于结束日期。");
    std::lock_guard<std::recursive_mutex> lock(gate_);
    StmtGuard s(sql::prepare(db_, R"SQL(
        SELECT Id,Township,StoreName,Contact,Note,Active,LastUsed FROM WholesalePartner p
        WHERE p.Active=1
          AND NOT EXISTS(
              SELECT 1 FROM Document d
              WHERE d.PartnerId=p.Id AND d.Kind='Sale' AND d.Channel='批发' AND d.Status='Valid'
                AND d.BusinessDate>=? AND d.BusinessDate<=?
          )
        ORDER BY p.LastUsed ASC, p.Township, p.StoreName, p.Id
    )SQL"));
    sql::bind_all(s, {Arg{start.to_iso()}, Arg{end.to_iso()}});
    std::vector<WholesalePartner> out;
    while (sqlite3_step(s) == SQLITE_ROW) {
        out.push_back({
            sqlite3_column_int64(s, 0), sql::col_str(s, 1), sql::col_str(s, 2),
            sql::col_str(s, 3), sql::col_str(s, 4), sqlite3_column_int64(s, 5) != 0, sql::col_str(s, 6)
        });
    }
    return out;
}

} // namespace lsm
