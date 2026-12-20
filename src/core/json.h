#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lsm {

class JsonError : public std::runtime_error {
public:
    explicit JsonError(const std::string& msg) : std::runtime_error(msg) {}
};

struct JsonValue {
    enum class Type { Null, Bool, Number, String, Array, Object };

    Type type = Type::Null;
    bool bool_val = false;
    std::string num_raw;
    double num_double = 0.0;
    int64_t num_int = 0;
    bool is_int = false;
    std::string str_val;
    std::vector<JsonValue> arr_val;
    // Preserves insertion order AND detects duplicate keys during parse
    std::vector<std::pair<std::string, JsonValue>> obj_val;
    bool has_duplicate_keys = false;

    static JsonValue make_null() { return {}; }
    static JsonValue make_bool(bool b) { JsonValue v; v.type = Type::Bool; v.bool_val = b; return v; }
    static JsonValue make_int(int64_t n) {
        JsonValue v; v.type = Type::Number; v.is_int = true; v.num_int = n;
        v.num_double = static_cast<double>(n); v.num_raw = std::to_string(n); return v;
    }
    static JsonValue make_double(double d) {
        JsonValue v; v.type = Type::Number; v.num_double = d;
        v.num_raw = std::to_string(d); return v;
    }
    static JsonValue make_string(std::string s) {
        JsonValue v; v.type = Type::String; v.str_val = std::move(s); return v;
    }
    static JsonValue make_array() { JsonValue v; v.type = Type::Array; return v; }
    static JsonValue make_object() { JsonValue v; v.type = Type::Object; return v; }

    bool is_null() const noexcept { return type == Type::Null; }
    bool is_bool() const noexcept { return type == Type::Bool; }
    bool is_number() const noexcept { return type == Type::Number; }
    bool is_string() const noexcept { return type == Type::String; }
    bool is_array() const noexcept { return type == Type::Array; }
    bool is_object() const noexcept { return type == Type::Object; }

    const JsonValue* find(std::string_view key) const noexcept {
        if (type != Type::Object) return nullptr;
        for (const auto& [k, v] : obj_val) {
            if (k == key) return &v;
        }
        return nullptr;
    }

    JsonValue* find(std::string_view key) noexcept {
        if (type != Type::Object) return nullptr;
        for (auto& [k, v] : obj_val) {
            if (k == key) return &v;
        }
        return nullptr;
    }

    void set(std::string key, JsonValue val) {
        type = Type::Object;
        for (auto& [k, v] : obj_val) {
            if (k == key) { v = std::move(val); return; }
        }
        obj_val.emplace_back(std::move(key), std::move(val));
    }

    void push(JsonValue val) {
        type = Type::Array;
        arr_val.push_back(std::move(val));
    }

    std::string get_string(std::string_view key, const std::string& def = "") const {
        if (const auto* p = find(key); p && p->is_string()) return p->str_val;
        return def;
    }
    bool get_bool(std::string_view key, bool def = false) const {
        if (const auto* p = find(key); p && p->is_bool()) return p->bool_val;
        return def;
    }
    int64_t get_int(std::string_view key, int64_t def = 0) const {
        if (const auto* p = find(key); p && p->is_number()) return p->is_int ? p->num_int : static_cast<int64_t>(p->num_double);
        return def;
    }

    // Strict parse with duplicate-key rejection (reject_duplicates=true throws on duplicate keys)
    static JsonValue parse(std::string_view input, int max_depth = 64, bool reject_duplicates = false);
    std::string dump(bool pretty = false, int indent = 0) const;

    static void append_escaped(std::string& out, std::string_view s);
};

} // namespace lsm
