#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace lsm {

struct DateOnly {
    int year = 1;
    int month = 1;
    int day = 1;

    constexpr bool operator==(const DateOnly&) const = default;
    constexpr auto operator<=>(const DateOnly& o) const noexcept {
        if (year != o.year) return year <=> o.year;
        if (month != o.month) return month <=> o.month;
        return day <=> o.day;
    }

    static bool is_leap(int y) noexcept;
    static int days_in_month(int y, int m) noexcept;
    int64_t to_serial_days() const noexcept;
    static DateOnly from_serial_days(int64_t days) noexcept;
    DateOnly add_days(int d) const noexcept;
    DateOnly add_months(int m) const noexcept;
    DateOnly add_years(int y) const noexcept;
    std::string to_iso() const; // yyyy-MM-dd
    std::string to_compact() const; // yyyyMMdd
    static bool try_parse(std::string_view s, DateOnly& out) noexcept;
    static DateOnly parse_or_min(std::string_view s) noexcept;
};

struct DateTimeParts {
    DateOnly date;
    int hour = 0;
    int minute = 0;
    int second = 0;
    int millisecond = 0;
    int tz_offset_minutes = 0; // local - UTC

    std::string to_iso_o() const; // yyyy-MM-ddTHH:mm:ss.fff+08:00
    std::string to_doc_number_prefix() const; // yyyyMMdd-HHmmss
};

std::wstring utf8_to_wide(std::string_view s);
std::string wide_to_utf8(std::wstring_view ws);

std::string trim_utf8(std::string_view s);
std::string trim_chars(std::string_view s, std::string_view chars_to_trim);
bool starts_with(std::string_view s, std::string_view prefix) noexcept;
bool ends_with(std::string_view s, std::string_view suffix) noexcept;
bool contains(std::string_view s, std::string_view sub) noexcept;
bool equals_icase(std::string_view a, std::string_view b);
bool contains_icase(std::string_view haystack, std::string_view needle);
std::string replace_all(std::string_view s, std::string_view from, std::string_view to);

std::string normalize_form_c(std::string_view s);
std::string normalize_form_kc(std::string_view s);
std::string to_upper_invariant(std::string_view s);
std::string to_lower_invariant(std::string_view s);

// Exact matches to C# Rules.*
std::string rules_identity(std::string_view v);       // FormKC + trim + upper
std::string rules_exact_identity(std::string_view v); // FormC + trim
std::string rules_clean(std::string_view v);          // FormKC + trim

// Whitespace helpers
std::string collapse_whitespace(std::string_view s);
std::string strip_all_whitespace(std::string_view s);
std::vector<std::string> split_utf8(std::string_view s, std::string_view delim, bool remove_empty = false, bool trim_entries = false);
std::string join_utf8(const std::vector<std::string>& parts, std::string_view sep);
size_t utf8_codepoint_length(std::string_view s) noexcept;
std::string utf8_substr_cp(std::string_view s, size_t start_cp, size_t count_cp) noexcept;

// Crypto / encoding helpers
std::string new_guid_n(); // 32 lowercase hex
std::string sha256_hex(const uint8_t* data, size_t len);
std::string sha256_hex(const std::vector<uint8_t>& data);
std::string sha256_hex(std::string_view s);
std::string sha256_file_hex(const std::wstring& path);
std::string base64_encode(const uint8_t* data, size_t len);
std::string base64_encode(const std::vector<uint8_t>& data);
std::vector<uint8_t> base64_decode(std::string_view b64);

// Non-locking file IO helpers (FileShare.ReadWrite | FileShare.Delete)
std::vector<uint8_t> read_all_bytes_non_locking(const std::wstring& path);
std::string read_all_text_utf8(const std::wstring& path);
void write_all_bytes_atomic(const std::wstring& path, const uint8_t* data, size_t len);
void write_all_text_utf8(const std::wstring& path, std::string_view text);
bool file_exists_w(const std::wstring& path) noexcept;
bool dir_exists_w(const std::wstring& path) noexcept;
bool ensure_dir_w(const std::wstring& path);
bool delete_dir_recursive_w(const std::wstring& path) noexcept;
bool get_file_info_w(const std::wstring& path, int64_t& size_out, int64_t& last_write_ticks_out) noexcept;
std::vector<std::wstring> list_files_recursive_w(const std::wstring& dir);
std::vector<std::wstring> list_files_w(const std::wstring& dir, std::wstring_view pattern = L"*");
std::wstring path_combine_w(std::wstring_view a, std::wstring_view b);
std::wstring path_parent_w(std::wstring_view p);
std::wstring path_filename_w(std::wstring_view p);
std::wstring path_extension_lower_w(std::wstring_view p);
std::wstring path_full_w(std::wstring_view p);
std::wstring path_relative_slash_w(std::wstring_view base, std::wstring_view target);
bool is_path_rooted_w(std::wstring_view p) noexcept;
std::wstring trim_trailing_sep_w(std::wstring_view p);

DateTimeParts local_now_parts();
DateOnly local_today();
bool parse_iso_datetime_parts(std::string_view s, DateTimeParts& out) noexcept;
int64_t iso_to_epoch_ms(std::string_view s) noexcept;

// Format relative date string for human display
std::string format_doc_time_label(std::string_view occurred_at_iso, DateOnly today);

// Fast integer parsing matching C# IntegerInput.TryParse (ASCII digits only)
bool try_parse_uint_digits(std::string_view s, int64_t min_val, int64_t max_val, int64_t& out) noexcept;

} // namespace lsm
