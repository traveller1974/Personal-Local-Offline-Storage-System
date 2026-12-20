#pragma once

#include "core/stock_service.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <memory>

namespace lsm::ui {

class MainWindow {
public:
    explicit MainWindow(std::unique_ptr<StockService> service);
    ~MainWindow();

    bool create(HINSTANCE hinst, int show_cmd);
    HWND hwnd() const noexcept { return hwnd_; }

private:
    std::unique_ptr<StockService> service_;
    HWND hwnd_ = nullptr;
    int sort_listener_id_ = 0;

    struct Impl;
    std::unique_ptr<Impl> impl_;
    static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
};

} // namespace lsm::ui
