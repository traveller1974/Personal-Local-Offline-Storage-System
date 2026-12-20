#pragma once

#include "core/stock_service.h"
#include <atomic>
#include <string>
#include <vector>

namespace lsm {

struct ExportOptions {
    std::vector<std::string> columns; // empty = all defaults
    GroupFields group;
    bool summary_only = false;
};

namespace ExcelExporter {
    const std::vector<std::string>& ledger_columns();
    const std::vector<std::string>& inventory_columns();

    void export_ledger(StockService& service, const QueryFilter& filter, const std::wstring& destination,
                       const ExportOptions& options = {}, std::atomic<bool>* cancel_flag = nullptr);

    void export_inventory(StockService& service, const std::optional<ProductFilter>& filter,
                          std::string_view search, const std::wstring& destination,
                          const ExportOptions& options = {}, std::atomic<bool>* cancel_flag = nullptr);
} // namespace ExcelExporter

} // namespace lsm
