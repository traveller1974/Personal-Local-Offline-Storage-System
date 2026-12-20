#pragma once

#include "core/stock_service.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <functional>
#include <optional>

namespace lsm::ui {

namespace WholesaleDialog {
    std::optional<WholesalePartner> quick_create_partner(HWND owner, StockService& service, const std::string& initial_township = "");
    std::optional<WholesalePartner> edit_partner_dialog(HWND owner, StockService& service, const WholesalePartner* existing, const std::string& initial_township = "");
    bool manage_partners(HWND owner, StockService& service);
} // namespace WholesaleDialog

class WholesaleOrderWindow {
public:
    WholesaleOrderWindow(StockService& service, const Product* initial_product,
                         std::function<void(bool committed)> on_closed);
    ~WholesaleOrderWindow();

    void show_and_activate();
    void close();
    HWND hwnd() const noexcept { return hwnd_; }
    bool committed() const noexcept { return committed_; }

private:
    StockService& service_;
    std::optional<Product> initial_product_;
    std::function<void(bool)> on_closed_;
    HWND hwnd_ = nullptr;
    bool committed_ = false;
    int sort_listener_id_ = 0;

    static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace lsm::ui
