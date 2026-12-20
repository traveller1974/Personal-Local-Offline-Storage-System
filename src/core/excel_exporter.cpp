#include "core/excel_exporter.h"
#include "core/json.h"
#include "core/zip_codec.h"
#include <winsqlite/winsqlite3.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <charconv>
#include <cstring>

namespace lsm {

namespace ExcelExporter {

const std::vector<std::string>& ledger_columns() {
    static const std::vector<std::string> cols = {
        "单据编号","发生时间","业务类型","渠道","货品名称","规格","单位","数量","状态",
        "作废时间","作废原因","类型","颜色","物料编码","标识","行序","照片序号","原单序号",
        "原始单位","原始名称","核对说明","批发乡镇","批发门店"
    };
    return cols;
}

const std::vector<std::string>& inventory_columns() {
    static const std::vector<std::string> cols = {
        "货品名称","规格","类型","颜色","物料编码","单位","仓库","店面","合计","资料状态"
    };
    return cols;
}

namespace {

constexpr const char* kSheetNs = "http://schemas.openxmlformats.org/spreadsheetml/2006/main";
constexpr size_t kXmlFlushSize = 512 * 1024;
constexpr int kMaxRowsPerSheet = 1048576;

// Fast flat open-addressed shared string table (zero per-string heap allocations)
struct SharedStringTable {
    struct Entry {
        uint32_t offset = 0;
        uint32_t len = 0;
    };
    std::string arena;
    std::vector<Entry> entries;
    std::vector<uint32_t> buckets; // stores id + 1, 0 = empty
    std::vector<uint64_t> hashes;
    uint64_t total_refs = 0;

    SharedStringTable() {
        arena.reserve(64 * 1024);
        entries.reserve(2048);
        hashes.reserve(2048);
        buckets.assign(4096, 0);
    }

    static uint64_t fnv1a(const char* s, size_t n) noexcept {
        uint64_t h = 14695981039346656037ULL;
        for (size_t i = 0; i < n; ++i) {
            h ^= static_cast<unsigned char>(s[i]);
            h *= 1099511628211ULL;
        }
        return h;
    }

    void rehash(size_t new_cap) {
        buckets.assign(new_cap, 0);
        size_t mask = new_cap - 1;
        for (size_t i = 0; i < entries.size(); ++i) {
            size_t slot = static_cast<size_t>(hashes[i]) & mask;
            while (buckets[slot] != 0) slot = (slot + 1) & mask;
            buckets[slot] = static_cast<uint32_t>(i + 1);
        }
    }

    uint32_t intern(const char* s, size_t n) {
        if (n > 32767) {
            n = 32767;
            while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
        }
        ++total_refs;
        uint64_t h = fnv1a(s, n);
        size_t mask = buckets.size() - 1;
        size_t slot = static_cast<size_t>(h) & mask;
        while (buckets[slot] != 0) {
            uint32_t id = buckets[slot] - 1;
            const auto& e = entries[id];
            if (hashes[id] == h && e.len == n && (n == 0 || std::memcmp(arena.data() + e.offset, s, n) == 0)) {
                return id;
            }
            slot = (slot + 1) & mask;
        }
        if ((entries.size() + 1) * 10 >= buckets.size() * 7) {
            rehash(buckets.size() * 2);
            mask = buckets.size() - 1;
            slot = static_cast<size_t>(h) & mask;
            while (buckets[slot] != 0) slot = (slot + 1) & mask;
        }
        uint32_t id = static_cast<uint32_t>(entries.size());
        uint32_t off = static_cast<uint32_t>(arena.size());
        arena.append(s, n);
        entries.push_back({off, static_cast<uint32_t>(n)});
        hashes.push_back(h);
        buckets[slot] = id + 1;
        return id;
    }

    uint32_t intern(std::string_view sv) { return intern(sv.data(), sv.size()); }

    void write_xml(ZipWriter& zw) const {
        zw.begin_entry("xl/sharedStrings.xml", true);
        std::string buf;
        buf.reserve(kXmlFlushSize + 4096);
        buf += "<?xml version=\"1.0\" encoding=\"UTF-8\"?><sst xmlns=\"";
        buf += kSheetNs;
        buf += "\" count=\"" + std::to_string(total_refs) + "\" uniqueCount=\"" + std::to_string(entries.size()) + "\">";
        for (const auto& e : entries) {
            const char* s = arena.data() + e.offset;
            size_t n = e.len;
            bool preserve = (n > 0 && (s[0] == ' ' || s[n - 1] == ' ' || s[0] == '\t' || s[n - 1] == '\t' || s[0] == '\n' || s[n - 1] == '\n'));
            buf += preserve ? "<si><t xml:space=\"preserve\">" : "<si><t>";
            size_t run = 0;
            for (size_t i = 0; i < n; ++i) {
                unsigned char c = static_cast<unsigned char>(s[i]);
                if (c == '<') {
                    if (i > run) buf.append(s + run, i - run);
                    buf.append("&lt;", 4);
                    run = i + 1;
                } else if (c == '>') {
                    if (i > run) buf.append(s + run, i - run);
                    buf.append("&gt;", 4);
                    run = i + 1;
                } else if (c == '&') {
                    if (i > run) buf.append(s + run, i - run);
                    buf.append("&amp;", 5);
                    run = i + 1;
                } else if (c < 0x20 && c != '\t' && c != '\n' && c != '\r') {
                    if (i > run) buf.append(s + run, i - run);
                    run = i + 1;
                }
            }
            if (n > run) buf.append(s + run, n - run);
            buf += "</t></si>";
            if (buf.size() >= kXmlFlushSize) {
                zw.write_entry_str(buf);
                buf.clear();
            }
        }
        buf += "</sst>";
        if (!buf.empty()) zw.write_entry_str(buf);
        zw.end_entry();
    }
};

std::vector<int> resolve_column_indices(const std::vector<std::string>& defaults, const std::vector<std::string>& selected) {
    const auto& cols = selected.empty() ? defaults : selected;
    std::vector<int> indices;
    indices.reserve(cols.size());
    for (const auto& c : cols) {
        auto it = std::find(defaults.begin(), defaults.end(), c);
        if (it == defaults.end()) throw BusinessException("请选择有效且不重复的导出列。");
        int idx = static_cast<int>(it - defaults.begin());
        if (std::find(indices.begin(), indices.end(), idx) != indices.end()) {
            throw BusinessException("请选择有效且不重复的导出列。");
        }
        indices.push_back(idx);
    }
    return indices;
}

// Precompute Excel column letters A..Z, AA..AZ...
const char* col_letter(int col1, char buf[8], int& len_out) noexcept {
    int n = col1;
    char tmp[8];
    int i = 0;
    while (n > 0) {
        --n;
        tmp[i++] = static_cast<char>('A' + (n % 26));
        n /= 26;
    }
    for (int j = 0; j < i; ++j) buf[j] = tmp[i - 1 - j];
    len_out = i;
    return buf;
}

struct XmlStream {
    ZipWriter& zw;
    SharedStringTable* sst = nullptr;
    std::vector<char> storage;
    char* cur = nullptr;
    char* flush_at = nullptr;

    explicit XmlStream(ZipWriter& z, SharedStringTable* s = nullptr) : zw(z), sst(s) {
        storage.resize(kXmlFlushSize + 16384);
        cur = storage.data();
        flush_at = storage.data() + kXmlFlushSize;
    }

    void flush_if_needed() {
        if (cur >= flush_at) {
            zw.write_entry_data(reinterpret_cast<const uint8_t*>(storage.data()), static_cast<size_t>(cur - storage.data()));
            cur = storage.data();
        }
    }
    void flush_all() {
        if (cur > storage.data()) {
            zw.write_entry_data(reinterpret_cast<const uint8_t*>(storage.data()), static_cast<size_t>(cur - storage.data()));
            cur = storage.data();
        }
    }

    void ensure(size_t extra) {
        size_t used = static_cast<size_t>(cur - storage.data());
        if (used + extra > storage.size()) {
            flush_all();
            if (extra > storage.size()) {
                storage.resize(extra + 16384);
                cur = storage.data();
                flush_at = storage.data() + kXmlFlushSize;
            }
        }
    }

    void raw(const char* s, size_t n) {
        ensure(n);
        std::memcpy(cur, s, n);
        cur += n;
    }
    void raw(std::string_view s) { raw(s.data(), s.size()); }

    void int_text(int64_t v) {
        ensure(24);
        auto r = std::to_chars(cur, cur + 24, v);
        cur = r.ptr;
    }

    void escaped_utf8(const char* s, size_t n) {
        // Truncate safely at 32767 bytes (UTF-8 boundary) for Excel cell limit
        if (n > 32767) {
            n = 32767;
            while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
        }
        ensure(n * 5 + 8);
        for (size_t i = 0; i < n; ++i) {
            unsigned char c = static_cast<unsigned char>(s[i]);
            if (c == '<') {
                std::memcpy(cur, "&lt;", 4); cur += 4;
            } else if (c == '>') {
                std::memcpy(cur, "&gt;", 4); cur += 4;
            } else if (c == '&') {
                std::memcpy(cur, "&amp;", 5); cur += 5;
            } else if (c < 0x20 && c != '\t' && c != '\n' && c != '\r') {
                // Strip invalid XML 1.0 control chars
            } else {
                *cur++ = static_cast<char>(c);
            }
        }
    }

    // Header cell writers (explicit coordinate r="A1" etc.)
    void cell_ref(const char* col_str, int col_len, int row) {
        raw("<c r=\"", 6);
        raw(col_str, static_cast<size_t>(col_len));
        int_text(row);
    }

    void cell_str(const char* col_str, int col_len, int row, const char* s, size_t n) {
        if (n == 0) {
            cell_ref(col_str, col_len, row);
            raw("\"/>", 3);
            return;
        }
        if (sst) {
            cell_ref(col_str, col_len, row);
            raw("\" t=\"s\"><v>");
            int_text(sst->intern(s, n));
            raw("</v></c>");
            return;
        }
        cell_ref(col_str, col_len, row);
        raw("\" t=\"inlineStr\"><is><t xml:space=\"preserve\">");
        escaped_utf8(s, n);
        raw("</t></is></c>");
    }

    void cell_str(const char* col_str, int col_len, int row, std::string_view sv) {
        cell_str(col_str, col_len, row, sv.data(), sv.size());
    }

    void cell_num(const char* col_str, int col_len, int row, int64_t val) {
        cell_ref(col_str, col_len, row);
        raw("\"><v>", 5);
        int_text(val);
        raw("</v></c>", 8);
    }

    // Compact OOXML data-row cell writers (ECMA-376 §18.3.1.4: c/@r is optional for sequential cells)
    void cell_ss_fast(uint32_t id) {
        ensure(32);
        std::memcpy(cur, "<c t=\"s\"><v>", 12); cur += 12;
        auto r = std::to_chars(cur, cur + 12, id);
        cur = r.ptr;
        std::memcpy(cur, "</v></c>", 8); cur += 8;
    }

    void cell_empty_fast() {
        ensure(4);
        std::memcpy(cur, "<c/>", 4); cur += 4;
    }

    void cell_num_fast(int64_t val) {
        ensure(40);
        std::memcpy(cur, "<c><v>", 6); cur += 6;
        auto r = std::to_chars(cur, cur + 24, val);
        cur = r.ptr;
        std::memcpy(cur, "</v></c>", 8); cur += 8;
    }

    void cell_str_fast(const char* s, int n) {
        if (!s || n <= 0) {
            cell_empty_fast();
            return;
        }
        cell_ss_fast(sst->intern(s, static_cast<size_t>(n)));
    }

    void open_sheet(const std::vector<std::string>& headers, const std::vector<int>& col_indices) {
        raw("<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
            "<worksheet xmlns=\"");
        raw(kSheetNs);
        raw("\"><sheetViews><sheetView workbookViewId=\"0\">"
            "<pane ySplit=\"1\" topLeftCell=\"A2\" state=\"frozen\"/></sheetView></sheetViews><sheetData>");
        raw("<row r=\"1\">");
        for (size_t i = 0; i < col_indices.size(); ++i) {
            char cb[8]; int cl = 0;
            col_letter(static_cast<int>(i + 1), cb, cl);
            cell_str(cb, cl, 1, headers[static_cast<size_t>(col_indices[i])]);
        }
        raw("</row>");
    }

    void close_sheet(int col_count, int last_row) {
        raw("</sheetData><autoFilter ref=\"A1:");
        char cb[8]; int cl = 0;
        col_letter(col_count, cb, cl);
        raw(cb, static_cast<size_t>(cl));
        int_text(last_row);
        raw("\"/></worksheet>");
        flush_all();
    }
};

const char* type_name_cstr(const char* raw, int len, size_t& out_len) noexcept {
    if (len == 7 && std::memcmp(raw, "Vehicle", 7) == 0) { out_len = 6; return "成车"; }
    if (len == 7 && std::memcmp(raw, "Battery", 7) == 0) { out_len = 6; return "电池"; }
    if (len == 7 && std::memcmp(raw, "Charger", 7) == 0) { out_len = 9; return "充电器"; }
    if (len == 9 && std::memcmp(raw, "Accessory", 9) == 0) { out_len = 6; return "附件"; }
    out_len = 9; return "未记录";
}

const char* type_name_rule_cstr(const char* raw, int len, size_t& out_len) noexcept {
    if (len == 7 && std::memcmp(raw, "Vehicle", 7) == 0) { out_len = 6; return "成车"; }
    if (len == 7 && std::memcmp(raw, "Battery", 7) == 0) { out_len = 6; return "电池"; }
    if (len == 7 && std::memcmp(raw, "Charger", 7) == 0) { out_len = 9; return "充电器"; }
    if (len == 9 && std::memcmp(raw, "Accessory", 9) == 0) { out_len = 6; return "附件"; }
    out_len = 9; return "待补全";
}

const char* kind_name_cstr(const char* raw, int len, size_t& out_len) noexcept {
    if (len == 7 && std::memcmp(raw, "Opening", 7) == 0) { out_len = 6; return "期初"; }
    if (len == 8 && std::memcmp(raw, "Purchase", 8) == 0) { out_len = 6; return "进货"; }
    if (len == 4 && std::memcmp(raw, "Sale", 4) == 0) { out_len = 6; return "出货"; }
    if (len == 8 && std::memcmp(raw, "Transfer", 8) == 0) { out_len = 6; return "调拨"; }
    if (len == 6 && std::memcmp(raw, "Adjust", 6) == 0) { out_len = 12; return "盘点调整"; }
    out_len = 12; return "作废反向";
}

void write_ooxml_metadata(ZipWriter& zw, const std::vector<std::string>& sheet_names, bool has_shared_strings) {
    // [Content_Types].xml
    std::string ct = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
                     "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
                     "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
                     "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
                     "<Override PartName=\"/xl/workbook.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml\"/>";
    for (size_t i = 0; i < sheet_names.size(); ++i) {
        ct += "<Override PartName=\"/xl/worksheets/sheet" + std::to_string(i + 1) +
              ".xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/>";
    }
    if (has_shared_strings) {
        ct += "<Override PartName=\"/xl/sharedStrings.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sharedStrings+xml\"/>";
    }
    ct += "</Types>";
    zw.add_entry_str("[Content_Types].xml", ct, true);

    // _rels/.rels
    zw.add_entry_str("_rels/.rels",
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"xl/workbook.xml\"/>"
        "</Relationships>", true);

    // xl/_rels/workbook.xml.rels
    std::string rels = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
                       "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">";
    for (size_t i = 0; i < sheet_names.size(); ++i) {
        rels += "<Relationship Id=\"rId" + std::to_string(i + 1) +
                "\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet\" Target=\"worksheets/sheet" +
                std::to_string(i + 1) + ".xml\"/>";
    }
    if (has_shared_strings) {
        rels += "<Relationship Id=\"rId" + std::to_string(sheet_names.size() + 1) +
                "\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/sharedStrings\" Target=\"sharedStrings.xml\"/>";
    }
    rels += "</Relationships>";
    zw.add_entry_str("xl/_rels/workbook.xml.rels", rels, true);

    // xl/workbook.xml
    std::string wb = "<?xml version=\"1.0\" encoding=\"UTF-8\"?><workbook xmlns=\"";
    wb += kSheetNs;
    wb += "\"><sheets>";
    for (size_t i = 0; i < sheet_names.size(); ++i) {
        wb += "<sheet name=\"" + sheet_names[i] + "\" sheetId=\"" + std::to_string(i + 1) +
              "\" xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" r:id=\"rId" +
              std::to_string(i + 1) + "\"/>";
    }
    wb += "</sheets></workbook>";
    zw.add_entry_str("xl/workbook.xml", wb, true);
}

void write_notes_sheet(ZipWriter& zw, std::vector<std::string>& sheet_names,
                       const std::string& filter_json, const GroupFields& group, const DateOnly& cutoff) {
    sheet_names.push_back("筛选说明");
    zw.begin_entry("xl/worksheets/sheet" + std::to_string(sheet_names.size()) + ".xml", true);
    XmlStream xs(zw);
    std::vector<std::string> hdrs = {"条件", "值"};
    xs.open_sheet(hdrs, {0, 1});
    JsonValue gj = JsonValue::make_object();
    gj.set("Name", JsonValue::make_bool(group.name));
    gj.set("Spec", JsonValue::make_bool(group.spec));
    gj.set("Color", JsonValue::make_bool(group.color));

    std::pair<std::string_view, std::string> rows[] = {
        {"筛选条件", filter_json},
        {"汇总维度", gj.dump(false)},
        {"生成时间", local_now_parts().to_iso_o()},
        {"保留起始日期", cutoff.to_iso()},
        {"汇总口径", "类型和单位始终分开；进出货仅统计有效原单。"},
        {"范围", "全部筛选结果，包括当前页面以外的明细。"}
    };
    int r = 2;
    for (const auto& [k, v] : rows) {
        xs.raw("<row r=\""); xs.int_text(r); xs.raw("\">");
        xs.cell_str("A", 1, r, k);
        xs.cell_str("B", 1, r, v);
        xs.raw("</row>");
        ++r;
    }
    xs.close_sheet(2, r - 1);
    zw.end_entry();
}

struct ColMeta {
    char letters[8]{};
    int len = 0;
    int col_idx = 0;
};

std::vector<ColMeta> build_col_meta(const std::vector<int>& indices) {
    std::vector<ColMeta> out;
    out.reserve(indices.size());
    for (size_t i = 0; i < indices.size(); ++i) {
        ColMeta m;
        col_letter(static_cast<int>(i + 1), m.letters, m.len);
        m.col_idx = indices[i];
        out.push_back(m);
    }
    return out;
}

} // namespace

void export_ledger(StockService& service, const QueryFilter& filter, const std::wstring& destination,
                   const ExportOptions& options, std::atomic<bool>* cancel_flag) {
    auto col_indices = resolve_column_indices(ledger_columns(), options.columns);
    auto col_meta = build_col_meta(col_indices);

    auto full = path_full_w(destination);
    ensure_dir_w(path_parent_w(full));
    auto pending = full + L"." + utf8_to_wide(new_guid_n()) + L".tmp.xlsx";
    struct Cleaner { std::wstring p; ~Cleaner() { if (file_exists_w(p)) DeleteFileW(p.c_str()); } } cleaner{pending};

    std::vector<std::string> sheet_names;
    {
        ZipWriter zw(pending);
        SharedStringTable sst;
        uint32_t ss_unrecorded = sst.intern("未记录", 9);
        uint32_t ss_valid = sst.intern("有效", 6);
        uint32_t ss_voided = sst.intern("已作废", 9);
        uint32_t ss_veh = sst.intern("成车", 6);
        uint32_t ss_bat = sst.intern("电池", 6);
        uint32_t ss_chg = sst.intern("充电器", 9);
        uint32_t ss_acc = sst.intern("附件", 6);
        auto type_ss_id = [&](const char* raw, int len) -> uint32_t {
            if (len == 7 && raw[0] == 'V') return ss_veh;
            if (len == 7 && raw[0] == 'B') return ss_bat;
            if (len == 7 && raw[0] == 'C') return ss_chg;
            if (len == 9 && raw[0] == 'A') return ss_acc;
            return ss_unrecorded;
        };

        // Tiny per-column 1-entry LRU cache eliminates hashing repeated unit/marker/raw_unit/name/spec/color
        struct LastStr {
            char buf[64];
            int len = -1;
            uint32_t id = 0;
            uint32_t get(SharedStringTable& t, const char* s, int n) {
                if (n <= 64 && n == len && (n == 0 || std::memcmp(buf, s, static_cast<size_t>(n)) == 0)) return id;
                uint32_t nid = t.intern(s, static_cast<size_t>(n));
                if (n <= 64) {
                    len = n;
                    if (n > 0) std::memcpy(buf, s, static_cast<size_t>(n));
                    id = nid;
                } else {
                    len = -1;
                }
                return nid;
            }
        };
        LastStr last_unit, last_marker, last_raw_unit;

        if (!options.summary_only) {
            int part = 0;
            int row = 1;
            std::unique_ptr<XmlStream> xs;

            auto open_next = [&]() {
                if (xs) {
                    xs->close_sheet(static_cast<int>(col_meta.size()), row - 1);
                    zw.end_entry();
                }
                std::string name = part == 0 ? "明细" : ("明细" + std::to_string(part + 1));
                ++part;
                sheet_names.push_back(name);
                zw.begin_entry("xl/worksheets/sheet" + std::to_string(sheet_names.size()) + ".xml", true);
                xs = std::make_unique<XmlStream>(zw, &sst);
                xs->open_sheet(ledger_columns(), col_indices);
                row = 2;
            };

            open_next();

            // Cache document-level shared string IDs across consecutive lines of the same document
            std::string prev_doc_id;
            uint32_t dc_num = 0, dc_occ = 0, dc_kind = 0, dc_chan = 0, dc_stat = 0;
            uint32_t dc_voidat = 0, dc_reason = 0, dc_tw = 0, dc_pn = 0;
            bool dc_voidat_empty = true, dc_reason_empty = true, dc_tw_empty = true, dc_pn_empty = true;
            auto intern_opt_empty = [&](const char* p, int n, bool& is_empty) -> uint32_t {
                if (!p || n <= 0) { is_empty = true; return 0; }
                is_empty = false;
                return sst.intern(p, static_cast<size_t>(n));
            };

            // Column indices returned by stream_ledger_rows:
            // 0:ProductId 1:Name 2:Spec 3:Unit 4:Quantity 5:WarehouseDelta 6:StoreDelta
            // 7:LineOrder 8:PhotoOrder 9:OriginalOrder 10:Type 11:Color 12:MaterialCode
            // 13:Marker 14:RawUnit 15:RawName 16:ReviewNote
            // 17:Number 18:OccurredAt 19:Kind 20:Channel 21:Status 22:VoidAt 23:Reason 24:Township 25:PartnerName 26:DocId
            service.stream_ledger_rows(filter, [&](sqlite3_stmt* s) {
                if (row > kMaxRowsPerSheet) open_next();

                const char* did = reinterpret_cast<const char*>(sqlite3_column_text(s, 26));
                int did_n = sqlite3_column_bytes(s, 26);
                if (!did) { did = ""; did_n = 0; }
                if (static_cast<size_t>(did_n) != prev_doc_id.size() ||
                    std::memcmp(did, prev_doc_id.data(), static_cast<size_t>(did_n)) != 0) {
                    prev_doc_id.assign(did, static_cast<size_t>(did_n));
                    const char* p; int n;
                    p = reinterpret_cast<const char*>(sqlite3_column_text(s, 17)); n = p ? sqlite3_column_bytes(s, 17) : 0;
                    dc_num = p ? sst.intern(p, static_cast<size_t>(n)) : 0;
                    p = reinterpret_cast<const char*>(sqlite3_column_text(s, 18)); n = p ? sqlite3_column_bytes(s, 18) : 0;
                    dc_occ = p ? sst.intern(p, static_cast<size_t>(n)) : 0;
                    size_t kl = 0;
                    p = reinterpret_cast<const char*>(sqlite3_column_text(s, 19)); n = p ? sqlite3_column_bytes(s, 19) : 0;
                    const char* kn = kind_name_cstr(p ? p : "", n, kl);
                    dc_kind = sst.intern(kn, kl);
                    p = reinterpret_cast<const char*>(sqlite3_column_text(s, 20)); n = p ? sqlite3_column_bytes(s, 20) : 0;
                    dc_chan = p ? sst.intern(p, static_cast<size_t>(n)) : 0;
                    p = reinterpret_cast<const char*>(sqlite3_column_text(s, 21)); n = p ? sqlite3_column_bytes(s, 21) : 0;
                    dc_stat = (n == 6 && std::memcmp(p, "Voided", 6) == 0) ? ss_voided : ss_valid;
                    p = reinterpret_cast<const char*>(sqlite3_column_text(s, 22)); n = p ? sqlite3_column_bytes(s, 22) : 0;
                    dc_voidat = intern_opt_empty(p, n, dc_voidat_empty);
                    p = reinterpret_cast<const char*>(sqlite3_column_text(s, 23)); n = p ? sqlite3_column_bytes(s, 23) : 0;
                    dc_reason = intern_opt_empty(p, n, dc_reason_empty);
                    p = reinterpret_cast<const char*>(sqlite3_column_text(s, 24)); n = p ? sqlite3_column_bytes(s, 24) : 0;
                    dc_tw = intern_opt_empty(p, n, dc_tw_empty);
                    p = reinterpret_cast<const char*>(sqlite3_column_text(s, 25)); n = p ? sqlite3_column_bytes(s, 25) : 0;
                    dc_pn = intern_opt_empty(p, n, dc_pn_empty);
                }

                xs->raw("<row r=\"", 8);
                xs->int_text(row);
                xs->raw("\">", 2);

                for (const auto& cm : col_meta) {
                    switch (cm.col_idx) {
                        case 0:  xs->cell_ss_fast(dc_num); break;
                        case 1:  xs->cell_ss_fast(dc_occ); break;
                        case 2:  xs->cell_ss_fast(dc_kind); break;
                        case 3:  xs->cell_ss_fast(dc_chan); break;
                        case 4: { const char* p = reinterpret_cast<const char*>(sqlite3_column_text(s, 1)); xs->cell_str_fast(p, p ? sqlite3_column_bytes(s, 1) : 0); break; }
                        case 5: { const char* p = reinterpret_cast<const char*>(sqlite3_column_text(s, 2)); xs->cell_str_fast(p, p ? sqlite3_column_bytes(s, 2) : 0); break; }
                        case 6: {
                            const char* p = reinterpret_cast<const char*>(sqlite3_column_text(s, 3));
                            int n = p ? sqlite3_column_bytes(s, 3) : 0;
                            if (n > 0) xs->cell_ss_fast(last_unit.get(sst, p, n)); else xs->cell_empty_fast();
                            break;
                        }
                        case 7:  xs->cell_num_fast(sqlite3_column_int64(s, 4)); break;
                        case 8:  xs->cell_ss_fast(dc_stat); break;
                        case 9:  if (dc_voidat_empty) xs->cell_empty_fast(); else xs->cell_ss_fast(dc_voidat); break;
                        case 10: if (dc_reason_empty) xs->cell_empty_fast(); else xs->cell_ss_fast(dc_reason); break;
                        case 11: {
                            const char* p = reinterpret_cast<const char*>(sqlite3_column_text(s, 10));
                            int n = p ? sqlite3_column_bytes(s, 10) : 0;
                            xs->cell_ss_fast(type_ss_id(p ? p : "", n));
                            break;
                        }
                        case 12: {
                            const char* p = reinterpret_cast<const char*>(sqlite3_column_text(s, 11));
                            if (!p) xs->cell_ss_fast(ss_unrecorded);
                            else { int n = sqlite3_column_bytes(s, 11); if (n > 0) xs->cell_ss_fast(sst.intern(p, static_cast<size_t>(n))); else xs->cell_empty_fast(); }
                            break;
                        }
                        case 13: {
                            const char* p = reinterpret_cast<const char*>(sqlite3_column_text(s, 12));
                            if (!p) xs->cell_ss_fast(ss_unrecorded);
                            else { int n = sqlite3_column_bytes(s, 12); if (n > 0) xs->cell_ss_fast(sst.intern(p, static_cast<size_t>(n))); else xs->cell_empty_fast(); }
                            break;
                        }
                        case 14: {
                            const char* p = reinterpret_cast<const char*>(sqlite3_column_text(s, 13));
                            int n = p ? sqlite3_column_bytes(s, 13) : 0;
                            if (n > 0) xs->cell_ss_fast(last_marker.get(sst, p, n)); else xs->cell_empty_fast();
                            break;
                        }
                        case 15: xs->cell_num_fast(sqlite3_column_int64(s, 7)); break;
                        case 16: xs->cell_num_fast(sqlite3_column_int64(s, 8)); break;
                        case 17: { const char* p = reinterpret_cast<const char*>(sqlite3_column_text(s, 9)); xs->cell_str_fast(p, p ? sqlite3_column_bytes(s, 9) : 0); break; }
                        case 18: {
                            const char* p = reinterpret_cast<const char*>(sqlite3_column_text(s, 14));
                            int n = p ? sqlite3_column_bytes(s, 14) : 0;
                            if (n > 0) xs->cell_ss_fast(last_raw_unit.get(sst, p, n)); else xs->cell_empty_fast();
                            break;
                        }
                        case 19: { const char* p = reinterpret_cast<const char*>(sqlite3_column_text(s, 15)); xs->cell_str_fast(p, p ? sqlite3_column_bytes(s, 15) : 0); break; }
                        case 20: { const char* p = reinterpret_cast<const char*>(sqlite3_column_text(s, 16)); xs->cell_str_fast(p, p ? sqlite3_column_bytes(s, 16) : 0); break; }
                        case 21: if (dc_tw_empty) xs->cell_empty_fast(); else xs->cell_ss_fast(dc_tw); break;
                        case 22: if (dc_pn_empty) xs->cell_empty_fast(); else xs->cell_ss_fast(dc_pn); break;
                        default: break;
                    }
                }
                xs->raw("</row>", 6);
                ++row;
                xs->flush_if_needed();
            }, cancel_flag);

            xs->close_sheet(static_cast<int>(col_meta.size()), row - 1);
            zw.end_entry();
        }

        if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) throw OperationCancelledException();

        // Summary sheet
        sheet_names.push_back("汇总");
        zw.begin_entry("xl/worksheets/sheet" + std::to_string(sheet_names.size()) + ".xml", true);
        {
            XmlStream xs(zw, &sst);
            std::vector<std::string> sh = {"货品名称","规格","单位","业务类型","渠道","有效数量","类型","颜色"};
            xs.open_sheet(sh, {0,1,2,3,4,5,6,7});
            int row = 2;
            for (const auto& s : service.summarize(options.group, std::nullopt, "", filter, cancel_flag)) {
                DocumentKind k = DocumentKind::Purchase;
                parse_document_kind(s.kind, k);
                xs.raw("<row r=\""); xs.int_text(row); xs.raw("\">");
                xs.cell_str("A", 1, row, s.name);
                xs.cell_str("B", 1, row, s.spec);
                xs.cell_str("C", 1, row, s.unit);
                xs.cell_str("D", 1, row, Rules::kind_name(k));
                xs.cell_str("E", 1, row, s.channel);
                xs.cell_num("F", 1, row, s.quantity);
                xs.cell_str("G", 1, row, Rules::type_name(s.type));
                xs.cell_str("H", 1, row, s.color);
                xs.raw("</row>");
                ++row;
                xs.flush_if_needed();
            }
            xs.close_sheet(8, row - 1);
        }
        zw.end_entry();

        JsonValue fj = JsonValue::make_object();
        fj.set("Start", JsonValue::make_string(filter.start.to_iso()));
        fj.set("End", JsonValue::make_string(filter.end.to_iso()));
        fj.set("Search", JsonValue::make_string(filter.search));
        write_notes_sheet(zw, sheet_names, fj.dump(false), options.group, service.cutoff());

        sst.write_xml(zw);
        write_ooxml_metadata(zw, sheet_names, true);
        zw.finish();
    }

    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) throw OperationCancelledException();
    if (!MoveFileExW(pending.c_str(), full.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        throw BusinessException("保存 Excel 文件失败。");
    }
}

void export_inventory(StockService& service, const std::optional<ProductFilter>& filter,
                      std::string_view search, const std::wstring& destination,
                      const ExportOptions& options, std::atomic<bool>* cancel_flag) {
    auto col_indices = resolve_column_indices(inventory_columns(), options.columns);
    auto col_meta = build_col_meta(col_indices);

    auto full = path_full_w(destination);
    ensure_dir_w(path_parent_w(full));
    auto pending = full + L"." + utf8_to_wide(new_guid_n()) + L".tmp.xlsx";
    struct Cleaner { std::wstring p; ~Cleaner() { if (file_exists_w(p)) DeleteFileW(p.c_str()); } } cleaner{pending};

    std::vector<std::string> sheet_names;
    {
        ZipWriter zw(pending);

        if (!options.summary_only) {
            sheet_names.push_back("库存明细");
            zw.begin_entry("xl/worksheets/sheet" + std::to_string(sheet_names.size()) + ".xml", true);
            XmlStream xs(zw);
            xs.open_sheet(inventory_columns(), col_indices);
            int row = 2;

            // 0:Id 1:Name 2:Spec 3:Unit 4:Active 5:Warehouse 6:Store 7:Type 8:Color 9:MaterialCode 10:Complete
            service.stream_inventory_rows(filter, search, [&](sqlite3_stmt* s) {
                xs.raw("<row r=\"", 8); xs.int_text(row); xs.raw("\">", 2);
                int64_t w = StockService::col_int64(s, 5);
                int64_t st = StockService::col_int64(s, 6);
                for (const auto& cm : col_meta) {
                    switch (cm.col_idx) {
                        case 0: xs.cell_str(cm.letters, cm.len, row, StockService::col_cstr(s, 1), StockService::col_bytes(s, 1)); break;
                        case 1: xs.cell_str(cm.letters, cm.len, row, StockService::col_cstr(s, 2), StockService::col_bytes(s, 2)); break;
                        case 2: {
                            size_t tl = 0;
                            const char* tn = type_name_rule_cstr(StockService::col_cstr(s, 7), StockService::col_bytes(s, 7), tl);
                            xs.cell_str(cm.letters, cm.len, row, tn, tl);
                            break;
                        }
                        case 3:
                            if (sqlite3_column_type(s, 8) == SQLITE_NULL) xs.cell_str(cm.letters, cm.len, row, "未记录", 9);
                            else xs.cell_str(cm.letters, cm.len, row, StockService::col_cstr(s, 8), StockService::col_bytes(s, 8));
                            break;
                        case 4:
                            if (sqlite3_column_type(s, 9) == SQLITE_NULL) xs.cell_str(cm.letters, cm.len, row, "未记录", 9);
                            else xs.cell_str(cm.letters, cm.len, row, StockService::col_cstr(s, 9), StockService::col_bytes(s, 9));
                            break;
                        case 5: xs.cell_str(cm.letters, cm.len, row, StockService::col_cstr(s, 3), StockService::col_bytes(s, 3)); break;
                        case 6: xs.cell_num(cm.letters, cm.len, row, w); break;
                        case 7: xs.cell_num(cm.letters, cm.len, row, st); break;
                        case 8: xs.cell_num(cm.letters, cm.len, row, w + st); break;
                        case 9:
                            if (StockService::col_int64(s, 10) != 0) xs.cell_str(cm.letters, cm.len, row, "完整", 6);
                            else xs.cell_str(cm.letters, cm.len, row, "待补全", 9);
                            break;
                        default: break;
                    }
                }
                xs.raw("</row>", 6);
                ++row;
                xs.flush_if_needed();
            }, cancel_flag);

            xs.close_sheet(static_cast<int>(col_meta.size()), row - 1);
            zw.end_entry();
        }

        if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) throw OperationCancelledException();

        sheet_names.push_back("库存汇总");
        zw.begin_entry("xl/worksheets/sheet" + std::to_string(sheet_names.size()) + ".xml", true);
        {
            XmlStream xs(zw);
            std::vector<std::string> sh = {"货品名称","规格","类型","颜色","单位","仓库","店面","合计"};
            xs.open_sheet(sh, {0,1,2,3,4,5,6,7});
            int row = 2;
            for (const auto& s : service.summarize(options.group, filter, search, std::nullopt, cancel_flag)) {
                xs.raw("<row r=\""); xs.int_text(row); xs.raw("\">");
                xs.cell_str("A", 1, row, s.name);
                xs.cell_str("B", 1, row, s.spec);
                xs.cell_str("C", 1, row, Rules::type_name(s.type));
                xs.cell_str("D", 1, row, s.color);
                xs.cell_str("E", 1, row, s.unit);
                xs.cell_num("F", 1, row, s.warehouse);
                xs.cell_num("G", 1, row, s.store);
                xs.cell_num("H", 1, row, s.total());
                xs.raw("</row>");
                ++row;
                xs.flush_if_needed();
            }
            xs.close_sheet(8, row - 1);
        }
        zw.end_entry();

        JsonValue fj = JsonValue::make_object();
        fj.set("search", JsonValue::make_string(std::string(search)));
        write_notes_sheet(zw, sheet_names, fj.dump(false), options.group, service.cutoff());

        write_ooxml_metadata(zw, sheet_names, false);
        zw.finish();
    }

    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) throw OperationCancelledException();
    if (!MoveFileExW(pending.c_str(), full.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        throw BusinessException("保存 Excel 文件失败。");
    }
}

} // namespace ExcelExporter

} // namespace lsm
