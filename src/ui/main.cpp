#include "core/data_paths.h"
#include "core/stock_service.h"
#include "core/utf8_util.h"
#include "ui/main_window.h"
#include "ui/theme.h"

#include <commctrl.h>
#include <objbase.h>

namespace {

void log_crash(const char* tag, const char* detail) {
    try {
        auto dir = lsm::DataPaths::data_directory_from_environment();
        lsm::ensure_dir_w(dir);
        auto p = lsm::path_combine_w(dir, L"maintenance.log");
        HANDLE h = CreateFileW(p.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return;
        std::string line = lsm::local_now_parts().to_iso_o() + " [" + tag + "] " + detail + "\r\n";
        DWORD w = 0;
        WriteFile(h, line.data(), static_cast<DWORD>(line.size()), &w, nullptr);
        CloseHandle(h);
    } catch (...) {}
}

LONG WINAPI unhandled_seh(EXCEPTION_POINTERS*) {
    log_crash("未捕获异常", "SEH fatal error");
    MessageBoxW(nullptr,
        L"软件刚才遇到了一个意外问题，原来的账没有丢。\n\n重新打开即可继续使用。",
        L"本地库存管理", MB_OK | MB_ICONWARNING);
    return EXCEPTION_EXECUTE_HANDLER;
}

} // namespace

int WINAPI wWinMain(HINSTANCE hinst, HINSTANCE, PWSTR, int show_cmd) {
    SetUnhandledExceptionFilter(unhandled_seh);

    // Single-instance mutex matching NSIS installer.nsi
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\LocalStockManager");
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        MessageBoxW(nullptr, L"库存管理已经打开了，不用再开一个。", L"本地库存管理", MB_OK | MB_ICONINFORMATION);
        CloseHandle(mutex);
        return 0;
    }

    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_DATE_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    lsm::ui::init_gdiplus_once();

    int exit_code = 0;
    try {
        auto data_dir = lsm::DataPaths::data_directory_from_environment();
        auto service = std::make_unique<lsm::StockService>(data_dir);

        lsm::ui::MainWindow win(std::move(service));
        if (win.create(hinst, show_cmd)) {
            MSG msg{};
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            exit_code = static_cast<int>(msg.wParam);
        }
    } catch (const lsm::BusinessException& ex) {
        lsm::ui::show_warn(nullptr, ex.what(), "打不开库存");
        exit_code = 1;
    } catch (const std::exception& ex) {
        log_crash("启动异常", ex.what());
        MessageBoxW(nullptr, L"打不开库存数据，请关掉其他占用窗口后再试；如果还是打不开，请联系儿子查看。",
            L"打不开库存", MB_OK | MB_ICONWARNING);
        exit_code = 1;
    }

    lsm::ui::app_theme().destroy();
    lsm::ui::shutdown_gdiplus();
    if (mutex) {
        ReleaseMutex(mutex);
        CloseHandle(mutex);
    }
    return exit_code;
}
