#pragma once

#include "core/stock_service.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <functional>
#include <memory>

namespace lsm::ui {

class SettingsWindow {
public:
    SettingsWindow(StockService& service, std::function<void(bool changed)> on_closed);
    ~SettingsWindow();

    void show_and_activate();
    void close();
    HWND hwnd() const noexcept { return hwnd_; }
    bool changed() const noexcept { return changed_; }

private:
    StockService& service_;
    std::function<void(bool)> on_closed_;
    HWND hwnd_ = nullptr;
    bool changed_ = false;

    struct Impl;
    std::unique_ptr<Impl> impl_;
    static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
};

} // namespace lsm::ui
