#include "core/utf8_util.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>
#include <shlwapi.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <stdexcept>

namespace lsm {

namespace {

bool is_ascii_space(unsigned char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
}

bool is_wide_space(wchar_t c) noexcept {
    if (c < 128) return is_ascii_space(static_cast<unsigned char>(c));
    WORD type = 0;
    return GetStringTypeW(CT_CTYPE1, &c, 1, &type) && (type & C1_SPACE) != 0;
}

std::wstring normalize_w(std::wstring_view ws, NORM_FORM form) {
    if (ws.empty()) return {};
    int est = NormalizeString(form, ws.data(), static_cast<int>(ws.size()), nullptr, 0);
    if (est <= 0) return std::wstring(ws);
    std::wstring buf(static_cast<size_t>(est), L'\0');
    int written = NormalizeString(form, ws.data(), static_cast<int>(ws.size()), buf.data(), est);
    if (written < 0) {
        if (GetLastError() == ERROR_INSUFFICIENT_BUFFER) {
            est = NormalizeString(form, ws.data(), static_cast<int>(ws.size()), nullptr, 0);
            if (est > 0) {
                buf.resize(static_cast<size_t>(est));
                written = NormalizeString(form, ws.data(), static_cast<int>(ws.size()), buf.data(), est);
            }
        }
        if (written < 0) return std::wstring(ws);
    }
    buf.resize(static_cast<size_t>(written));
    return buf;
}

std::wstring map_case_w(std::wstring_view ws, DWORD flags) {
    if (ws.empty()) return {};
    int need = LCMapStringEx(LOCALE_NAME_INVARIANT, flags, ws.data(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr, 0);
    if (need <= 0) return std::wstring(ws);
    std::wstring out(static_cast<size_t>(need), L'\0');
    int wrote = LCMapStringEx(LOCALE_NAME_INVARIANT, flags, ws.data(), static_cast<int>(ws.size()), out.data(), need, nullptr, nullptr, 0);
    if (wrote <= 0) return std::wstring(ws);
    out.resize(static_cast<size_t>(wrote));
    return out;
}

std::wstring trim_w(std::wstring_view ws) {
    size_t start = 0;
    size_t end = ws.size();
    while (start < end && is_wide_space(ws[start])) ++start;
    while (end > start && is_wide_space(ws[end - 1])) --end;
    return std::wstring(ws.substr(start, end - start));
}

} // namespace

// ---------- DateOnly ----------

bool DateOnly::is_leap(int y) noexcept {
    return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
}

int DateOnly::days_in_month(int y, int m) noexcept {
    static constexpr int kDays[12] = {31,28,31,30,31,30,31,31,30,31,30,31};
    if (m < 1 || m > 12) return 30;
    if (m == 2 && is_leap(y)) return 29;
    return kDays[m - 1];
}

// Howard Hinnant civil-from-days / days-from-civil
int64_t DateOnly::to_serial_days() const noexcept {
    int64_t y = year - (month <= 2 ? 1 : 0);
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t mp = month + (month > 2 ? -3 : 9);
    int64_t doy = (153 * mp + 2) / 5 + day - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

DateOnly DateOnly::from_serial_days(int64_t z) noexcept {
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    int d = static_cast<int>(doy - (153 * mp + 2) / 5 + 1);
    int m = static_cast<int>(mp + (mp < 10 ? 3 : -9));
    y += (m <= 2 ? 1 : 0);
    return {static_cast<int>(y), m, d};
}

DateOnly DateOnly::add_days(int d) const noexcept {
    return from_serial_days(to_serial_days() + d);
}

DateOnly DateOnly::add_months(int months) const noexcept {
    int total = year * 12 + (month - 1) + months;
    int ny = total >= 0 ? total / 12 : (total - 11) / 12;
    int nm = total - ny * 12 + 1;
    int nd = std::min(day, days_in_month(ny, nm));
    return {ny, nm, nd};
}

DateOnly DateOnly::add_years(int y) const noexcept {
    return add_months(y * 12);
}

std::string DateOnly::to_iso() const {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", year, month, day);
    return buf;
}

std::string DateOnly::to_compact() const {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04d%02d%02d", year, month, day);
    return buf;
}

bool DateOnly::try_parse(std::string_view s, DateOnly& out) noexcept {
    if (s.size() < 10) return false;
    int y = 0, m = 0, d = 0;
    if (s[4] != '-' || s[7] != '-') return false;
    auto r1 = std::from_chars(s.data(), s.data() + 4, y);
    auto r2 = std::from_chars(s.data() + 5, s.data() + 7, m);
    auto r3 = std::from_chars(s.data() + 8, s.data() + 10, d);
    if (r1.ec != std::errc{} || r2.ec != std::errc{} || r3.ec != std::errc{}) return false;
    if (y < 1 || y > 9999 || m < 1 || m > 12 || d < 1 || d > days_in_month(y, m)) return false;
    out = {y, m, d};
    return true;
}

DateOnly DateOnly::parse_or_min(std::string_view s) noexcept {
    DateOnly d;
    return try_parse(s, d) ? d : DateOnly{1, 1, 1};
}

std::string DateTimeParts::to_iso_o() const {
    char buf[64];
    int abs_off = tz_offset_minutes >= 0 ? tz_offset_minutes : -tz_offset_minutes;
    char sign = tz_offset_minutes >= 0 ? '+' : '-';
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d.%03d0000%c%02d:%02d",
        date.year, date.month, date.day, hour, minute, second, millisecond,
        sign, abs_off / 60, abs_off % 60);
    return buf;
}

std::string DateTimeParts::to_doc_number_prefix() const {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04d%02d%02d-%02d%02d%02d",
        date.year, date.month, date.day, hour, minute, second);
    return buf;
}

// ---------- UTF-8 / Wide ----------

std::wstring utf8_to_wide(std::string_view s) {
    if (s.empty()) return {};
    int need = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (need <= 0) return {};
    std::wstring out(static_cast<size_t>(need), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), need);
    return out;
}

std::string wide_to_utf8(std::wstring_view ws) {
    if (ws.empty()) return {};
    int need = WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (need <= 0) return {};
    std::string out(static_cast<size_t>(need), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), out.data(), need, nullptr, nullptr);
    return out;
}

std::string trim_utf8(std::string_view s) {
    if (s.empty()) return {};
    bool all_ascii = true;
    for (unsigned char c : s) {
        if (c >= 128) { all_ascii = false; break; }
    }
    if (all_ascii) {
        size_t a = 0, b = s.size();
        while (a < b && is_ascii_space(static_cast<unsigned char>(s[a]))) ++a;
        while (b > a && is_ascii_space(static_cast<unsigned char>(s[b - 1]))) --b;
        return std::string(s.substr(a, b - a));
    }
    return wide_to_utf8(trim_w(utf8_to_wide(s)));
}

std::string trim_chars(std::string_view s, std::string_view chars) {
    std::wstring ws = utf8_to_wide(s);
    std::wstring wc = utf8_to_wide(chars);
    size_t a = 0, b = ws.size();
    while (a < b && (is_wide_space(ws[a]) || wc.find(ws[a]) != std::wstring::npos)) ++a;
    while (b > a && (is_wide_space(ws[b - 1]) || wc.find(ws[b - 1]) != std::wstring::npos)) --b;
    return wide_to_utf8(std::wstring_view(ws).substr(a, b - a));
}

bool starts_with(std::string_view s, std::string_view prefix) noexcept {
    return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

bool ends_with(std::string_view s, std::string_view suffix) noexcept {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool contains(std::string_view s, std::string_view sub) noexcept {
    return s.find(sub) != std::string_view::npos;
}

bool equals_icase(std::string_view a, std::string_view b) {
    if (a.size() == b.size()) {
        bool all_ascii = true;
        for (size_t i = 0; i < a.size(); ++i) {
            if (static_cast<unsigned char>(a[i]) >= 128 || static_cast<unsigned char>(b[i]) >= 128) {
                all_ascii = false;
                break;
            }
        }
        if (all_ascii) {
            for (size_t i = 0; i < a.size(); ++i) {
                unsigned char ca = static_cast<unsigned char>(a[i]);
                unsigned char cb = static_cast<unsigned char>(b[i]);
                if (ca >= 'A' && ca <= 'Z') ca += 32;
                if (cb >= 'A' && cb <= 'Z') cb += 32;
                if (ca != cb) return false;
            }
            return true;
        }
    }
    return to_lower_invariant(a) == to_lower_invariant(b);
}

bool contains_icase(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) return true;
    if (haystack.empty()) return false;
    return to_lower_invariant(haystack).find(to_lower_invariant(needle)) != std::string::npos;
}

std::string replace_all(std::string_view s, std::string_view from, std::string_view to) {
    if (from.empty()) return std::string(s);
    std::string out;
    out.reserve(s.size());
    size_t pos = 0;
    while (true) {
        size_t found = s.find(from, pos);
        if (found == std::string_view::npos) {
            out.append(s.substr(pos));
            break;
        }
        out.append(s.substr(pos, found - pos));
        out.append(to);
        pos = found + from.size();
    }
    return out;
}

std::string normalize_form_c(std::string_view s) {
    if (s.empty()) return {};
    return wide_to_utf8(normalize_w(utf8_to_wide(s), NormalizationC));
}

std::string normalize_form_kc(std::string_view s) {
    if (s.empty()) return {};
    return wide_to_utf8(normalize_w(utf8_to_wide(s), NormalizationKC));
}

std::string to_upper_invariant(std::string_view s) {
    if (s.empty()) return {};
    return wide_to_utf8(map_case_w(utf8_to_wide(s), LCMAP_UPPERCASE));
}

std::string to_lower_invariant(std::string_view s) {
    if (s.empty()) return {};
    return wide_to_utf8(map_case_w(utf8_to_wide(s), LCMAP_LOWERCASE));
}

std::string rules_identity(std::string_view v) {
    auto ws = trim_w(normalize_w(utf8_to_wide(v), NormalizationKC));
    return wide_to_utf8(map_case_w(ws, LCMAP_UPPERCASE));
}

std::string rules_exact_identity(std::string_view v) {
    auto ws = trim_w(normalize_w(utf8_to_wide(v), NormalizationC));
    return wide_to_utf8(ws);
}

std::string rules_clean(std::string_view v) {
    return wide_to_utf8(trim_w(normalize_w(utf8_to_wide(v), NormalizationKC)));
}

std::string collapse_whitespace(std::string_view s) {
    std::wstring ws = utf8_to_wide(s);
    std::wstring out;
    out.reserve(ws.size());
    bool in_ws = true; // skip leading
    for (wchar_t c : ws) {
        if (is_wide_space(c)) {
            if (!in_ws) {
                out.push_back(L' ');
                in_ws = true;
            }
        } else {
            out.push_back(c);
            in_ws = false;
        }
    }
    if (!out.empty() && out.back() == L' ') out.pop_back();
    return wide_to_utf8(out);
}

std::string strip_all_whitespace(std::string_view s) {
    std::wstring ws = utf8_to_wide(s);
    std::wstring out;
    out.reserve(ws.size());
    for (wchar_t c : ws) {
        if (!is_wide_space(c)) out.push_back(c);
    }
    return wide_to_utf8(out);
}

std::vector<std::string> split_utf8(std::string_view s, std::string_view delim, bool remove_empty, bool trim_entries) {
    std::vector<std::string> out;
    if (delim.empty()) {
        std::string item = trim_entries ? trim_utf8(s) : std::string(s);
        if (!remove_empty || !item.empty()) out.push_back(std::move(item));
        return out;
    }
    size_t pos = 0;
    while (true) {
        size_t found = s.find(delim, pos);
        std::string_view piece = (found == std::string_view::npos) ? s.substr(pos) : s.substr(pos, found - pos);
        std::string item = trim_entries ? trim_utf8(piece) : std::string(piece);
        if (!remove_empty || !item.empty()) out.push_back(std::move(item));
        if (found == std::string_view::npos) break;
        pos = found + delim.size();
    }
    return out;
}

std::string join_utf8(const std::vector<std::string>& parts, std::string_view sep) {
    if (parts.empty()) return {};
    size_t total = 0;
    for (const auto& p : parts) total += p.size();
    total += sep.size() * (parts.size() - 1);
    std::string out;
    out.reserve(total);
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) out.append(sep);
        out.append(parts[i]);
    }
    return out;
}

size_t utf8_codepoint_length(std::string_view s) noexcept {
    size_t count = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0) != 0x80) ++count;
    }
    return count;
}

std::string utf8_substr_cp(std::string_view s, size_t start_cp, size_t count_cp) noexcept {
    size_t cp = 0;
    size_t byte_start = s.size();
    size_t byte_end = s.size();
    for (size_t i = 0; i < s.size(); ++i) {
        if ((static_cast<unsigned char>(s[i]) & 0xC0) != 0x80) {
            if (cp == start_cp) byte_start = i;
            if (cp == start_cp + count_cp) { byte_end = i; break; }
            ++cp;
        }
    }
    if (byte_start >= s.size()) return {};
    return std::string(s.substr(byte_start, byte_end - byte_start));
}

// ---------- Crypto / Encoding ----------

static constexpr char kHexLower[] = "0123456789abcdef";
static constexpr char kHexUpper[] = "0123456789ABCDEF";

std::string new_guid_n() {
    uint8_t bytes[16]{};
    BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    std::string out(32, '0');
    for (size_t i = 0; i < 16; ++i) {
        out[i * 2] = kHexLower[(bytes[i] >> 4) & 0xF];
        out[i * 2 + 1] = kHexLower[bytes[i] & 0xF];
    }
    return out;
}

std::string sha256_hex(const uint8_t* data, size_t len) {
    uint8_t digest[32]{};
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0) {
        if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
            if (len > 0) BCryptHashData(hash, const_cast<PUCHAR>(data), static_cast<ULONG>(len), 0);
            BCryptFinishHash(hash, digest, sizeof(digest), 0);
            BCryptDestroyHash(hash);
        }
        BCryptCloseAlgorithmProvider(alg, 0);
    }
    std::string out(64, '0');
    for (size_t i = 0; i < 32; ++i) {
        out[i * 2] = kHexUpper[(digest[i] >> 4) & 0xF];
        out[i * 2 + 1] = kHexUpper[digest[i] & 0xF];
    }
    return out;
}

std::string sha256_hex(const std::vector<uint8_t>& data) {
    return sha256_hex(data.data(), data.size());
}

std::string sha256_hex(std::string_view s) {
    return sha256_hex(reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

std::string sha256_file_hex(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        throw std::runtime_error("无法打开文件计算校验值: " + wide_to_utf8(path));
    }
    uint8_t digest[32]{};
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    bool ok = false;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0) {
        if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
            std::vector<uint8_t> buf(65536);
            DWORD read = 0;
            ok = true;
            while (ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &read, nullptr) && read > 0) {
                if (BCryptHashData(hash, buf.data(), read, 0) != 0) { ok = false; break; }
            }
            if (ok) ok = (BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0);
            BCryptDestroyHash(hash);
        }
        BCryptCloseAlgorithmProvider(alg, 0);
    }
    CloseHandle(h);
    if (!ok) throw std::runtime_error("计算文件校验值失败: " + wide_to_utf8(path));
    std::string out(64, '0');
    for (size_t i = 0; i < 32; ++i) {
        out[i * 2] = kHexUpper[(digest[i] >> 4) & 0xF];
        out[i * 2 + 1] = kHexUpper[digest[i] & 0xF];
    }
    return out;
}

static constexpr char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64_encode(const uint8_t* data, size_t len) {
    if (len == 0) return {};
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < len) v |= static_cast<uint32_t>(data[i + 1]) << 8;
        if (i + 2 < len) v |= static_cast<uint32_t>(data[i + 2]);
        out.push_back(kB64[(v >> 18) & 63]);
        out.push_back(kB64[(v >> 12) & 63]);
        out.push_back(i + 1 < len ? kB64[(v >> 6) & 63] : '=');
        out.push_back(i + 2 < len ? kB64[v & 63] : '=');
    }
    return out;
}

std::string base64_encode(const std::vector<uint8_t>& data) {
    return base64_encode(data.data(), data.size());
}

std::vector<uint8_t> base64_decode(std::string_view b64) {
    static const std::array<int8_t, 256> kTable = []() {
        std::array<int8_t, 256> t{};
        t.fill(-1);
        for (int i = 0; i < 26; ++i) {
            t[static_cast<unsigned char>('A' + i)] = static_cast<int8_t>(i);
            t[static_cast<unsigned char>('a' + i)] = static_cast<int8_t>(26 + i);
        }
        for (int i = 0; i < 10; ++i) t[static_cast<unsigned char>('0' + i)] = static_cast<int8_t>(52 + i);
        t[static_cast<unsigned char>('+')] = 62;
        t[static_cast<unsigned char>('/')] = 63;
        return t;
    }();
    std::vector<uint8_t> out;
    out.reserve((b64.size() * 3) / 4);
    uint32_t buf = 0;
    int bits = 0;
    for (unsigned char c : b64) {
        if (is_ascii_space(c)) continue;
        if (c == '=') break;
        int8_t val = kTable[c];
        if (val < 0) throw std::runtime_error("Invalid base64 character");
        buf = (buf << 6) | static_cast<uint32_t>(val);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<uint8_t>((buf >> bits) & 0xFF));
        }
    }
    return out;
}

// ---------- File & Path IO ----------

std::vector<uint8_t> read_all_bytes_non_locking(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        throw std::runtime_error("无法读取文件: " + wide_to_utf8(path));
    }
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0) {
        CloseHandle(h);
        throw std::runtime_error("无法获取文件大小");
    }
    std::vector<uint8_t> data(static_cast<size_t>(sz.QuadPart));
    size_t offset = 0;
    while (offset < data.size()) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(data.size() - offset, 64 * 1024 * 1024));
        DWORD read = 0;
        if (!ReadFile(h, data.data() + offset, chunk, &read, nullptr)) {
            CloseHandle(h);
            throw std::runtime_error("读取文件内容失败");
        }
        if (read == 0) break;
        offset += read;
    }
    data.resize(offset);
    CloseHandle(h);
    return data;
}

std::string read_all_text_utf8(const std::wstring& path) {
    auto bytes = read_all_bytes_non_locking(path);
    size_t start = 0;
    if (bytes.size() >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF) start = 3;
    return std::string(reinterpret_cast<const char*>(bytes.data() + start), bytes.size() - start);
}

void write_all_bytes_atomic(const std::wstring& path, const uint8_t* data, size_t len) {
    auto full = path_full_w(path);
    ensure_dir_w(path_parent_w(full));
    auto tmp = full + L"." + utf8_to_wide(new_guid_n()) + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) throw std::runtime_error("无法创建临时文件写入");
    size_t off = 0;
    bool ok = true;
    while (off < len) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - off, 64 * 1024 * 1024));
        DWORD written = 0;
        if (!WriteFile(h, data + off, chunk, &written, nullptr) || written != chunk) { ok = false; break; }
        off += written;
    }
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(tmp.c_str());
        throw std::runtime_error("写入文件失败");
    }
    if (!MoveFileExW(tmp.c_str(), full.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        throw std::runtime_error("替换目标文件失败");
    }
}

void write_all_text_utf8(const std::wstring& path, std::string_view text) {
    write_all_bytes_atomic(path, reinterpret_cast<const uint8_t*>(text.data()), text.size());
}

bool file_exists_w(const std::wstring& path) noexcept {
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool dir_exists_w(const std::wstring& path) noexcept {
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool ensure_dir_w(const std::wstring& path) {
    if (path.empty()) return false;
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path), ec);
    return dir_exists_w(path);
}

bool delete_dir_recursive_w(const std::wstring& path) noexcept {
    std::error_code ec;
    std::filesystem::remove_all(std::filesystem::path(path), ec);
    return !ec;
}

bool get_file_info_w(const std::wstring& path, int64_t& size_out, int64_t& last_write_ticks_out) noexcept {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return false;
    if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return false;
    ULARGE_INTEGER sz{};
    sz.LowPart = data.nFileSizeLow;
    sz.HighPart = data.nFileSizeHigh;
    size_out = static_cast<int64_t>(sz.QuadPart);
    ULARGE_INTEGER ft{};
    ft.LowPart = data.ftLastWriteTime.dwLowDateTime;
    ft.HighPart = data.ftLastWriteTime.dwHighDateTime;
    last_write_ticks_out = static_cast<int64_t>(ft.QuadPart);
    return true;
}

std::vector<std::wstring> list_files_recursive_w(const std::wstring& dir) {
    std::vector<std::wstring> out;
    if (!dir_exists_w(dir)) return out;
    std::error_code ec;
    for (const auto& e : std::filesystem::recursive_directory_iterator(std::filesystem::path(dir), ec)) {
        if (ec) break;
        if (e.is_regular_file(ec)) out.push_back(e.path().wstring());
    }
    return out;
}

std::vector<std::wstring> list_files_w(const std::wstring& dir, std::wstring_view pattern) {
    std::vector<std::wstring> out;
    if (!dir_exists_w(dir)) return out;
    std::wstring search = path_combine_w(dir, pattern);
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(search.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            out.push_back(path_combine_w(dir, fd.cFileName));
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return out;
}

std::wstring path_combine_w(std::wstring_view a, std::wstring_view b) {
    if (a.empty()) return std::wstring(b);
    if (b.empty()) return std::wstring(a);
    std::filesystem::path pa(a);
    pa /= std::filesystem::path(b);
    return pa.wstring();
}

std::wstring path_parent_w(std::wstring_view p) {
    return std::filesystem::path(p).parent_path().wstring();
}

std::wstring path_filename_w(std::wstring_view p) {
    return std::filesystem::path(p).filename().wstring();
}

std::wstring path_extension_lower_w(std::wstring_view p) {
    auto ext = std::filesystem::path(p).extension().wstring();
    for (auto& c : ext) {
        if (c >= L'A' && c <= L'Z') c += 32;
    }
    return ext;
}

std::wstring path_full_w(std::wstring_view p) {
    if (p.empty()) return {};
    DWORD need = GetFullPathNameW(std::wstring(p).c_str(), 0, nullptr, nullptr);
    if (need == 0) return std::wstring(p);
    std::wstring buf(need, L'\0');
    DWORD wrote = GetFullPathNameW(std::wstring(p).c_str(), need, buf.data(), nullptr);
    if (wrote == 0) return std::wstring(p);
    buf.resize(wrote);
    return buf;
}

std::wstring path_relative_slash_w(std::wstring_view base, std::wstring_view target) {
    std::error_code ec;
    auto rel = std::filesystem::relative(std::filesystem::path(target), std::filesystem::path(base), ec);
    auto s = ec ? std::wstring(target) : rel.wstring();
    std::replace(s.begin(), s.end(), L'\\', L'/');
    return s;
}

bool is_path_rooted_w(std::wstring_view p) noexcept {
    if (p.empty()) return false;
    if (p[0] == L'\\' || p[0] == L'/') return true;
    if (p.size() >= 2 && p[1] == L':') return true;
    return false;
}

std::wstring trim_trailing_sep_w(std::wstring_view p) {
    std::wstring s(p);
    while (s.size() > 3 && (s.back() == L'\\' || s.back() == L'/')) s.pop_back();
    if (s.size() == 2 && s[1] == L':') s.push_back(L'\\');
    return s;
}

// ---------- Date/Time ----------

DateTimeParts local_now_parts() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    TIME_ZONE_INFORMATION tzi{};
    DWORD tz_id = GetTimeZoneInformation(&tzi);
    int bias = tzi.Bias;
    if (tz_id == TIME_ZONE_ID_DAYLIGHT) bias += tzi.DaylightBias;
    else if (tz_id == TIME_ZONE_ID_STANDARD) bias += tzi.StandardBias;
    return {
        {st.wYear, st.wMonth, st.wDay},
        st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
        -bias
    };
}

DateOnly local_today() {
    return local_now_parts().date;
}

bool parse_iso_datetime_parts(std::string_view s, DateTimeParts& out) noexcept {
    DateOnly d;
    if (!DateOnly::try_parse(s, d)) return false;
    out = {};
    out.date = d;
    if (s.size() >= 19 && (s[10] == 'T' || s[10] == ' ')) {
        int h = 0, mi = 0, sec = 0;
        if (std::from_chars(s.data() + 11, s.data() + 13, h).ec == std::errc{} &&
            std::from_chars(s.data() + 14, s.data() + 16, mi).ec == std::errc{} &&
            std::from_chars(s.data() + 17, s.data() + 19, sec).ec == std::errc{}) {
            out.hour = h;
            out.minute = mi;
            out.second = sec;
        }
        size_t pos = 19;
        if (pos < s.size() && s[pos] == '.') {
            ++pos;
            int ms = 0, digits = 0;
            while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') {
                if (digits < 3) ms = ms * 10 + (s[pos] - '0');
                ++digits;
                ++pos;
            }
            while (digits < 3) { ms *= 10; ++digits; }
            out.millisecond = ms;
        }
        if (pos < s.size() && (s[pos] == '+' || s[pos] == '-')) {
            int sign = s[pos] == '+' ? 1 : -1;
            ++pos;
            int oh = 0, om = 0;
            if (pos + 2 <= s.size()) std::from_chars(s.data() + pos, s.data() + pos + 2, oh);
            if (pos + 5 <= s.size() && s[pos + 2] == ':') std::from_chars(s.data() + pos + 3, s.data() + pos + 5, om);
            out.tz_offset_minutes = sign * (oh * 60 + om);
        }
    }
    return true;
}

int64_t iso_to_epoch_ms(std::string_view s) noexcept {
    DateTimeParts p;
    if (!parse_iso_datetime_parts(s, p)) return 0;
    int64_t days = p.date.to_serial_days();
    int64_t ms = days * 86400000LL + (p.hour * 3600LL + p.minute * 60LL + p.second) * 1000LL + p.millisecond;
    ms -= static_cast<int64_t>(p.tz_offset_minutes) * 60000LL;
    return ms;
}

std::string format_doc_time_label(std::string_view occurred_at_iso, DateOnly today) {
    DateTimeParts p;
    if (!parse_iso_datetime_parts(occurred_at_iso, p)) return std::string(occurred_at_iso);
    char buf[32];
    if (p.date == today) {
        std::snprintf(buf, sizeof(buf), "今天 %02d:%02d", p.hour, p.minute);
    } else if (p.date == today.add_days(-1)) {
        std::snprintf(buf, sizeof(buf), "昨天 %02d:%02d", p.hour, p.minute);
    } else {
        std::snprintf(buf, sizeof(buf), "%02d-%02d %02d:%02d", p.date.month, p.date.day, p.hour, p.minute);
    }
    return buf;
}

bool try_parse_uint_digits(std::string_view s, int64_t min_val, int64_t max_val, int64_t& out) noexcept {
    out = 0;
    if (s.empty()) return false;
    int64_t v = 0;
    for (unsigned char c : s) {
        if (c < '0' || c > '9') return false;
        if (v > (max_val - (c - '0')) / 10) return false;
        v = v * 10 + (c - '0');
    }
    if (v < min_val || v > max_val) return false;
    out = v;
    return true;
}

} // namespace lsm
