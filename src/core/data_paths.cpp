#include "core/data_paths.h"
#include "core/utf8_util.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shlobj.h>

namespace lsm {

namespace {

std::wstring get_env_w(const wchar_t* name) {
    DWORD need = GetEnvironmentVariableW(name, nullptr, 0);
    if (need == 0) return {};
    std::wstring buf(need, L'\0');
    DWORD wrote = GetEnvironmentVariableW(name, buf.data(), need);
    if (wrote == 0) return {};
    buf.resize(wrote);
    return buf;
}

std::wstring get_local_app_data() {
    auto env = get_env_w(L"LOCALAPPDATA");
    bool blank = true;
    for (wchar_t c : env) {
        if (c != L' ' && c != L'\t' && c != L'\r' && c != L'\n') { blank = false; break; }
    }
    if (!blank) return env;
    PWSTR p = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p)) && p) {
        std::wstring res(p);
        CoTaskMemFree(p);
        return res;
    }
    return {};
}

std::wstring get_system_temp() {
    wchar_t buf[MAX_PATH + 1]{};
    DWORD n = GetTempPathW(MAX_PATH, buf);
    return n > 0 ? std::wstring(buf, n) : L".";
}

bool is_blank_w(const std::wstring& s) {
    for (wchar_t c : s) {
        if (c != L' ' && c != L'\t' && c != L'\r' && c != L'\n') return false;
    }
    return true;
}

} // namespace

std::wstring DataPaths::resolve_root(const std::wstring& override_dir, const std::wstring& local_app_data) {
    if (is_blank_w(override_dir)) {
        return path_full_w(path_combine_w(local_app_data, L"LocalStockManager"));
    }
    size_t a = 0, b = override_dir.size();
    while (a < b && (override_dir[a] == L' ' || override_dir[a] == L'\t')) ++a;
    while (b > a && (override_dir[b - 1] == L' ' || override_dir[b - 1] == L'\t')) --b;
    return trim_trailing_sep_w(path_full_w(override_dir.substr(a, b - a)));
}

std::wstring DataPaths::resolve_temp(const std::wstring& override_dir, const std::wstring& system_temp) {
    if (is_blank_w(override_dir)) {
        return trim_trailing_sep_w(path_full_w(system_temp));
    }
    return path_combine_w(resolve_root(override_dir, L""), L"Temp");
}

std::wstring DataPaths::root_from_environment() {
    auto ov = get_env_w(kEnvVar);
    if (!is_blank_w(ov)) return resolve_root(ov, L"");
    return resolve_root(L"", get_local_app_data());
}

std::wstring DataPaths::data_directory_from_environment() {
    return path_combine_w(root_from_environment(), L"Data");
}

std::wstring DataPaths::temp_directory_from_environment() {
    return resolve_temp(get_env_w(kEnvVar), get_system_temp());
}

std::wstring DataPaths::settings_directory_for(const std::wstring& data_dir) {
    return path_combine_w(path_parent_w(trim_trailing_sep_w(data_dir)), L"Settings");
}

std::wstring DataPaths::auto_backups_directory_for(const std::wstring& data_dir) {
    return path_combine_w(path_parent_w(trim_trailing_sep_w(data_dir)), L"AutoBackups");
}

std::wstring DataPaths::protection_backups_directory_for(const std::wstring& data_dir) {
    return path_combine_w(path_parent_w(trim_trailing_sep_w(data_dir)), L"ProtectionBackups");
}

} // namespace lsm
