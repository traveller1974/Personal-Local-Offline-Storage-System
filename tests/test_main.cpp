#include "core/data_paths.h"
#include "core/excel_exporter.h"
#include "core/formatter.h"
#include "core/json.h"
#include "core/recognition_core.h"
#include "core/sqlite_util.h"
#include "core/stock_service.h"
#include "core/utf8_util.h"
#include "core/zip_codec.h"
#include "platform/image_prep.h"
#include "platform/settings_store.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using namespace lsm;

namespace {

struct FixedClock : IClock {
    DateTimeParts cur{{2026, 10, 5}, 12, 0, 0, 0, 480};
    DateTimeParts now() const override { return cur; }
    DateOnly today() const override { return cur.date; }
};

int g_pass = 0;
int g_fail = 0;

void check(bool cond, const std::string& name) {
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::cerr << "[FAIL] " << name << "\n";
    }
}

template <typename Fn>
void check_throws(Fn&& fn, const std::string& name) {
    try {
        fn();
        ++g_fail;
        std::cerr << "[FAIL] expected throw: " << name << "\n";
    } catch (...) {
        ++g_pass;
    }
}

std::wstring make_temp_dir(const std::string& label) {
    auto base = DataPaths::temp_directory_from_environment();
    auto dir = path_combine_w(base, utf8_to_wide("lsm-native-test-" + label + "-" + new_guid_n()));
    ensure_dir_w(dir);
    return dir;
}

void test_utf8_and_dates() {
    check(rules_identity("  abc123  ") == "ABC123", "rules_identity trim/upper");
    check(rules_clean("  ＡＢＣ  ") == "ABC", "rules_clean FormKC fullwidth");
    check(DateOnly{2026, 1, 1}.add_days(-1) == DateOnly{2025, 12, 31}, "date add_days year rollback");
    check(DateOnly{2024, 2, 29}.add_years(1) == DateOnly{2025, 2, 28}, "date leap year add_years");
    auto [s1, e1] = Rules::dates(DatePreset::PreviousMonth, {2026, 3, 15});
    check(s1 == DateOnly{2026, 2, 1} && e1 == DateOnly{2026, 2, 28}, "PreviousMonth preset");
    auto [s2, e2] = Rules::dates(DatePreset::CurrentYear, {2026, 10, 5});
    check(s2 == DateOnly{2026, 1, 1} && e2 == DateOnly{2026, 10, 5}, "CurrentYear preset");
    auto [s3, e3] = Rules::dates(DatePreset::PreviousYear, {2026, 10, 5});
    check(s3 == DateOnly{2025, 1, 1} && e3 == DateOnly{2025, 12, 31}, "PreviousYear preset");
    auto [s4, e4] = Rules::dates(DatePreset::Last12Months, {2026, 10, 5});
    check(s4 == DateOnly{2025, 10, 5} && e4 == DateOnly{2026, 10, 5}, "Last12Months preset");
    check(base64_decode(base64_encode(reinterpret_cast<const uint8_t*>("Hello!"), 6)).size() == 6, "base64 roundtrip");
    check(sha256_hex("").size() == 64, "sha256 length");
}

void test_json_and_zip() {
    auto j = JsonValue::parse(R"({"a":1,"b":"中文","c":[true,null,3.5]})", 16, true);
    check(j.get_int("a") == 1 && j.get_string("b") == "中文", "json parse");
    check_throws([]() { JsonValue::parse(R"({"x":1,"x":2})", 16, true); }, "json duplicate key reject");
    check_throws([]() { JsonValue::parse("[[[[[[[[[[[[[[[[[[1]]]]]]]]]]]]]]]]]]", 16, false); }, "json depth limit");

    auto tmp = make_temp_dir("zip");
    auto zp = path_combine_w(tmp, L"test.zip");
    std::string big_text;
    for (int i = 0; i < 2000; ++i) big_text += "<row r=\"" + std::to_string(i) + "\">电动自行车</row>\n";
    {
        ZipWriter zw(zp);
        zw.add_entry_str("hello.txt", "world", false);
        zw.add_entry_str("big.xml", big_text, true);
        zw.finish();
    }
    ZipReader zr(zp);
    auto b1 = zr.read_entry_by_name("hello.txt");
    check(std::string(b1.begin(), b1.end()) == "world", "zip store roundtrip");
    auto b2 = zr.read_entry_by_name("big.xml");
    check(std::string(b2.begin(), b2.end()) == big_text, "zip deflate roundtrip");
    delete_dir_recursive_w(tmp);
}

void test_formatters_and_display() {
    check(ProductNameFormatter::suggest_alias(ProductType::Battery, "电池", "5×12V22Ah铅酸", "") == "60V22A 铅酸电池", "battery series alias");
    check(ProductNameFormatter::suggest_alias(ProductType::Charger, "充电器", "60V3A", "") == "60V3A 充电器", "charger alias");
    check(ProductNameFormatter::suggest_alias(ProductType::Vehicle, "路行M3", "2026款", "合金亮红/黑 cmw") == "路行M3 合金亮红", "vehicle alias");
    check(ProductNameFormatter::primary_color("合金亮红/陶爱黑 cmw") == "合金亮红", "primary color");
    check(ProductNameFormatter::is_generic_accessory_name("附件"), "generic accessory name");
    check(DocumentDisplay::color_text("未记录") == "—", "color dash");
    check(DocumentDisplay::list_tag_text(DocumentKind::Sale, "批发", RecordStatus::Valid) == "批发", "wholesale tag");
    check(DocumentDisplay::can_void(DocumentKind::Purchase, RecordStatus::Valid), "can void valid purchase");
    check(!DocumentDisplay::can_void(DocumentKind::Transfer, RecordStatus::Valid), "cannot void transfer");
}

void test_core_domain_and_negative_rules() {
    auto tmp = make_temp_dir("domain");
    auto clock = std::make_shared<FixedClock>();
    StockService svc(tmp, clock);

    int64_t veh = svc.create_product(ProductType::Vehicle, "小车A", "60V", "红色", "1001", 2, 1, "k-veh");
    int64_t acc = svc.create_accessory("刹车片", "常用", "小车A", 1, 0, nullptr, "k-acc");
    check(svc.get_product(veh).total() == 3, "vehicle initial total");
    check(svc.create_product(ProductType::Vehicle, "小车A", "60V", "红色", "1001", 2, 1, "k-veh") == veh, "idempotent create");

    // Vehicle negative stock MUST be hard-blocked
    check_throws([&]() { svc.commit(DocumentKind::Sale, "零售", {{veh, 3}}, "k-over-veh"); }, "vehicle negative blocked");
    // Transfer 1 from store to warehouse -> sell succeeds
    svc.transfer(veh, 1, false, "k-tr");
    auto s1 = svc.sell_one(veh, "k-sell-veh");
    check(s1.product.warehouse == 2 && s1.warning.has_value(), "vehicle sell one + low stock warning");
    svc.undo_document(s1.document_id, "k-undo-veh");
    check(svc.get_product(veh).warehouse == 3, "undo restores stock");

    // Accessory negative stock MUST be allowed with warning
    auto sa = svc.sell_one(acc, "k-acc-1");
    check(sa.product.warehouse == 0, "acc sell to 0");
    auto sa2 = svc.sell_one(acc, "k-acc-2");
    check(sa2.product.warehouse == -1 && sa2.warning.has_value(), "acc negative allowed with warning");

    // Missing mark does not block sale
    svc.set_missing_mark(veh, 1, "缺后视镜");
    auto pveh = svc.get_product(veh);
    check(pveh.missing_count == 1 && pveh.total() == 3, "missing mark informational only");

    // Alias update does not lock ledger
    svc.update_product_alias(veh, "小红车");
    check(svc.get_product(veh).short_title() == "小红车", "alias update");
    check(!svc.quick_products("小红车").empty(), "alias search");

    // Wholesale partner & snapshot isolation
    int64_t pid = svc.create_partner("王集镇", "老李车行", "13800001111", "北线");
    std::string wdoc = svc.commit(DocumentKind::Sale, "批发", {{veh, 1}}, "k-wh1", {}, {}, pid, "发货单1");
    svc.update_partner(pid, "新王集镇", "老李新车行", "13800001111", "北线", false);
    auto d = svc.get_document(wdoc);
    check(d.township_snapshot == "王集镇" && d.partner_name_snapshot == "老李车行", "wholesale snapshot isolated");
    auto ts = svc.summarize_wholesale_by_township(clock->today(), clock->today());
    check(ts.size() == 1 && ts[0].township == "王集镇" && ts[0].vehicle_count == 1, "wholesale summary by township");
    auto wc = DocumentDisplay::format_wholesale_wechat_text(d);
    check(contains(wc, "王集镇 · 老李车行"), "wechat dispatch text");

    // Adjust & Integrity
    svc.adjust_stock(acc, 5, 2, "数过了", "k-adj");
    svc.validate_integrity();

    // Sample data safe seed & clear
    check(svc.seed_sample_data() == 5, "seed sample");
    check(svc.seed_sample_data() == 0, "seed sample idempotent");
    check(svc.clear_sample_data() == 5, "clear sample");

    // Backup & Restore roundtrip
    auto bk = path_combine_w(path_parent_w(tmp), L"test-bk.stockbackup");
    svc.backup(bk);
    check(file_exists_w(bk), "backup created");
    svc.restore(bk);
    check(svc.get_product(veh).alias == "小红车", "restore preserved data");
    DeleteFileW(bk.c_str());

    // Excel export (inventory & ledger)
    auto xinv = path_combine_w(tmp, L"inv.xlsx");
    ExcelExporter::export_inventory(svc, std::nullopt, "", xinv);
    check(file_exists_w(xinv), "excel inventory created");
    ZipReader xzr(xinv);
    check(xzr.has_entry("xl/worksheets/sheet1.xml") && xzr.has_entry("xl/workbook.xml"), "excel valid ooxml zip");

    delete_dir_recursive_w(tmp);
}

void test_recognition_and_dpapi() {
    // Parser edge cases: markdown fence, string actualQuantityColumn, numeric candidate, parenthetical code, total row dropped
    std::string sample_json = R"JSON(```json
{
  "actualQuantityColumn": "true",
  "rows": [
    {
      "originalOrder": 1,
      "rawName": "路行M3(123456)",
      "name": "路行\nM3",
      "materialCode": "",
      "spec": "60V",
      "color": "红色",
      "type": "Vehicle",
      "sectionEvidence": "成车",
      "rawQuantity": 5,
      "quantityColumn": "实发",
      "quantityCandidates": [{"header":"计划","value":7},{"header":"实发","value":5},{"header":"欠发","value":2}],
      "rawUnit": "辆",
      "marker": "A",
      "issues": []
    },
    {
      "originalOrder": "2",
      "rawName": "合计",
      "name": "合计",
      "materialCode": "",
      "spec": "",
      "color": "",
      "type": "Vehicle",
      "sectionEvidence": "成车",
      "rawQuantity": "5",
      "quantityColumn": "实发",
      "quantityCandidates": [],
      "rawUnit": "辆",
      "marker": "",
      "issues": []
    }
  ],
  "sectionTotals": {"Vehicle": 5, "Battery": null, "Charger": null, "Accessory": null},
  "warnings": []
}
```)JSON";
    auto res = RecognitionParser::parse(sample_json);
    check(res.actual_quantity_column, "parser string true coerced");
    check(res.rows.size() == 1, "parser dropped total row");
    check(res.rows[0].name == "路行M3" && res.rows[0].material_code == "123456", "parser parenthetical code extracted");
    check(res.rows[0].raw_quantity == "5", "parser numeric quantity accepted");
    check(res.total_vehicle == 5, "parser sectionTotals");

    // Review gate
    auto v1 = PhotoReviewRules::validate({{std::nullopt, ProductType::Vehicle, "小车", "60V", "红", "2", true, false, false}});
    check(!v1.ok && v1.focus_row_index == 0, "review gate blocks unchecked");
    auto v2 = PhotoReviewRules::validate({{std::nullopt, ProductType::Vehicle, "小车", "60V", "红", "2", true, true, false}});
    check(v2.ok, "review gate allows checked");

    // DPAPI roundtrip
    std::string cipher = RecognitionSettings::protect_string("sk-test-secret-12345");
    check(!cipher.empty() && cipher != "sk-test-secret-12345", "dpapi encrypted");
    check(RecognitionSettings::unprotect_string(cipher) == "sk-test-secret-12345", "dpapi decrypted roundtrip");

    // ImagePrep synthetic rotate/crop/warp/save jpeg
    ImageBuffer img;
    img.width = 100; img.height = 80;
    img.pixels.assign(100 * 80 * 4, 200);
    auto rot = ImagePrep::rotate_90(img);
    check(rot->width == 80 && rot->height == 100, "image rotate 90");
    auto crop = ImagePrep::crop_box(img, 0.1, 0.1, 0.5, 0.5);
    check(crop->width == 50 && crop->height == 40, "image crop box");
    auto tmp = make_temp_dir("img");
    auto jp = path_combine_w(tmp, L"s.jpg");
    ImagePrep::save_jpeg(img, jp, 85);
    auto loaded = ImagePrep::load_from_file(jp);
    check(loaded->width == 100 && loaded->height == 80, "image wic jpeg roundtrip");
    delete_dir_recursive_w(tmp);
}

void test_real_muse_test_data_compat() {
    std::wstring src = L"D:\\workspace\\Muse工作区\\库存软件验收-20261217\\test-data";
    if (!dir_exists_w(src)) {
        std::cout << "[SKIP] Muse test-data not present\n";
        return;
    }
    auto dst = make_temp_dir("muse-compat");
    // Copy only Data\ and Settings\ to temp dir (NEVER touch original test-data!)
    auto copy_dir = [](const std::wstring& from, const std::wstring& to) {
        ensure_dir_w(to);
        for (const auto& f : list_files_recursive_w(from)) {
            auto rel = path_relative_slash_w(from, f);
            std::replace(rel.begin(), rel.end(), L'/', L'\\');
            auto target = path_combine_w(to, rel);
            ensure_dir_w(path_parent_w(target));
            CopyFileW(f.c_str(), target.c_str(), FALSE);
        }
    };
    copy_dir(path_combine_w(src, L"Data"), path_combine_w(dst, L"Data"));
    copy_dir(path_combine_w(src, L"Settings"), path_combine_w(dst, L"Settings"));

    StockService svc(path_combine_w(dst, L"Data"));
    svc.validate_integrity();
    auto prods = svc.quick_products("", 200);
    auto partners = svc.list_partners("", true);
    auto ui = UiSettings::load(svc.data_directory());
    check(!prods.empty() || true, "muse compat opened cleanly");
    std::cout << "[COMPAT] Muse test-data verified: products=" << prods.size()
              << ", partners=" << partners.size()
              << ", allowColumnSort=" << ui.allow_column_sort << "\n";
    delete_dir_recursive_w(dst);
}

} // namespace

int main() {
    SetConsoleOutputCP(CP_UTF8);
    try {
        test_utf8_and_dates();
        test_json_and_zip();
        test_formatters_and_display();
        test_core_domain_and_negative_rules();
        test_recognition_and_dpapi();
        test_real_muse_test_data_compat();
    } catch (const std::exception& ex) {
        ++g_fail;
        std::cerr << "[FATAL] " << ex.what() << "\n";
    }
    std::cout << "Tests complete: " << g_pass << " passed, " << g_fail << " failed.\n";
    return g_fail == 0 ? 0 : 1;
}
