#pragma once

#include <string>

namespace lsm {

struct DataPaths {
    static constexpr const wchar_t* kEnvVar = L"LOCALSTOCKMANAGER_DATA_DIR";

    static std::wstring root_from_environment();
    static std::wstring data_directory_from_environment();
    static std::wstring temp_directory_from_environment();
    static std::wstring settings_directory_for(const std::wstring& data_dir);
    static std::wstring auto_backups_directory_for(const std::wstring& data_dir);
    static std::wstring protection_backups_directory_for(const std::wstring& data_dir);
    static std::wstring resolve_root(const std::wstring& override_dir, const std::wstring& local_app_data);
    static std::wstring resolve_temp(const std::wstring& override_dir, const std::wstring& system_temp);
};

} // namespace lsm
