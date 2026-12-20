#include "core/data_paths.h"
#include "core/excel_exporter.h"
#include "core/json.h"
#include "core/sqlite_util.h"
#include "core/stock_service.h"
#include "core/utf8_util.h"
#include "core/zip_codec.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <atomic>
#include <chrono>
#include <cstring>
#include <iostream>
#include <thread>

using namespace lsm;

namespace {

struct FixedClock : IClock {
    DateTimeParts cur{{2026, 10, 5}, 12, 0, 0, 0, 480};
    DateTimeParts now() const override { return cur; }
    DateOnly today() const override { return cur.date; }
};

double ms_since(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

int64_t count_xml_rows(const std::wstring& xlsx_path) {
    ZipReader zr(xlsx_path);
    auto xml = zr.read_entry_by_name("xl/worksheets/sheet1.xml");
    int64_t rows = 0;
    const char* p = reinterpret_cast<const char*>(xml.data());
    const char* end = p + xml.size();
    while ((p = static_cast<const char*>(std::memchr(p, '<', static_cast<size_t>(end - p)))) != nullptr) {
        if (end - p >= 5 && std::memcmp(p, "<row ", 5) == 0) ++rows;
        ++p;
    }
    return rows;
}

} // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::wstring keep_xlsx;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--keep-xlsx") == 0) keep_xlsx = utf8_to_wide(argv[i + 1]);
    }
    auto out_dir = path_combine_w(DataPaths::temp_directory_from_environment(), utf8_to_wide("lsm-native-bench-" + new_guid_n()));
    ensure_dir_w(out_dir);
    struct Clean { std::wstring d; ~Clean() { delete_dir_recursive_w(d); } } cl{out_dir};

    auto clock = std::make_shared<FixedClock>();
    StockService svc(out_dir, clock);
    {
        sql::DbGuard cn(svc.open_raw_connection_for_bench());
        sql::TxGuard tx(cn);
        sql::exec_sql(cn, R"SQL(
            WITH RECURSIVE n(x) AS(VALUES(1) UNION ALL SELECT x+1 FROM n WHERE x<1000)
            INSERT INTO Product(Id,Name,Spec,Unit,NameKey,SpecKey,Active,Type,Color,MaterialCode,Complete,ColorKey,CodeKey,LastUsed)
            SELECT x,'货'||(x%10),'S'||(x%20),CASE x%4 WHEN 0 THEN '辆' WHEN 1 THEN '组' WHEN 2 THEN '个' ELSE '件' END,
            '货'||(x%10),'S'||(x%20),1,CASE x%4 WHEN 0 THEN 'Vehicle' WHEN 1 THEN 'Battery' WHEN 2 THEN 'Charger' ELSE 'Accessory' END,
            CASE WHEN x%4 IN(0,3) THEN 'C'||(x%3) ELSE '' END,printf('%06d',x),1,
            CASE WHEN x%4 IN(0,3) THEN 'C'||(x%3) ELSE '' END,printf('%06d',x),'2026-10-05' FROM n;
            INSERT INTO StockBalance SELECT Id,0,0 FROM Product;
            INSERT INTO CarryForward SELECT Id,0,0 FROM Product;
            WITH RECURSIVE n(x) AS(VALUES(0) UNION ALL SELECT x+1 FROM n WHERE x<9999)
            INSERT INTO Document(Id,Number,Kind,Channel,Status,BusinessDate,OccurredAt,SubmissionKey)
            SELECT 'd'||x,'N'||x,'Purchase','厂家','Valid','2026-10-05','2026-10-05T12:00:00+08:00','key'||x FROM n;
            WITH RECURSIVE n(x) AS(VALUES(0) UNION ALL SELECT x+1 FROM n WHERE x<199999)
            INSERT INTO DocumentLine(DocumentId,ProductId,Name,Spec,Unit,Quantity,WarehouseDelta,StoreDelta,LineOrder,Type,Color,MaterialCode,Marker,RawUnit)
            SELECT 'd'||(x/20),p.Id,p.Name,p.Spec,p.Unit,1,1,0,x%20+1,p.Type,p.Color,p.MaterialCode,'A',
            CASE p.Type WHEN 'Vehicle' THEN 'PC' WHEN 'Battery' THEN 'PAA' WHEN 'Charger' THEN 'PC' ELSE 'Z1' END
            FROM n JOIN Product p ON p.Id=x%1000+1;
            UPDATE StockBalance SET Warehouse=200;
        )SQL");
        tx.commit();
    }
    svc.validate_integrity();

    ProductFilter pf;
    pf.types = {ProductType::Vehicle};
    pf.names = {"货0", "货4"};
    pf.specs = {"S0", "S4"};
    pf.colors = {"C0", "C1"};

    QueryFilter filter;
    filter.start = clock->today();
    filter.end = clock->today();
    filter.products = pf;

    // Warm up
    svc.query_page(filter, 0, 100);
    svc.summarize(GroupFields{true, false, true}, std::nullopt, "", filter);

    auto t0 = std::chrono::steady_clock::now();
    auto page = svc.query_page(filter, 2, 100);
    double query_ms = ms_since(t0);

    t0 = std::chrono::steady_clock::now();
    auto groups = svc.summarize(GroupFields{true, false, true}, std::nullopt, "", filter);
    double summary_ms = ms_since(t0);

    QueryFilter all;
    all.start = clock->today();
    all.end = clock->today();
    auto xlsx = path_combine_w(out_dir, L"200000-lines.xlsx");
    t0 = std::chrono::steady_clock::now();
    ExcelExporter::export_ledger(svc, all, xlsx);
    double export_ms = ms_since(t0);

    int64_t rows = count_xml_rows(xlsx);

    // Cancellation verification
    auto cancelled_xlsx = path_combine_w(out_dir, L"cancelled.xlsx");
    write_all_text_utf8(cancelled_xlsx, "preserve");
    std::atomic<bool> cancel_flag{false};
    std::thread canceller([&]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        cancel_flag.store(true);
    });
    bool cancel_ok = false;
    try {
        ExcelExporter::export_ledger(svc, all, cancelled_xlsx, {}, &cancel_flag);
    } catch (const OperationCancelledException&) {
        cancel_ok = (read_all_text_utf8(cancelled_xlsx) == "preserve");
    }
    canceller.join();

    int64_t xlsx_size = 0, dummy = 0;
    get_file_info_w(xlsx, xlsx_size, dummy);
    if (!keep_xlsx.empty()) CopyFileW(xlsx.c_str(), keep_xlsx.c_str(), FALSE);

    std::cout << "=== 200,000-Row Benchmark (Native C++20 vs C# .NET 11 WPF) ===\n"
              << "queryMs:   " << query_ms << " ms   (WPF baseline: 163.33 ms, speedup: " << (163.3302 / query_ms) << "x)\n"
              << "summaryMs: " << summary_ms << " ms   (WPF baseline: 183.09 ms, speedup: " << (183.0922 / summary_ms) << "x)\n"
              << "exportMs:  " << export_ms << " ms   (WPF baseline: 5644.78 ms, speedup: " << (5644.7828 / export_ms) << "x)\n"
              << "pageItems: " << page.items.size() << ", totalMatch: " << page.count << ", summaryGroups: " << groups.size() << "\n"
              << "exportRows: " << (rows - 1) << " (expected 200000), xlsxBytes: " << xlsx_size << "\n"
              << "cancellationVerified: " << (cancel_ok ? "true" : "false") << "\n";

    return (rows == 200001 && !page.items.empty() && !groups.empty()) ? 0 : 1;
}
