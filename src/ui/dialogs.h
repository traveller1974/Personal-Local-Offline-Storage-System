#pragma once

#include "core/stock_service.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <string>

namespace lsm::ui::Dialogs {

bool confirm(HWND owner, const std::string& title, const std::string& message,
             const std::string& confirm_text, const std::string& cancel_text, bool danger = false);

bool pick_and_save_product_photo(HWND owner, StockService& service, const Product& product);
bool show_photo_viewer(HWND owner, StockService& service, const Product& product);
void show_attachment_viewer(HWND owner, StockService& service, const DocumentRecord& doc);

bool purchase(HWND owner, StockService& service, const Product& product);
bool sale(HWND owner, StockService& service, const Product& product, std::string* warning_out = nullptr);
bool transfer(HWND owner, StockService& service, const Product& product);
bool adjust(HWND owner, StockService& service, const Product& product);
bool missing_mark(HWND owner, StockService& service, const Product& product);
bool product_detail(HWND owner, StockService& service, const Product& product);
bool new_product(HWND owner, StockService& service,
                 const std::string& title = "新建货品并进货",
                 const std::string& default_quantity = "0");
bool new_accessory(HWND owner, StockService& service);
bool void_recent(HWND owner, StockService& service);
bool void_document(HWND owner, StockService& service, const DocumentRecord& doc);

} // namespace lsm::ui::Dialogs
