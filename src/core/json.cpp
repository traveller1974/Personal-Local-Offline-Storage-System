#include "core/json.h"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <unordered_set>

namespace lsm {

namespace {

void append_utf8_cp(std::string& out, uint32_t cp) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

class Parser {
public:
    Parser(std::string_view s, int max_depth, bool reject_dups)
        : s_(s), max_depth_(max_depth), reject_dups_(reject_dups) {
        // Strip UTF-8 BOM if present
        if (s_.size() >= 3 && static_cast<uint8_t>(s_[0]) == 0xEF &&
            static_cast<uint8_t>(s_[1]) == 0xBB && static_cast<uint8_t>(s_[2]) == 0xBF) {
            pos_ = 3;
        }
    }

    JsonValue parse_root() {
        skip_ws();
        JsonValue v = parse_value(0);
        skip_ws();
        if (pos_ != s_.size()) throw JsonError("JSON 尾部有多余字符");
        return v;
    }

private:
    std::string_view s_;
    size_t pos_ = 0;
    int max_depth_;
    bool reject_dups_;

    void skip_ws() {
        while (pos_ < s_.size()) {
            char c = s_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') ++pos_;
            else break;
        }
    }

    char peek() const {
        if (pos_ >= s_.size()) throw JsonError("JSON 意外结束");
        return s_[pos_];
    }

    uint32_t parse_hex4() {
        if (pos_ + 4 > s_.size()) throw JsonError("JSON Unicode 转义不完整");
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            char c = s_[pos_++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(c - 'A' + 10);
            else throw JsonError("JSON Unicode 转义无效");
        }
        return v;
    }

    std::string parse_string() {
        if (peek() != '"') throw JsonError("期望字符串");
        ++pos_;
        std::string out;
        while (pos_ < s_.size()) {
            unsigned char c = static_cast<unsigned char>(s_[pos_++]);
            if (c == '"') return out;
            if (c < 0x20) throw JsonError("JSON 字符串含未转义控制字符");
            if (c == '\\') {
                if (pos_ >= s_.size()) throw JsonError("JSON 转义意外结束");
                char e = s_[pos_++];
                switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        uint32_t hi = parse_hex4();
                        if (hi >= 0xD800 && hi <= 0xDBFF) {
                            if (pos_ + 2 > s_.size() || s_[pos_] != '\\' || s_[pos_ + 1] != 'u')
                                throw JsonError("JSON 代理对不完整");
                            pos_ += 2;
                            uint32_t lo = parse_hex4();
                            if (lo < 0xDC00 || lo > 0xDFFF) throw JsonError("JSON 低位代理无效");
                            uint32_t cp = 0x10000 + (((hi - 0xD800) << 10) | (lo - 0xDC00));
                            append_utf8_cp(out, cp);
                        } else if (hi >= 0xDC00 && hi <= 0xDFFF) {
                            throw JsonError("JSON 孤立低位代理无效");
                        } else {
                            append_utf8_cp(out, hi);
                        }
                        break;
                    }
                    default: throw JsonError("JSON 转义无效");
                }
            } else {
                out.push_back(static_cast<char>(c));
            }
        }
        throw JsonError("JSON 字符串未闭合");
    }

    JsonValue parse_number() {
        size_t start = pos_;
        if (pos_ < s_.size() && s_[pos_] == '-') ++pos_;
        if (pos_ >= s_.size()) throw JsonError("JSON 数字无效");
        bool is_float = false;
        if (s_[pos_] == '0') {
            ++pos_;
        } else if (s_[pos_] >= '1' && s_[pos_] <= '9') {
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        } else {
            throw JsonError("JSON 数字无效");
        }
        if (pos_ < s_.size() && s_[pos_] == '.') {
            is_float = true;
            ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') throw JsonError("JSON 小数无效");
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            is_float = true;
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') throw JsonError("JSON 指数无效");
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        std::string_view raw = s_.substr(start, pos_ - start);
        JsonValue v;
        v.type = JsonValue::Type::Number;
        v.num_raw = std::string(raw);
        if (!is_float) {
            int64_t iv = 0;
            auto r = std::from_chars(raw.data(), raw.data() + raw.size(), iv);
            if (r.ec == std::errc{} && r.ptr == raw.data() + raw.size()) {
                v.is_int = true;
                v.num_int = iv;
                v.num_double = static_cast<double>(iv);
                return v;
            }
        }
        char* endp = nullptr;
        std::string tmp(raw);
        v.num_double = std::strtod(tmp.c_str(), &endp);
        v.is_int = false;
        return v;
    }

    JsonValue parse_value(int depth) {
        if (depth > max_depth_) throw JsonError("JSON 嵌套过深");
        skip_ws();
        char c = peek();
        if (c == 'n') {
            if (s_.substr(pos_, 4) == "null") { pos_ += 4; return JsonValue::make_null(); }
            throw JsonError("JSON 字面量无效");
        }
        if (c == 't') {
            if (s_.substr(pos_, 4) == "true") { pos_ += 4; return JsonValue::make_bool(true); }
            throw JsonError("JSON 字面量无效");
        }
        if (c == 'f') {
            if (s_.substr(pos_, 5) == "false") { pos_ += 5; return JsonValue::make_bool(false); }
            throw JsonError("JSON 字面量无效");
        }
        if (c == '"') return JsonValue::make_string(parse_string());
        if (c == '-' || (c >= '0' && c <= '9')) return parse_number();
        if (c == '[') {
            ++pos_;
            JsonValue arr = JsonValue::make_array();
            skip_ws();
            if (peek() == ']') { ++pos_; return arr; }
            while (true) {
                arr.arr_val.push_back(parse_value(depth + 1));
                skip_ws();
                char d = peek();
                if (d == ']') { ++pos_; return arr; }
                if (d != ',') throw JsonError("JSON 数组缺少逗号");
                ++pos_;
            }
        }
        if (c == '{') {
            ++pos_;
            JsonValue obj = JsonValue::make_object();
            std::unordered_set<std::string> seen;
            skip_ws();
            if (peek() == '}') { ++pos_; return obj; }
            while (true) {
                skip_ws();
                std::string key = parse_string();
                if (!seen.insert(key).second) {
                    obj.has_duplicate_keys = true;
                    if (reject_dups_) throw JsonError("存在重复字段");
                }
                skip_ws();
                if (peek() != ':') throw JsonError("JSON 对象缺少冒号");
                ++pos_;
                JsonValue val = parse_value(depth + 1);
                obj.obj_val.emplace_back(std::move(key), std::move(val));
                skip_ws();
                char d = peek();
                if (d == '}') { ++pos_; return obj; }
                if (d != ',') throw JsonError("JSON 对象缺少逗号");
                ++pos_;
            }
        }
        throw JsonError("JSON 字符无效");
    }
};

void append_indent(std::string& out, int level) {
    for (int i = 0; i < level * 2; ++i) out.push_back(' ');
}

void dump_impl(const JsonValue& v, std::string& out, bool pretty, int indent) {
    switch (v.type) {
        case JsonValue::Type::Null:
            out.append("null");
            break;
        case JsonValue::Type::Bool:
            out.append(v.bool_val ? "true" : "false");
            break;
        case JsonValue::Type::Number:
            if (!v.num_raw.empty()) out.append(v.num_raw);
            else if (v.is_int) out.append(std::to_string(v.num_int));
            else out.append(std::to_string(v.num_double));
            break;
        case JsonValue::Type::String:
            out.push_back('"');
            JsonValue::append_escaped(out, v.str_val);
            out.push_back('"');
            break;
        case JsonValue::Type::Array:
            if (v.arr_val.empty()) { out.append("[]"); break; }
            out.push_back('[');
            if (pretty) out.push_back('\n');
            for (size_t i = 0; i < v.arr_val.size(); ++i) {
                if (pretty) append_indent(out, indent + 1);
                dump_impl(v.arr_val[i], out, pretty, indent + 1);
                if (i + 1 < v.arr_val.size()) out.push_back(',');
                if (pretty) out.push_back('\n');
            }
            if (pretty) append_indent(out, indent);
            out.push_back(']');
            break;
        case JsonValue::Type::Object:
            if (v.obj_val.empty()) { out.append("{}"); break; }
            out.push_back('{');
            if (pretty) out.push_back('\n');
            for (size_t i = 0; i < v.obj_val.size(); ++i) {
                if (pretty) append_indent(out, indent + 1);
                out.push_back('"');
                JsonValue::append_escaped(out, v.obj_val[i].first);
                out.append(pretty ? "\": " : "\":");
                dump_impl(v.obj_val[i].second, out, pretty, indent + 1);
                if (i + 1 < v.obj_val.size()) out.push_back(',');
                if (pretty) out.push_back('\n');
            }
            if (pretty) append_indent(out, indent);
            out.push_back('}');
            break;
    }
}

} // namespace

void JsonValue::append_escaped(std::string& out, std::string_view s) {
    for (unsigned char c : s) {
        switch (c) {
            case '"': out.append("\\\""); break;
            case '\\': out.append("\\\\"); break;
            case '\b': out.append("\\b"); break;
            case '\f': out.append("\\f"); break;
            case '\n': out.append("\\n"); break;
            case '\r': out.append("\\r"); break;
            case '\t': out.append("\\t"); break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out.append(buf);
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
}

JsonValue JsonValue::parse(std::string_view input, int max_depth, bool reject_duplicates) {
    Parser p(input, max_depth, reject_duplicates);
    return p.parse_root();
}

std::string JsonValue::dump(bool pretty, int indent) const {
    std::string out;
    dump_impl(*this, out, pretty, indent);
    return out;
}

} // namespace lsm
