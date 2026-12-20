#include "core/formatter.h"
#include <algorithm>
#include <regex>

namespace lsm {

namespace {

std::string strip_trailing_alpha_code(std::string_view s) {
    // Matches C# TrailingCodeRegex: \s+[a-zA-Z]{2,6}$
    size_t end = s.size();
    size_t alpha_count = 0;
    while (end > 0) {
        char c = s[end - 1];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) {
            ++alpha_count;
            --end;
        } else {
            break;
        }
    }
    if (alpha_count >= 2 && alpha_count <= 6 && end > 0 && (s[end - 1] == ' ' || s[end - 1] == '\t')) {
        while (end > 0 && (s[end - 1] == ' ' || s[end - 1] == '\t')) --end;
        return std::string(s.substr(0, end));
    }
    return std::string(s);
}

std::string first_segment(std::string_view clean_spec) {
    if (clean_spec.empty()) return {};
    size_t idx = clean_spec.find('/');
    return idx != std::string_view::npos ? trim_utf8(clean_spec.substr(0, idx)) : std::string(clean_spec);
}

std::string join_non_empty(std::initializer_list<std::string_view> parts, std::string_view sep = " ") {
    std::vector<std::string> out;
    for (auto p : parts) {
        auto t = trim_utf8(p);
        if (!t.empty()) out.push_back(std::move(t));
    }
    return join_utf8(out, sep);
}

std::string parse_digits_at(std::string_view s, size_t& pos) {
    std::string d;
    while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') {
        d.push_back(s[pos++]);
    }
    return d;
}

void skip_spaces(std::string_view s, size_t& pos) {
    while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t')) ++pos;
}

// Match (\d+)\s*[×xX*]\s*12\s*[vV]
bool match_battery_series(std::string_view s, int& count_out, size_t& match_pos_out) {
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] >= '0' && s[i] <= '9') {
            size_t p = i;
            std::string digits = parse_digits_at(s, p);
            skip_spaces(s, p);
            bool is_mul = false;
            if (p < s.size() && (s[p] == 'x' || s[p] == 'X' || s[p] == '*')) {
                is_mul = true;
                ++p;
            } else if (p + 2 <= s.size() && static_cast<uint8_t>(s[p]) == 0xC3 && static_cast<uint8_t>(s[p + 1]) == 0x97) {
                // UTF-8 × (U+00D7)
                is_mul = true;
                p += 2;
            }
            if (is_mul) {
                skip_spaces(s, p);
                if (p + 2 <= s.size() && s[p] == '1' && s[p + 1] == '2') {
                    p += 2;
                    skip_spaces(s, p);
                    if (p < s.size() && (s[p] == 'v' || s[p] == 'V')) {
                        int count = 0;
                        if (digits.size() <= 4) {
                            count = std::stoi(digits);
                            if (count > 0 && count <= 20) {
                                count_out = count;
                                match_pos_out = i;
                                return true;
                            }
                        }
                    }
                }
            }
        }
    }
    return false;
}

// Match (\d+)\s*[aA][hH]?
bool match_amp_hour(std::string_view s, std::string& ah_out) {
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] >= '0' && s[i] <= '9') {
            size_t p = i;
            std::string digits = parse_digits_at(s, p);
            skip_spaces(s, p);
            if (p < s.size() && (s[p] == 'a' || s[p] == 'A')) {
                ah_out = digits + "A";
                return true;
            }
        }
    }
    return false;
}

// Match (\d+)\s*[vV]\s*(?:(\d+)\s*[aA][hH]?)?
bool match_voltage_amp(std::string_view s, std::string& volt_out, std::string& amp_out) {
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] >= '0' && s[i] <= '9') {
            size_t p = i;
            std::string v = parse_digits_at(s, p);
            skip_spaces(s, p);
            if (p < s.size() && (s[p] == 'v' || s[p] == 'V')) {
                ++p;
                volt_out = v + "V";
                amp_out.clear();
                skip_spaces(s, p);
                size_t p2 = p;
                std::string a = parse_digits_at(s, p2);
                if (!a.empty()) {
                    skip_spaces(s, p2);
                    if (p2 < s.size() && (s[p2] == 'a' || s[p2] == 'A')) {
                        amp_out = a + "A";
                    }
                }
                return true;
            }
        }
    }
    return false;
}

std::string replace_luxing_space(std::string_view s) {
    // 路行\s+M -> 路行M
    std::string out(s);
    const std::string needle = "路行";
    size_t pos = 0;
    while ((pos = out.find(needle, pos)) != std::string::npos) {
        size_t after = pos + needle.size();
        size_t ws = after;
        while (ws < out.size() && (out[ws] == ' ' || out[ws] == '\t')) ++ws;
        if (ws > after && ws < out.size() && out[ws] == 'M') {
            out.erase(after, ws - after);
        }
        pos = after;
    }
    return out;
}

std::string suggest_battery_alias(std::string_view clean_name, std::string_view clean_spec) {
    std::string kind = (contains(clean_spec, "锂") || contains(clean_name, "锂")) ? "锂电池" : "铅酸电池";
    int count = 0;
    size_t match_pos = 0;
    if (match_battery_series(clean_spec, count, match_pos)) {
        int total_volt = count * 12;
        std::string ah;
        match_amp_hour(clean_spec.substr(match_pos), ah);
        return std::to_string(total_volt) + "V" + ah + " " + kind;
    }
    std::string volt, amp;
    if (match_voltage_amp(clean_spec, volt, amp)) {
        return volt + amp + " " + kind;
    }
    return join_non_empty({clean_name, first_segment(clean_spec)});
}

std::string suggest_charger_alias(std::string_view clean_name, std::string_view clean_spec) {
    std::string volt, amp;
    if (match_voltage_amp(clean_spec, volt, amp)) {
        return volt + amp + " 充电器";
    }
    return join_non_empty({first_segment(clean_spec), clean_name.empty() ? std::string_view("充电器") : clean_name});
}

std::string suggest_accessory_alias(std::string_view clean_name, std::string_view clean_spec, std::string_view clean_color) {
    if (!ProductNameFormatter::is_generic_accessory_name(clean_name)) {
        return ProductNameFormatter::color_already_in_text(clean_name, clean_color)
            ? std::string(clean_name)
            : join_non_empty({clean_name, clean_color});
    }
    if (clean_spec.empty()) {
        return clean_name.empty() ? "配件" : std::string(clean_name);
    }
    auto parts = split_utf8(clean_spec, "/", true, true);
    std::vector<std::string> cleaned;
    for (auto& seg : parts) {
        std::string s = replace_all(seg, "选配组件", "");
        s = replace_all(s, "无锡", "");
        s = trim_utf8(s);
        s = strip_trailing_alpha_code(s);
        s = replace_luxing_space(s);
        s = ProductNameFormatter::clean_single_line(s);
        if (!s.empty()) cleaned.push_back(std::move(s));
    }
    std::string joined = cleaned.empty() ? std::string(clean_spec) : join_utf8(cleaned, " ");
    if (!clean_color.empty() && !ProductNameFormatter::color_already_in_text(joined, clean_color)) {
        joined = join_non_empty({joined, clean_color});
    }
    return joined;
}

std::string format_movement_date(DateOnly date, DateOnly today, bool& is_relative) {
    if (date == today) { is_relative = true; return "今天"; }
    if (date == today.add_days(-1)) { is_relative = true; return "昨天"; }
    if (date == today.add_days(-2)) { is_relative = true; return "前天"; }
    is_relative = false;
    if (date.year == today.year) {
        return std::to_string(date.month) + " 月 " + std::to_string(date.day) + " 日";
    }
    return std::to_string(date.year) + " 年 " + std::to_string(date.month) + " 月 " + std::to_string(date.day) + " 日";
}

} // namespace

// ---------- Product methods ----------

bool Product::has_alias() const noexcept {
    for (unsigned char c : alias) {
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') return true;
    }
    return false;
}

std::string Product::short_title() const {
    if (has_alias()) return trim_utf8(alias);
    return ProductNameFormatter::compact_title(type, name, spec, color.value_or(""));
}

std::string Product::factory_summary() const {
    return ProductNameFormatter::factory_summary(name, spec, color.value_or(""), material_code.value_or(""), has_alias());
}

std::string Product::display() const {
    if (has_alias()) {
        std::string detail = ProductNameFormatter::factory_summary(name, "", color.value_or(""), material_code.value_or(""), true);
        std::string a = trim_utf8(alias);
        return detail.empty() ? a : (a + "（" + detail + "）");
    }
    std::string parts = ProductNameFormatter::factory_summary(name, spec, color.value_or(""), material_code.value_or(""), true);
    return type_text() + " " + parts + "（" + unit + "）";
}

std::string ProductRecentActivity::format_human_text(DateOnly today, std::string_view fallback_unit) const {
    auto fmt = [&](const std::optional<ProductLastMovement>& m, std::string_view prefix, std::string_view verb, std::string_view empty_txt) -> std::string {
        if (!m.has_value()) return std::string(empty_txt);
        std::string u = trim_utf8(m->unit).empty() ? std::string(fallback_unit) : m->unit;
        bool rel = false;
        std::string dt = format_movement_date(m->date, today, rel);
        return std::string(prefix) + (rel ? "是" : " ") + dt + "，" + std::string(verb) + " " + std::to_string(m->quantity) + " " + u;
    };
    return fmt(last_purchase, "上次进货", "进了", "还没记过进货") + "；" +
           fmt(last_sale, "最近卖出", "卖了", "还没记过卖出") + "。";
}

// ---------- ProductNameFormatter ----------

namespace ProductNameFormatter {

std::string clean_single_line(std::string_view text) {
    if (text.empty()) return {};
    return collapse_whitespace(text);
}

std::string primary_color(std::string_view color) {
    std::string cleaned = clean_single_line(color);
    if (cleaned.empty() || cleaned == "未记录") return {};
    auto parts = split_utf8(cleaned, "/", true, true);
    for (const auto& part : parts) {
        std::string trimmed = trim_utf8(strip_trailing_alpha_code(part));
        if (!trimmed.empty()) return trimmed;
    }
    return trim_utf8(strip_trailing_alpha_code(cleaned));
}

bool color_already_in_text(std::string_view text, std::string_view color) {
    std::string haystack = clean_single_line(text);
    std::string needle = clean_single_line(color);
    if (haystack.empty() || needle.empty() || needle == "未记录") return false;
    if (contains_icase(haystack, needle)) return true;
    std::string primary = primary_color(needle);
    return utf8_codepoint_length(primary) >= 2 && contains_icase(haystack, primary);
}

bool is_generic_accessory_name(std::string_view name) {
    std::string cleaned = clean_single_line(name);
    return cleaned.empty() || cleaned == "附件" || cleaned == "配件" || cleaned == "选配组件";
}

std::string suggest_alias(ProductType type, std::string_view name, std::string_view spec, std::string_view color) {
    std::string cn = clean_single_line(name);
    std::string cs = clean_single_line(spec);
    std::string cc = primary_color(color);

    std::string result;
    switch (type) {
        case ProductType::Battery: result = suggest_battery_alias(cn, cs); break;
        case ProductType::Charger: result = suggest_charger_alias(cn, cs); break;
        case ProductType::Vehicle: result = join_non_empty({cn, cc}); break;
        case ProductType::Accessory: result = suggest_accessory_alias(cn, cs, cc); break;
        default: result = join_non_empty({cn, cc}); break;
    }
    if (result.empty()) result = join_non_empty({cn, first_segment(cs), cc});
    if (utf8_codepoint_length(result) > MaxSuggestedLength) {
        result = trim_utf8(utf8_substr_cp(result, 0, MaxSuggestedLength));
    }
    return result;
}

std::string compact_title(ProductType type, std::string_view name, std::string_view spec, std::string_view color) {
    std::string cn = clean_single_line(name);
    std::string cs = clean_single_line(spec);
    std::string cc = primary_color(color);

    if (type == ProductType::Accessory && is_generic_accessory_name(cn) && !cs.empty()) {
        return suggest_accessory_alias(cn, cs, cc);
    }
    if (type == ProductType::Battery || type == ProductType::Charger) {
        std::string suggested = suggest_alias(type, cn, cs, color);
        if (!suggested.empty()) return suggested;
    }
    if (!cn.empty()) {
        return color_already_in_text(cn, cc) ? cn : join_non_empty({cn, cc});
    }
    return first_segment(cs);
}

std::string factory_summary(std::string_view name, std::string_view spec, std::string_view color,
                            std::string_view material_code, bool include_name) {
    std::string cn = clean_single_line(name);
    std::string cs = clean_single_line(spec);
    std::string cc = clean_single_line(color);
    if (cc == "未记录") cc.clear();
    std::string cm = clean_single_line(material_code);

    std::vector<std::string> parts;
    if (include_name && !cn.empty()) parts.push_back(cn);
    if (!cs.empty()) parts.push_back(cs);
    if (!cc.empty() && !color_already_in_text(cs, cc) && !(include_name && color_already_in_text(cn, cc))) {
        parts.push_back(cc);
    }
    if (!cm.empty()) parts.push_back(cm);
    return join_utf8(parts, " · ");
}

} // namespace ProductNameFormatter

// ---------- DocumentDisplay ----------

namespace DocumentDisplay {

std::string color_text(std::string_view color) {
    std::string t = trim_utf8(color);
    return (t.empty() || t == "未记录") ? "—" : t;
}

bool has_color(std::string_view color) {
    return color_text(color) != "—";
}

std::string tag_text(DocumentKind kind, RecordStatus status) {
    if (status == RecordStatus::Voided) return "已作废";
    switch (kind) {
        case DocumentKind::Purchase: return "进货";
        case DocumentKind::Sale: return "出货";
        case DocumentKind::Transfer: return "调拨";
        case DocumentKind::Adjust: return "盘点";
        case DocumentKind::Opening: return "期初";
        default: return "作废";
    }
}

std::string tag_kind(DocumentKind kind, RecordStatus status) {
    if (status == RecordStatus::Voided) return "Voided";
    switch (kind) {
        case DocumentKind::Purchase: return "Purchase";
        case DocumentKind::Sale: return "Sale";
        case DocumentKind::Transfer: return "Transfer";
        case DocumentKind::Adjust: return "Adjust";
        default: return "Other";
    }
}

std::string list_tag_text(DocumentKind kind, std::string_view channel, RecordStatus status) {
    if (status == RecordStatus::Valid && kind == DocumentKind::Sale && channel == "批发") return "批发";
    return tag_text(kind, status);
}

std::string list_tag_kind(DocumentKind kind, std::string_view channel, RecordStatus status) {
    if (status == RecordStatus::Valid && kind == DocumentKind::Sale && channel == "批发") return "Wholesale";
    return tag_kind(kind, status);
}

std::string quantity_text(DocumentKind kind, int64_t total_quantity, int64_t net_delta) {
    switch (kind) {
        case DocumentKind::Purchase:
        case DocumentKind::Opening: return "+" + std::to_string(total_quantity);
        case DocumentKind::Sale: return "-" + std::to_string(total_quantity);
        case DocumentKind::Transfer: return std::to_string(total_quantity);
        default: return net_delta > 0 ? ("+" + std::to_string(net_delta)) : std::to_string(net_delta);
    }
}

std::string quantity_sign(DocumentKind kind, int64_t total_quantity, int64_t net_delta) {
    std::string text = quantity_text(kind, total_quantity, net_delta);
    if (!text.empty() && text[0] == '+') return "Positive";
    if (!text.empty() && text[0] == '-') return "Negative";
    return "Neutral";
}

std::string summary_quantity_text(std::string_view kind, int64_t quantity, std::string_view unit) {
    return (kind == "Sale" ? "-" : "+") + std::to_string(quantity) + " " + std::string(unit);
}

bool can_void(DocumentKind kind, RecordStatus status) noexcept {
    return status == RecordStatus::Valid && (kind == DocumentKind::Purchase || kind == DocumentKind::Sale);
}

std::string format_category_summary(const std::vector<DocumentLine>& lines) {
    if (lines.empty()) return {};
    static constexpr ProductType kOrder[] = {
        ProductType::Vehicle, ProductType::Battery, ProductType::Charger, ProductType::Accessory, ProductType::Unknown
    };
    std::vector<std::string> parts;
    for (ProductType type : kOrder) {
        std::vector<std::pair<std::string, int64_t>> units;
        for (const auto& l : lines) {
            if (l.type != type || l.quantity <= 0) continue;
            std::string u = trim_utf8(l.unit).empty() ? "件" : l.unit;
            auto it = std::find_if(units.begin(), units.end(), [&](const auto& p) { return p.first == u; });
            if (it == units.end()) units.emplace_back(std::move(u), l.quantity);
            else it->second += l.quantity;
        }
        if (units.empty()) continue;
        std::string label = type == ProductType::Unknown ? "其他" : Rules::type_name(type);
        if (units.size() == 1) {
            parts.push_back(label + " " + std::to_string(units[0].second) + " " + units[0].first);
        } else {
            std::vector<std::string> subs;
            for (const auto& u : units) subs.push_back(std::to_string(u.second) + u.first);
            parts.push_back(label + " " + join_utf8(subs, "+"));
        }
    }
    if (parts.empty()) return "共 " + std::to_string(lines.size()) + " 项";
    return join_utf8(parts, " · ");
}

std::string format_line_title(const DocumentLine& line, std::string_view alias) {
    std::string a = trim_utf8(alias);
    if (!a.empty()) return a;
    return ProductNameFormatter::compact_title(line.type, line.name, line.spec, line.color.value_or(""));
}

std::string format_compact_preview(const std::vector<DocumentLine>& lines,
                                   const std::function<std::string(int64_t)>& alias_lookup,
                                   int max_items) {
    if (lines.empty()) return {};
    int limit = std::max(1, max_items);
    std::vector<std::string> vis;
    for (size_t i = 0; i < lines.size() && static_cast<int>(i) < limit; ++i) {
        std::string alias = alias_lookup ? alias_lookup(lines[i].product_id) : "";
        vis.push_back(format_line_title(lines[i], alias) + " ×" + std::to_string(lines[i].quantity));
    }
    std::string suffix = static_cast<int>(lines.size()) > limit ? " 等" : "";
    return "共 " + std::to_string(lines.size()) + " 项：" + join_utf8(vis, "、") + suffix;
}

std::string format_township_category_summary(int64_t vehicles, int64_t batteries, int64_t chargers,
                                             int64_t accessories, int64_t total) {
    std::vector<std::string> parts;
    if (vehicles > 0) parts.push_back("成车 " + std::to_string(vehicles) + " 辆");
    if (batteries > 0) parts.push_back("电池 " + std::to_string(batteries) + " 组");
    if (chargers > 0) parts.push_back("充电器 " + std::to_string(chargers) + " 个");
    if (accessories > 0) parts.push_back("配件 " + std::to_string(accessories) + " 件");
    return parts.empty() ? ("共 " + std::to_string(total) + " 件") : join_utf8(parts, " · ");
}

std::string format_wholesale_wechat_text(const DocumentRecord& doc,
                                         const std::function<std::string(int64_t)>& alias_lookup) {
    std::vector<std::string> lines;
    std::string target = doc.partner_display();
    if (target.empty()) target = "未写乡镇";
    lines.push_back("【批发发货清单】" + target);
    lines.push_back("日期：" + doc.business_date.to_iso() + "  单号：" + doc.number);
    if (!doc.lines.empty()) {
        lines.push_back("合计：" + format_category_summary(doc.lines) + "（共 " + std::to_string(doc.lines.size()) + " 项）");
    }
    if (doc.status == RecordStatus::Voided) {
        lines.push_back("（提示：这张单已经作废，库存已恢复）");
    }
    lines.push_back("----------------");
    for (size_t i = 0; i < doc.lines.size(); ++i) {
        const auto& l = doc.lines[i];
        std::string alias = alias_lookup ? alias_lookup(l.product_id) : "";
        std::string title = format_line_title(l, alias);
        std::string color = has_color(l.color.value_or("")) ? (" [" + color_text(l.color.value_or("")) + "]") : "";
        std::string unit = trim_utf8(l.unit).empty() ? "件" : l.unit;
        lines.push_back(std::to_string(i + 1) + ". " + title + color + " × " + std::to_string(l.quantity) + " " + unit);
    }
    if (!doc.reason.empty()) {
        lines.push_back("----------------");
        lines.push_back("备注：" + doc.reason);
    }
    return join_utf8(lines, "\r\n");
}

} // namespace DocumentDisplay

namespace ProductPhotoInfo {

bool looks_like_supported_image(const uint8_t* data, size_t len) noexcept {
    if (!data || len < 8) return false;
    // JPEG: FF D8 FF
    if (data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF) return true;
    // PNG: 89 50 4E 47 0D 0A 1A 0A
    if (data[0] == 0x89 && data[1] == 0x50 && data[2] == 0x4E && data[3] == 0x47 &&
        data[4] == 0x0D && data[5] == 0x0A && data[6] == 0x1A && data[7] == 0x0A) return true;
    return false;
}

} // namespace ProductPhotoInfo

} // namespace lsm
