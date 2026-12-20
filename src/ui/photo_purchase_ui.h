#pragma once

#include "core/stock_service.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <functional>
#include <memory>

namespace lsm::ui {

class PhotoPurchaseWindow {
public:
    PhotoPurchaseWindow(StockService& service, std::function<void(bool committed)> on_closed);
    ~PhotoPurchaseWindow();

    void show_and_activate();
    void close();
    HWND hwnd() const noexcept { return hwnd_; }
    bool committed() const noexcept { return committed_; }

private:
    StockService& service_;
    std::function<void(bool)> on_closed_;
    HWND hwnd_ = nullptr;
    bool committed_ = false;
    int sort_listener_id_ = 0;

    struct Impl;
    std::unique_ptr<Impl> impl_;
    static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
};

} // namespace lsm::ui
