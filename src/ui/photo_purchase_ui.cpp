#include "ui/photo_purchase_ui.h"
#include "core/data_paths.h"
#include "core/formatter.h"
#include "core/json.h"
#include "core/recognition_core.h"
#include "platform/image_prep.h"
#include "platform/settings_store.h"
#include "platform/winrt_bridge.h"
#include "ui/controls.h"
#include "ui/dialogs.h"
#include "ui/theme.h"

#include <shellapi.h>
#include <windowsx.h>
#include <algorithm>
#include <atomic>
#include <map>
#include <set>
#include <thread>

namespace lsm::ui {

namespace {

constexpr UINT WM_APP_REC_DONE = WM_APP + 201;

struct ReviewItem {
    int type_index = 4; // 0:Vehicle 1:Battery 2:Charger 3:Accessory 4:Unknown
    std::string name;
    std::string spec;
    std::string color;
    std::string code;
    std::string alias;
    std::string qty_text;
    bool is_checked = false;
    std::string hint;
    std::string product_text = "还没选货品";
    std::optional<int64_t> product_id;
    std::string original_product_alias;
    bool edited = false;
    bool alias_edited = false;
    bool manually_selected = false;
    int photo_index = 0;
    std::optional<RecognizedRow> original;

    ProductType type() const noexcept {
        return (type_index >= 0 && type_index <= 3) ? static_cast<ProductType>(type_index + 1) : ProductType::Unknown;
    }
    const char* type_name() const noexcept {
        static constexpr const char* kNames[] = {"成车","电池","充电器","配件","待选"};
        return kNames[std::clamp(type_index, 0, 4)];
    }
    bool needs_attention() const {
        int64_t q = 0;
        bool qok = try_parse_uint_digits(trim_utf8(qty_text), 0, Rules::MaxQuantity, q);
        bool name_missing = (!product_id.has_value() && trim_utf8(name).empty() &&
                             !(type() == ProductType::Accessory && !trim_utf8(spec).empty()));
        return type() == ProductType::Unknown || !qok || name_missing || !trim_utf8(hint).empty();
    }
    void refresh_alias() {
        if (alias_edited || product_id.has_value()) return;
        alias = ProductNameFormatter::suggest_alias(type(), name, spec, color);
    }
    void apply_product(const Product& p, const std::string& label) {
        product_id = p.id;
        name = p.name;
        spec = ProductNameFormatter::clean_single_line(p.spec);
        color = p.color.value_or("");
        code = p.material_code.value_or("");
        alias = p.alias;
        original_product_alias = p.alias;
        alias_edited = false;
        type_index = (p.type >= ProductType::Vehicle && p.type <= ProductType::Accessory) ? (static_cast<int>(p.type) - 1) : 4;
        product_text = label;
    }
    void invalidate_match() {
        edited = true;
        if (product_id.has_value()) {
            product_id.reset();
            original_product_alias.clear();
            manually_selected = false;
            product_text = "资料已改，请重选或入库时新建";
        }
        refresh_alias();
    }
};

enum class CropMode { None, Box, Quad };

struct AsyncRecResult {
    bool ok = false;
    bool cancelled = false;
    bool is_offline = false;
    bool from_cache = false;
    bool supplemented = false;
    RecognitionProviderKind provider = RecognitionProviderKind::Qwen;
    std::string error;
    std::string style;
    std::string path;
    RecognitionResult result;
    std::vector<std::string> upgrade_reasons;
    int segment_count = 0;
};

std::optional<Product> show_pick_product_dialog(HWND owner, StockService& service, const std::string& initial_search) {
    auto& t = app_theme();
    std::optional<Product> chosen;
    bool done = false;
    std::vector<Product> items;
    VirtualGridState gst;
    gst.columns = {
        {"类型", 60, false, DT_CENTER},
        {"货品（俗名 / 原厂）", 3, true, DT_LEFT},
        {"仓/店", 80, false, DT_RIGHT}
    };
    gst.row_height = 54;

    HWND ed_search = nullptr, grid = nullptr, btn_ok = nullptr, btn_cancel = nullptr;
    auto reload = [&]() {
        items = service.quick_products(get_window_text_utf8(ed_search), 200);
        gst.row_count = static_cast<int>(items.size());
        vgrid_refresh(grid);
    };
    gst.draw_cell = [&](HDC hdc, int r, int c, const RECT& cell, bool, bool) {
        if (r < 0 || static_cast<size_t>(r) >= items.size()) return;
        const auto& p = items[static_cast<size_t>(r)];
        RECT pad{cell.left + t.sx(8), cell.top, cell.right - t.sx(8), cell.bottom};
        if (c == 0) draw_text_utf8(hdc, p.type_text(), pad, Colors::Muted, t.font_body, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        else if (c == 1) {
            draw_text_utf8(hdc, p.short_title(), {pad.left, pad.top + t.sx(6), pad.right, pad.top + t.sx(28)}, Colors::Ink, t.font_body_bold);
            draw_text_utf8(hdc, p.factory_summary(), {pad.left, pad.top + t.sx(28), pad.right, pad.bottom - t.sx(4)}, Colors::Muted, t.font_small);
        } else {
            draw_text_utf8(hdc, std::to_string(p.warehouse) + "/" + std::to_string(p.store), pad, Colors::Ink, t.font_body_bold, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        }
    };
    gst.on_cell_dblclick = [&](int r, int) {
        if (r >= 0 && static_cast<size_t>(r) < items.size()) { chosen = items[static_cast<size_t>(r)]; done = true; }
    };

    std::function<LRESULT(HWND, UINT, WPARAM, LPARAM)> handler = [&](HWND hwnd, UINT msg, WPARAM wp, LPARAM) -> LRESULT {
        if (msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLORBTN) {
            SetBkMode(reinterpret_cast<HDC>(wp), TRANSPARENT); SetTextColor(reinterpret_cast<HDC>(wp), Colors::Ink);
            return reinterpret_cast<LRESULT>(t.br_surface);
        }
        if (msg == WM_ERASEBKGND) return 1;
        if (msg == WM_PAINT) {
            PAINTSTRUCT ps; DoubleBuffer db(hwnd, ps);
            FillRect(db.hdc, &db.rc, t.br_page);
            fill_round_rect(db.hdc, {t.sx(12), t.sx(12), db.rc.right - t.sx(12), db.rc.bottom - t.sx(12)}, t.sx(10), Colors::Surface, Colors::Line, 1);
            return 0;
        }
        if (msg == WM_SIZE) {
            RECT r{}; GetClientRect(hwnd, &r);
            MoveWindow(ed_search, t.sx(24), t.sx(24), r.right - t.sx(48), t.sx(38), TRUE);
            MoveWindow(grid, t.sx(24), t.sx(72), r.right - t.sx(48), r.bottom - t.sx(148), TRUE);
            MoveWindow(btn_ok, r.right - t.sx(274), r.bottom - t.sx(62), t.sx(130), t.sx(42), TRUE);
            MoveWindow(btn_cancel, r.right - t.sx(134), r.bottom - t.sx(62), t.sx(110), t.sx(42), TRUE);
            return 0;
        }
        if (msg == WM_COMMAND) {
            int id = LOWORD(wp), code = HIWORD(wp);
            if (id == IDCANCEL) { done = true; return 0; }
            if (id == 101 && code == EN_CHANGE) { reload(); return 0; }
            if (id == IDOK && gst.selected_row >= 0 && static_cast<size_t>(gst.selected_row) < items.size()) {
                chosen = items[static_cast<size_t>(gst.selected_row)]; done = true; return 0;
            }
        }
        if (msg == WM_CLOSE) { done = true; return 0; }
        return DefWindowProcW(hwnd, msg, wp, 0);
    };

    HINSTANCE hinst = GetModuleHandleW(nullptr);
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = [](HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
            if (msg == WM_NCCREATE) { SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams)); return TRUE; }
            auto* fn = reinterpret_cast<std::function<LRESULT(HWND, UINT, WPARAM, LPARAM)>*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            return fn ? (*fn)(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
        };
        wc.hInstance = hinst; wc.lpszClassName = L"LsmPickProduct"; wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc); reg = true;
    }
    HWND dlg = CreateWindowExW(0, L"LsmPickProduct", L"选已有货品", WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, t.sx(760), t.sx(580), owner, nullptr, hinst, &handler);
    hide_minimize_button(dlg);
    ed_search = create_edit(dlg, 101, initial_search, hinst, "搜俗名、型号、规格、颜色或编码");
    grid = create_virtual_grid(dlg, 200, &gst, hinst);
    btn_ok = create_flat_btn(dlg, IDOK, "就选这个", BtnVariant::Primary, hinst);
    btn_cancel = create_flat_btn(dlg, IDCANCEL, "取消", BtnVariant::Secondary, hinst);
    RECT cr{}; GetClientRect(dlg, &cr);
    SendMessageW(dlg, WM_SIZE, 0, MAKELPARAM(cr.right, cr.bottom));
    reload();
    center_window_on(dlg, owner);
    EnableWindow(owner, FALSE);
    ShowWindow(dlg, SW_SHOW);
    SetFocus(ed_search);
    MSG msg{};
    while (!done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) break;
        if (IsDialogMessageW(dlg, &msg)) continue;
        TranslateMessage(&msg); DispatchMessageW(&msg);
    }
    EnableWindow(owner, TRUE); SetForegroundWindow(owner);
    DestroyWindow(dlg);
    return chosen;
}

void show_recognition_settings_dialog(HWND owner, StockService& service) {
    auto& t = app_theme();
    auto rs = RecognitionSettings::load(service.data_directory());
    RecognitionCache cache(service.recognition_cache_path());
    bool done = false;
    HWND ed_qkey = nullptr, ed_dkey = nullptr, ed_ep = nullptr, ed_ws = nullptr, chk_sup = nullptr, lbl_cache = nullptr;
    std::function<LRESULT(HWND, UINT, WPARAM, LPARAM)> handler = [&](HWND hwnd, UINT msg, WPARAM wp, LPARAM) -> LRESULT {
        if (msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLORBTN) {
            SetBkMode(reinterpret_cast<HDC>(wp), TRANSPARENT); SetTextColor(reinterpret_cast<HDC>(wp), Colors::Ink);
            return reinterpret_cast<LRESULT>(t.br_surface);
        }
        if (msg == WM_ERASEBKGND) return 1;
        if (msg == WM_PAINT) {
            PAINTSTRUCT ps; DoubleBuffer db(hwnd, ps);
            FillRect(db.hdc, &db.rc, t.br_page);
            fill_round_rect(db.hdc, {t.sx(12), t.sx(12), db.rc.right - t.sx(12), db.rc.bottom - t.sx(12)}, t.sx(10), Colors::Surface, Colors::Line, 1);
            return 0;
        }
        if (msg == WM_COMMAND) {
            int id = LOWORD(wp);
            if (id == IDCANCEL) { done = true; return 0; }
            if (id == 201) {
                cache.clear();
                set_window_text_utf8(lbl_cache, "已清空识别缓存（现在有 0 张）");
                return 0;
            }
            if (id == IDOK) {
                rs.qwen_key = trim_utf8(get_window_text_utf8(ed_qkey));
                rs.deepseek_key = trim_utf8(get_window_text_utf8(ed_dkey));
                rs.qwen_endpoint = trim_utf8(get_window_text_utf8(ed_ep));
                rs.workspace = trim_utf8(get_window_text_utf8(ed_ws));
                rs.supplement_enabled = (SendMessageW(chk_sup, BM_GETCHECK, 0, 0) == BST_CHECKED);
                try { rs.save(service.data_directory()); done = true; }
                catch (const std::exception& ex) { show_warn(hwnd, ex.what()); }
                return 0;
            }
        }
        if (msg == WM_CLOSE) { done = true; return 0; }
        return DefWindowProcW(hwnd, msg, wp, 0);
    };
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = [](HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
            if (msg == WM_NCCREATE) { SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams)); return TRUE; }
            auto* fn = reinterpret_cast<std::function<LRESULT(HWND, UINT, WPARAM, LPARAM)>*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            return fn ? (*fn)(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
        };
        wc.hInstance = hinst; wc.lpszClassName = L"LsmRecSettings"; wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc); reg = true;
    }
    HWND dlg = CreateWindowExW(0, L"LsmRecSettings", L"识别设置",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME,
        CW_USEDEFAULT, CW_USEDEFAULT, t.sx(600), t.sx(470), owner, nullptr, hinst, &handler);
    hide_minimize_button(dlg);
    create_label(dlg, 10, "千问密钥（加密存本机，不进备份）", t.font_body_bold, hinst, t.sx(28), t.sx(22), t.sx(540), t.sx(22));
    ed_qkey = create_edit(dlg, 101, rs.qwen_key, hinst, "", true, false, t.sx(28), t.sx(46), t.sx(540), t.sx(34));
    create_label(dlg, 11, "DeepSeek 密钥（升级识别用）", t.font_body_bold, hinst, t.sx(28), t.sx(88), t.sx(540), t.sx(22));
    ed_dkey = create_edit(dlg, 102, rs.deepseek_key, hinst, "", true, false, t.sx(28), t.sx(112), t.sx(540), t.sx(34));
    create_label(dlg, 12, "千问服务地址", t.font_body_bold, hinst, t.sx(28), t.sx(154), t.sx(540), t.sx(22));
    ed_ep = create_edit(dlg, 103, rs.qwen_endpoint, hinst, "", false, false, t.sx(28), t.sx(178), t.sx(540), t.sx(34));
    create_label(dlg, 13, "千问 Workspace（选填）", t.font_body_bold, hinst, t.sx(28), t.sx(220), t.sx(540), t.sx(22));
    ed_ws = create_edit(dlg, 104, rs.workspace, hinst, "", false, false, t.sx(28), t.sx(244), t.sx(540), t.sx(34));
    chk_sup = create_checkbox(dlg, 105, "启用补充识别请求（缺字段且有纠错记忆时多问一次）", rs.supplement_enabled, hinst, t.sx(28), t.sx(290), t.sx(540), t.sx(28));
    lbl_cache = create_label(dlg, 14, "现在有 " + std::to_string(cache.count()) + " 张识别缓存（同图不重复付费）", t.font_small, hinst, t.sx(28), t.sx(326), t.sx(340), t.sx(24));
    create_flat_btn(dlg, 201, "清除识别缓存", BtnVariant::Secondary, hinst, t.sx(380), t.sx(320), t.sx(160), t.sx(36));
    create_flat_btn(dlg, IDOK, "保存", BtnVariant::Primary, hinst, t.sx(28), t.sx(372), t.sx(140), t.sx(42));
    create_flat_btn(dlg, IDCANCEL, "取消", BtnVariant::Secondary, hinst, t.sx(180), t.sx(372), t.sx(120), t.sx(42));
    center_window_on(dlg, owner);
    EnableWindow(owner, FALSE);
    ShowWindow(dlg, SW_SHOW);
    MSG msg{};
    while (!done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) break;
        if (IsDialogMessageW(dlg, &msg)) continue;
        TranslateMessage(&msg); DispatchMessageW(&msg);
    }
    EnableWindow(owner, TRUE); SetForegroundWindow(owner);
    DestroyWindow(dlg);
}

bool show_confirm_purchase_dialog(HWND owner, const std::vector<ReviewItem>& rows) {
    auto& t = app_theme();
    struct SummaryLine { ProductType type; std::string title; std::string color; bool is_new; int64_t qty; std::string unit; };
    std::vector<SummaryLine> grouped;
    int64_t total_qty = 0;
    std::map<std::string, size_t> key_map;
    for (const auto& r : rows) {
        int64_t q = 0;
        if (!try_parse_uint_digits(trim_utf8(r.qty_text), 0, Rules::MaxQuantity, q) || q == 0) continue;
        total_qty += q;
        std::string key = r.product_id.has_value()
            ? ("id:" + std::to_string(*r.product_id))
            : ("new:" + to_string(r.type()) + "|" + r.name + "|" + r.spec + "|" + r.color + "|" + r.code);
        if (auto it = key_map.find(key); it != key_map.end()) {
            grouped[it->second].qty += q;
        } else {
            std::string title = !trim_utf8(r.alias).empty() ? trim_utf8(r.alias)
                : ProductNameFormatter::compact_title(r.type(), r.name, r.spec, r.color);
            std::string u = r.type() == ProductType::Unknown ? "件" : Rules::unit(r.type());
            key_map[key] = grouped.size();
            grouped.push_back({r.type(), title, DocumentDisplay::color_text(r.color), !r.product_id.has_value(), q, u});
        }
    }

    bool done = false, accepted = false;
    VirtualGridState gst;
    gst.columns = {
        {"类型", 66, false, DT_CENTER},
        {"货品 / 俗名", 3, true, DT_LEFT},
        {"颜色", 120, false, DT_LEFT},
        {"建档", 70, false, DT_CENTER},
        {"入库数量", 100, false, DT_RIGHT}
    };
    gst.row_height = 44;
    gst.row_count = static_cast<int>(grouped.size());
    gst.draw_cell = [&](HDC hdc, int r, int c, const RECT& cell, bool, bool) {
        if (r < 0 || static_cast<size_t>(r) >= grouped.size()) return;
        const auto& g = grouped[static_cast<size_t>(r)];
        RECT pad{cell.left + t.sx(6), cell.top, cell.right - t.sx(6), cell.bottom};
        if (c == 0) {
            COLORREF bg, fg; draw_tag_colors(to_string(g.type), bg, fg);
            draw_pill(hdc, {cell.left + t.sx(6), cell.top + t.sx(10), cell.right - t.sx(6), cell.bottom - t.sx(10)},
                Rules::type_name(g.type), bg, fg, t.font_badge);
        } else if (c == 1) draw_text_utf8(hdc, g.title, pad, Colors::Ink, t.font_body_bold);
        else if (c == 2) draw_text_utf8(hdc, g.color, pad, g.color == "—" ? Colors::Muted : Colors::Ink, t.font_body);
        else if (c == 3) draw_text_utf8(hdc, g.is_new ? "新建" : "已有", pad, g.is_new ? Colors::Accent : Colors::SuccessInk, t.font_body_bold, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        else draw_text_utf8(hdc, "+" + std::to_string(g.qty) + " " + g.unit, pad, Colors::SuccessInk, t.font_num, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    };

    HWND grid = nullptr, btn_cancel = nullptr, btn_ok = nullptr;
    std::function<LRESULT(HWND, UINT, WPARAM, LPARAM)> handler = [&](HWND hwnd, UINT msg, WPARAM wp, LPARAM) -> LRESULT {
        if (msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLORBTN) {
            SetBkMode(reinterpret_cast<HDC>(wp), TRANSPARENT); SetTextColor(reinterpret_cast<HDC>(wp), Colors::Ink);
            return reinterpret_cast<LRESULT>(t.br_surface);
        }
        if (msg == WM_ERASEBKGND) return 1;
        if (msg == WM_PAINT) {
            PAINTSTRUCT ps; DoubleBuffer db(hwnd, ps);
            FillRect(db.hdc, &db.rc, t.br_page);
            fill_round_rect(db.hdc, {t.sx(12), t.sx(12), db.rc.right - t.sx(12), db.rc.bottom - t.sx(12)}, t.sx(10), Colors::Surface, Colors::Line, 1);
            return 0;
        }
        if (msg == WM_SIZE) {
            RECT r{}; GetClientRect(hwnd, &r);
            MoveWindow(grid, t.sx(24), t.sx(66), r.right - t.sx(48), r.bottom - t.sx(142), TRUE);
            MoveWindow(btn_cancel, t.sx(24), r.bottom - t.sx(64), t.sx(160), t.sx(44), TRUE);
            MoveWindow(btn_ok, r.right - t.sx(184), r.bottom - t.sx(64), t.sx(160), t.sx(44), TRUE);
            return 0;
        }
        if (msg == WM_COMMAND) {
            if (LOWORD(wp) == IDCANCEL) { done = true; return 0; }
            if (LOWORD(wp) == IDOK) { accepted = true; done = true; return 0; }
        }
        if (msg == WM_CLOSE) { done = true; return 0; }
        return DefWindowProcW(hwnd, msg, wp, 0);
    };

    HINSTANCE hinst = GetModuleHandleW(nullptr);
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = [](HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
            if (msg == WM_NCCREATE) { SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams)); return TRUE; }
            auto* fn = reinterpret_cast<std::function<LRESULT(HWND, UINT, WPARAM, LPARAM)>*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            return fn ? (*fn)(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
        };
        wc.hInstance = hinst; wc.lpszClassName = L"LsmConfirmPurchase"; wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc); reg = true;
    }
    HWND dlg = CreateWindowExW(0, L"LsmConfirmPurchase", L"确认入库清单", WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, t.sx(820), t.sx(560), owner, nullptr, hinst, &handler);
    hide_minimize_button(dlg);
    create_label(dlg, 10, "即将入库 " + std::to_string(grouped.size()) + " 种货品，合计 " + std::to_string(total_qty) + " 件（点“确认入库”后正式记入仓库）",
        t.font_ui_bold, hinst, t.sx(26), t.sx(26), t.sx(760), t.sx(28));
    grid = create_virtual_grid(dlg, 200, &gst, hinst);
    btn_cancel = create_flat_btn(dlg, IDCANCEL, "再检查一下", BtnVariant::Secondary, hinst);
    btn_ok = create_flat_btn(dlg, IDOK, "确认入库", BtnVariant::Success, hinst);
    RECT cr{}; GetClientRect(dlg, &cr);
    SendMessageW(dlg, WM_SIZE, 0, MAKELPARAM(cr.right, cr.bottom));
    center_window_on(dlg, owner);
    EnableWindow(owner, FALSE);
    ShowWindow(dlg, SW_SHOW);
    SetFocus(btn_cancel);
    MSG msg{};
    while (!done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) break;
        if (IsDialogMessageW(dlg, &msg)) continue;
        TranslateMessage(&msg); DispatchMessageW(&msg);
    }
    EnableWindow(owner, TRUE); SetForegroundWindow(owner);
    DestroyWindow(dlg);
    return accepted;
}

} // namespace

struct PhotoPurchaseWindow::Impl {
    PhotoPurchaseWindow* self = nullptr;
    std::wstring work_dir;
    std::shared_ptr<ImageBuffer> original_img;
    std::shared_ptr<ImageBuffer> current_img;
    std::wstring current_photo_path;
    std::vector<std::wstring> photo_paths;
    std::set<std::string> recognized_keys;
    std::vector<ReviewItem> rows;
    std::vector<size_t> last_photo_rows;
    std::string last_style;
    int last_segment_count = 0;
    std::string last_upgrade_text;
    std::wstring last_prepared_path;

    CropMode crop_mode = CropMode::None;
    bool dragging_box = false;
    OcrPoint box_start{}, box_end{};
    std::vector<OcrPoint> quad_pts;
    RECT img_draw_rect{}; // actual drawn image rect inside pane for coordinate mapping

    std::atomic<bool> cancel_flag{false};
    bool busy = false;
    std::string status_text = "点「选照片」或把送货单照片直接拖到左边。";
    std::vector<std::string> pending_upgrade_reasons;
    bool updating_bar = false;

    // Controls
    HWND btn_pick = nullptr, btn_cam = nullptr, btn_box = nullptr, btn_quad = nullptr, btn_rot = nullptr, btn_reset = nullptr;
    HWND chk_confirm = nullptr, btn_cloud = nullptr, btn_upgrade = nullptr, btn_stop = nullptr, btn_offline = nullptr, btn_settings = nullptr;
    HWND btn_add = nullptr, btn_del = nullptr, btn_match = nullptr, btn_create = nullptr, btn_check_all = nullptr;
    HWND grid = nullptr;
    HWND ed_alias = nullptr, ed_code = nullptr, lbl_hint = nullptr, lbl_summary = nullptr, lbl_status = nullptr;
    HWND btn_commit = nullptr, btn_cancel = nullptr;
    HWND inline_edit = nullptr;
    int edit_row = -1, edit_col = -1;
    VirtualGridState gst;

    void set_status(const std::string& s) {
        status_text = s;
        if (lbl_status) set_window_text_utf8(lbl_status, s);
    }

    void update_summary() {
        int64_t total_qty = 0;
        int attn = 0, unchk = 0;
        for (const auto& r : rows) {
            int64_t q = 0;
            if (try_parse_uint_digits(trim_utf8(r.qty_text), 0, Rules::MaxQuantity, q)) total_qty += q;
            if (r.needs_attention()) ++attn;
            if (r.original.has_value() && !r.is_checked) ++unchk;
        }
        std::string s = "共 " + std::to_string(rows.size()) + " 行 · 合计 " + std::to_string(total_qty) + " 件";
        if (attn > 0) s += " · " + std::to_string(attn) + " 行待核对";
        if (unchk > 0) s += " · " + std::to_string(unchk) + " 行未打勾";
        set_window_text_utf8(lbl_summary, s);
    }

    void sync_quick_bar() {
        updating_bar = true;
        if (gst.selected_row >= 0 && static_cast<size_t>(gst.selected_row) < rows.size()) {
            const auto& r = rows[static_cast<size_t>(gst.selected_row)];
            set_window_text_utf8(ed_alias, r.alias);
            set_window_text_utf8(ed_code, r.code);
            set_window_text_utf8(lbl_hint, r.hint.empty() ? ("货品状态：" + r.product_text) : ("提醒：" + r.hint));
            EnableWindow(ed_alias, TRUE);
            EnableWindow(ed_code, TRUE);
        } else {
            set_window_text_utf8(ed_alias, "");
            set_window_text_utf8(ed_code, "");
            set_window_text_utf8(lbl_hint, "点选表格里任意一行，可在这里快速修改俗名、编码或查看完整提醒。");
            EnableWindow(ed_alias, FALSE);
            EnableWindow(ed_code, FALSE);
        }
        updating_bar = false;
    }

    void load_photo(const std::wstring& path) {
        try {
            auto img = ImagePrep::load_from_file(path);
            original_img = img;
            current_img = img;
            current_photo_path = path;
            crop_mode = CropMode::None;
            quad_pts.clear();
            SendMessageW(chk_confirm, BM_SETCHECK, BST_UNCHECKED, 0);
            set_status("照片已打开（" + std::to_string(img->width) + "×" + std::to_string(img->height) + "）。可裁剪/旋转后点击识别。");
            InvalidateRect(self->hwnd_, nullptr, FALSE);
        } catch (const std::exception& ex) {
            set_status("照片打不开：" + std::string(ex.what()));
            show_warn(self->hwnd_, "这张照片打不开：" + std::string(ex.what()));
        }
    }

    void destroy_inline_edit(bool save) {
        if (!inline_edit) return;
        if (save && edit_row >= 0 && static_cast<size_t>(edit_row) < rows.size()) {
            std::string val = get_window_text_utf8(inline_edit);
            auto& r = rows[static_cast<size_t>(edit_row)];
            if (edit_col == 0) {
                static constexpr const char* kNames[] = {"成车","电池","充电器","配件","待选"};
                for (int i = 0; i < 5; ++i) if (val == kNames[i]) { r.type_index = i; r.invalidate_match(); break; }
            } else if (edit_col == 1 && r.name != val) { r.name = val; r.invalidate_match(); }
            else if (edit_col == 2 && r.color != val) { r.color = val; r.invalidate_match(); }
            else if (edit_col == 3 && r.spec != val) { r.spec = val; r.invalidate_match(); }
            else if (edit_col == 4 && r.qty_text != val) { r.qty_text = val; r.edited = true; }
            update_summary();
            sync_quick_bar();
        }
        DestroyWindow(inline_edit);
        inline_edit = nullptr;
        edit_row = -1; edit_col = -1;
        InvalidateRect(grid, nullptr, FALSE);
    }

    void begin_inline_edit(int r, int c) {
        destroy_inline_edit(true);
        if (r < 0 || static_cast<size_t>(r) >= rows.size()) return;
        if (c < 0 || c > 4) return;
        RECT crc{};
        vgrid_get_cell_rect(grid, r, c, crc);
        auto& item = rows[static_cast<size_t>(r)];
        HINSTANCE hinst = GetModuleHandleW(nullptr);
        edit_row = r; edit_col = c;
        if (c == 0) {
            inline_edit = create_combo(grid, 900, hinst, crc.left + 2, crc.top + 6, crc.right - crc.left - 4, 200);
            for (const wchar_t* n : {L"成车", L"电池", L"充电器", L"配件", L"待选"}) SendMessageW(inline_edit, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(n));
            SendMessageW(inline_edit, CB_SETCURSEL, item.type_index, 0);
            SetFocus(inline_edit);
            SendMessageW(inline_edit, CB_SHOWDROPDOWN, TRUE, 0);
        } else {
            std::string init = (c == 1) ? item.name : (c == 2) ? item.color : (c == 3) ? item.spec : item.qty_text;
            int x = crc.left + 2, w = crc.right - crc.left - 4;
            if (c == 4) { x += app_theme().sx(28); w = std::max(30, w - app_theme().sx(56)); }
            inline_edit = create_edit(grid, 901, init, hinst, "", false, false, x, crc.top + 6, w, crc.bottom - crc.top - 12);
            SetFocus(inline_edit);
            SendMessageW(inline_edit, EM_SETSEL, 0, -1);
        }
    }

    void start_cloud_recognition(RecognitionProviderKind provider, bool replace_last) {
        if (busy) return;
        if (!current_img) { show_warn(self->hwnd_, "请先选一张送货单照片。"); return; }
        auto rs = RecognitionSettings::load(self->service_.data_directory());
        std::string key = (provider == RecognitionProviderKind::DeepSeek) ? rs.deepseek_key : rs.qwen_key;
        if (trim_utf8(key).empty()) {
            show_recognition_settings_dialog(self->hwnd_, self->service_);
            rs = RecognitionSettings::load(self->service_.data_directory());
            key = (provider == RecognitionProviderKind::DeepSeek) ? rs.deepseek_key : rs.qwen_key;
            if (trim_utf8(key).empty()) return;
        }
        if (SendMessageW(chk_confirm, BM_GETCHECK, 0, 0) != BST_CHECKED) {
            if (!Dialogs::confirm(self->hwnd_, "先确认截图范围",
                "只把表格框里的内容上传识别，不包含不需要的文字。现在开始识别吗？", "截图没问题，开始识别", "回去裁剪一下")) return;
            SendMessageW(chk_confirm, BM_SETCHECK, BST_CHECKED, 0);
        }

        PreparedUpload prep;
        try {
            prep = ImagePrep::prepare_for_upload(*current_img, work_dir);
        } catch (const std::exception& ex) { show_warn(self->hwnd_, ex.what()); return; }

        std::string dedup_key = sha256_hex(prep.bytes) + (provider == RecognitionProviderKind::DeepSeek ? "DeepSeek" : "Qwen");
        if (!replace_last && recognized_keys.count(dedup_key)) {
            show_info(self->hwnd_, "这张图刚才已经识别过了，不会重复花钱。如需重认请换图或点“升级 DeepSeek”。");
            return;
        }
        recognized_keys.insert(dedup_key);

        std::vector<std::wstring> segs;
        if (provider == RecognitionProviderKind::DeepSeek) {
            try { segs = ImagePrep::segments(*prep.image, work_dir); } catch (...) {}
        }

        busy = true;
        cancel_flag.store(false);
        EnableWindow(btn_cloud, FALSE);
        EnableWindow(btn_offline, FALSE);
        ShowWindow(btn_stop, SW_SHOW);
        ShowWindow(btn_upgrade, SW_HIDE);
        set_status(std::string("正在用 ") + (provider == RecognitionProviderKind::DeepSeek ? "DeepSeek" : "千问") + " 识别送货单…");

        HWND target_hwnd = self->hwnd_;
        auto cache_dir = self->service_.recognition_cache_path();
        auto examples = self->service_.relevant_correction_examples({}, nullptr);

        std::thread([=, this]() {
            auto* out = new AsyncRecResult();
            out->provider = provider;
            out->path = wide_to_utf8(prep.path);
            out->segment_count = static_cast<int>(segs.size());
            try {
                RecognitionCache cache(cache_dir);
                RecognitionOrchestrator orch(&cache, rs.supplement_enabled);
                std::string model = (provider == RecognitionProviderKind::DeepSeek) ? DeepSeekConfiguration::Model : QwenConfiguration::Model;
                auto res = orch.run(provider, model, prep.bytes, [&](bool, std::atomic<bool>* cf) {
                    RecognitionContext ctx;
                    ctx.examples = examples;
                    ctx.detail_images = segs;
                    if (provider == RecognitionProviderKind::DeepSeek) {
                        DeepSeekConfiguration dc; dc.api_key = rs.deepseek_key;
                        return RecognitionHttp::recognize_deepseek(dc, prep.path, ctx, cf);
                    }
                    QwenConfiguration qc; qc.api_key = rs.qwen_key; qc.endpoint = rs.qwen_endpoint; qc.workspace = rs.workspace;
                    return RecognitionHttp::recognize_qwen(qc, prep.path, ctx, cf);
                }, !examples.empty(), &cancel_flag);
                out->ok = true;
                out->from_cache = res.from_cache;
                out->supplemented = res.supplemented;
                out->style = StockService::invoice_style(res.result);
                out->upgrade_reasons = RecognitionPolicy::upgrade_reasons(res.result);
                out->result = std::move(res.result);
            } catch (const OperationCancelledException&) {
                out->cancelled = true;
            } catch (const std::exception& ex) {
                out->error = ex.what();
            }
            if (IsWindow(target_hwnd)) {
                PostMessageW(target_hwnd, WM_APP_REC_DONE, replace_last ? 1 : 0, reinterpret_cast<LPARAM>(out));
            } else {
                delete out;
            }
        }).detach();
    }

    void start_offline_ocr() {
        if (busy || !current_img) { if (!current_img) show_warn(self->hwnd_, "请先选一张送货单照片。"); return; }
        PreparedUpload prep;
        try { prep = ImagePrep::prepare_for_upload(*current_img, work_dir); }
        catch (const std::exception& ex) { show_warn(self->hwnd_, ex.what()); return; }

        busy = true;
        cancel_flag.store(false);
        EnableWindow(btn_cloud, FALSE);
        EnableWindow(btn_offline, FALSE);
        set_status("正在使用 Windows 本机离线识别（不花钱）…");
        HWND target_hwnd = self->hwnd_;
        std::thread([=, this]() {
            auto* out = new AsyncRecResult();
            out->is_offline = true;
            out->path = wide_to_utf8(prep.path);
            try {
                auto inv = OfflineOcr::recognize_sync(prep.path);
                if (inv.needs_column) {
                    out->error = "照片里有多个数量列，离线识别分不清实发列。请裁剪到只剩实发列，或用云端识别。";
                } else {
                    out->ok = true;
                    out->result.actual_quantity_column = true;
                    for (size_t i = 0; i < inv.rows.size(); ++i) {
                        RecognizedRow rr;
                        rr.row_id = "ocr-" + std::to_string(i + 1);
                        rr.name = inv.rows[i].name;
                        rr.spec = inv.rows[i].spec;
                        rr.color = inv.rows[i].color;
                        rr.material_code = inv.rows[i].material_code;
                        rr.raw_quantity = inv.rows[i].raw_quantity;
                        if (!inv.rows[i].warning.empty()) rr.issues.push_back(inv.rows[i].warning);
                        out->result.rows.push_back(std::move(rr));
                    }
                    if (!inv.message.empty()) out->result.warnings.push_back(inv.message);
                }
            } catch (const std::exception& ex) {
                out->error = ex.what();
            }
            if (IsWindow(target_hwnd)) PostMessageW(target_hwnd, WM_APP_REC_DONE, 0, reinterpret_cast<LPARAM>(out));
            else delete out;
        }).detach();
    }

    void handle_rec_done(AsyncRecResult* r, bool replace_last) {
        busy = false;
        EnableWindow(btn_cloud, TRUE);
        EnableWindow(btn_offline, TRUE);
        ShowWindow(btn_stop, SW_HIDE);
        if (r->cancelled) { set_status("识别已停下，照片和填写都还在。"); delete r; return; }
        if (!r->ok) { set_status(r->error); show_warn(self->hwnd_, r->error); delete r; return; }

        if (replace_last && !last_photo_rows.empty()) {
            std::sort(last_photo_rows.begin(), last_photo_rows.end(), std::greater<size_t>());
            for (size_t idx : last_photo_rows) if (idx < rows.size()) rows.erase(rows.begin() + static_cast<ptrdiff_t>(idx));
        }
        last_photo_rows.clear();
        int photo_idx = static_cast<int>(photo_paths.size());
        auto wp = utf8_to_wide(r->path);
        auto pit = std::find(photo_paths.begin(), photo_paths.end(), wp);
        if (pit != photo_paths.end()) photo_idx = static_cast<int>(pit - photo_paths.begin());
        else photo_paths.push_back(wp);

        last_style = r->style;
        for (const auto& rec : r->result.rows) {
            ReviewItem item;
            item.photo_index = photo_idx;
            item.original = rec;
            item.type_index = (rec.type >= ProductType::Vehicle && rec.type <= ProductType::Accessory) ? (static_cast<int>(rec.type) - 1) : 4;
            item.name = rec.name;
            item.spec = ProductNameFormatter::clean_single_line(rec.spec);
            item.color = rec.color;
            item.code = rec.material_code;
            item.qty_text = rec.raw_quantity;

            std::vector<std::string> hints = rec.issues;
            for (const auto& qw : RecognitionPolicy::quantity_warnings(rec, r->result.actual_quantity_column)) {
                if (std::find(hints.begin(), hints.end(), qw) == hints.end()) hints.push_back(qw);
            }
            int64_t aq = 0;
            if (try_parse_uint_digits(rec.raw_quantity, 0, Rules::MaxQuantity, aq) && aq == 0) {
                hints.push_back("实发为 0，本次未到货，可保留 0 或删掉这行");
            }
            for (const auto& cand : rec.quantity_candidates) {
                int64_t sq = 0;
                if (contains(cand.header, "欠发") && try_parse_uint_digits(cand.value, 1, Rules::MaxQuantity, sq)) {
                    hints.push_back("原单欠发 " + std::to_string(sq) + "，未计入本次入库");
                }
            }
            item.hint = join_utf8(hints, "；");

            auto match = self->service_.match_recognition(rec, last_style);
            if (match.selected.has_value()) {
                item.apply_product(*match.selected, "已匹配：" + match.selected->display());
            } else {
                item.refresh_alias();
                if (!match.candidates.empty()) {
                    item.product_text = "有 " + std::to_string(match.candidates.size()) + " 个相近货品，点「选已有货品」";
                }
            }
            last_photo_rows.push_back(rows.size());
            rows.push_back(std::move(item));
        }

        gst.row_count = static_cast<int>(rows.size());
        vgrid_refresh(grid);
        update_summary();
        sync_quick_bar();

        std::string msg = "已识别 " + std::to_string(r->result.rows.size()) + " 行";
        if (r->from_cache) msg += "（命中本机缓存，没花钱）";
        if (!r->is_offline && r->provider == RecognitionProviderKind::Qwen && !r->upgrade_reasons.empty()) {
            pending_upgrade_reasons = r->upgrade_reasons;
            last_segment_count = r->segment_count;
            std::string btn_txt = "换 DeepSeek 再认一次（" + RecognitionPolicy::cost_text(RecognitionProviderKind::DeepSeek, r->segment_count) + "）";
            set_btn_text(btn_upgrade, btn_txt);
            ShowWindow(btn_upgrade, SW_SHOW);
            msg += "。有不清楚的行，可对照照片改，或点左边「换 DeepSeek 再认一次」。";
        } else {
            msg += "。请对照左边照片逐行核对并勾选“已核对”。";
        }
        set_status(msg);
        delete r;
    }

    int64_t create_or_link_product(ReviewItem& r) {
        if (r.product_id.has_value()) {
            if (r.alias_edited && r.alias != r.original_product_alias) {
                self->service_.update_product_alias(*r.product_id, r.alias);
            }
            return *r.product_id;
        }
        ProductType pt = r.type();
        // Structured products (and accessories with spec/color/code) use exact CreateProduct — NEVER collapse into generic "附件"!
        bool is_structured = (pt != ProductType::Accessory) || !trim_utf8(r.spec).empty() || !trim_utf8(r.color).empty() || !trim_utf8(r.code).empty();
        if (is_structured) {
            auto exact = self->service_.match_recognition_products(pt, r.name, r.spec, r.color, r.code, true);
            if (exact.size() == 1) {
                if (r.alias_edited && r.alias != exact[0].alias) self->service_.update_product_alias(exact[0].id, r.alias);
                return exact[0].id;
            }
            int64_t nid = self->service_.create_product(pt, r.name, r.spec, r.color, r.code, 0, 0, new_guid_n());
            if (!trim_utf8(r.alias).empty()) self->service_.update_product_alias(nid, r.alias);
            return nid;
        }
        // Simple non-coded/non-colored accessory
        if (!ProductNameFormatter::is_generic_accessory_name(r.name)) {
            for (const auto& p : self->service_.products(r.name, false)) {
                if (p.type == ProductType::Accessory && rules_identity(p.name) == rules_identity(r.name) && p.spec.empty()) {
                    if (r.alias_edited && r.alias != p.alias) self->service_.update_product_alias(p.id, r.alias);
                    return p.id;
                }
            }
        }
        int64_t nid = self->service_.create_accessory(r.name, "", "", 0, 0, nullptr, new_guid_n());
        if (!trim_utf8(r.alias).empty()) self->service_.update_product_alias(nid, r.alias);
        return nid;
    }

    void commit_purchase() {
        destroy_inline_edit(true);
        std::vector<PhotoReviewItem> vitems;
        for (const auto& r : rows) {
            vitems.push_back({r.product_id, r.type(), r.name, r.spec, r.color, r.qty_text,
                              r.original.has_value(), r.is_checked, !trim_utf8(r.hint).empty()});
        }
        auto val = PhotoReviewRules::validate(vitems);
        if (!val.ok) {
            set_status(val.message);
            show_warn(self->hwnd_, val.message);
            if (val.focus_row_index.has_value()) {
                gst.selected_row = *val.focus_row_index;
                vgrid_ensure_visible(grid, gst.selected_row);
                sync_quick_bar();
                InvalidateRect(grid, nullptr, FALSE);
            }
            return;
        }
        if (!show_confirm_purchase_dialog(self->hwnd_, rows)) return;

        try {
            std::vector<LineInput> lines;
            std::map<std::wstring, JsonValue> feedback_per_photo;
            for (size_t i = 0; i < rows.size(); ++i) {
                auto& r = rows[i];
                int64_t q = 0;
                try_parse_uint_digits(trim_utf8(r.qty_text), 0, Rules::MaxQuantity, q);
                int64_t pid = create_or_link_product(r);
                LineInput inp;
                inp.product_id = pid;
                inp.quantity = q;
                inp.photo_order = r.photo_index + 1;
                if (r.original.has_value()) {
                    inp.original_order = r.original->original_order;
                    inp.marker = r.original->marker;
                    inp.raw_unit = r.original->raw_unit;
                    inp.raw_name = r.original->raw_name;
                    inp.review_note = r.hint;
                }
                lines.push_back(std::move(inp));

                if (r.original.has_value() && r.photo_index >= 0 && static_cast<size_t>(r.photo_index) < photo_paths.size()) {
                    auto& arr = feedback_per_photo[photo_paths[static_cast<size_t>(r.photo_index)]];
                    if (!arr.is_array()) arr = JsonValue::make_array();
                    JsonValue fbr = JsonValue::make_object();
                    fbr.set("RowId", JsonValue::make_string(r.original->row_id));
                    fbr.set("LineOrder", JsonValue::make_int(static_cast<int64_t>(i + 1)));
                    fbr.set("HumanConfirmed", JsonValue::make_bool(r.is_checked || r.edited || r.manually_selected));
                    JsonValue oj = JsonValue::make_object();
                    oj.set("Name", JsonValue::make_string(r.original->name));
                    oj.set("Spec", JsonValue::make_string(r.original->spec));
                    oj.set("Color", JsonValue::make_string(r.original->color));
                    oj.set("MaterialCode", JsonValue::make_string(r.original->material_code));
                    oj.set("Type", JsonValue::make_string(to_string(r.original->type)));
                    fbr.set("Original", std::move(oj));
                    arr.push(std::move(fbr));
                }
            }
            std::map<std::wstring, std::string> meta;
            for (auto& [pp, arr] : feedback_per_photo) {
                JsonValue fb = JsonValue::make_object();
                fb.set("Version", JsonValue::make_int(1));
                fb.set("Style", JsonValue::make_string(last_style));
                fb.set("Rows", std::move(arr));
                JsonValue wrap = JsonValue::make_object();
                wrap.set("feedback", std::move(fb));
                meta[pp] = wrap.dump(false);
            }
            self->service_.commit(DocumentKind::Purchase, "厂家", lines, new_guid_n(), photo_paths, meta);
            self->committed_ = true;
            DestroyWindow(self->hwnd_);
        } catch (const std::exception& ex) {
            show_warn(self->hwnd_, ex.what());
        }
    }
};

PhotoPurchaseWindow::PhotoPurchaseWindow(StockService& service, std::function<void(bool)> on_closed)
    : service_(service), on_closed_(std::move(on_closed)), impl_(std::make_unique<Impl>()) {
    impl_->self = this;
    impl_->work_dir = path_combine_w(path_combine_w(DataPaths::temp_directory_from_environment(), L"stock-recognition"), utf8_to_wide(new_guid_n()));
    ensure_dir_w(impl_->work_dir);

    HINSTANCE hinst = GetModuleHandleW(nullptr);
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = PhotoPurchaseWindow::WndProc;
        wc.hInstance = hinst;
        wc.lpszClassName = L"LsmPhotoPurchaseWin";
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        reg = true;
    }
    auto& t = app_theme();
    hwnd_ = CreateWindowExW(0, L"LsmPhotoPurchaseWin", L"拍照进货（左图右填，核对后入库）",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, t.sx(1360), t.sx(760), nullptr, nullptr, hinst, this);
    DragAcceptFiles(hwnd_, TRUE);
    center_window_on(hwnd_, nullptr);

    impl_->btn_pick = create_flat_btn(hwnd_, 201, "选照片", BtnVariant::Primary, hinst);
    impl_->btn_cam = create_flat_btn(hwnd_, 202, "拍照", BtnVariant::Secondary, hinst);
    impl_->btn_box = create_flat_btn(hwnd_, 203, "框选裁剪", BtnVariant::Secondary, hinst);
    impl_->btn_quad = create_flat_btn(hwnd_, 204, "四角校正", BtnVariant::Secondary, hinst);
    impl_->btn_rot = create_flat_btn(hwnd_, 205, "旋转90°", BtnVariant::Secondary, hinst);
    impl_->btn_reset = create_flat_btn(hwnd_, 206, "恢复原图", BtnVariant::Ghost, hinst);
    impl_->chk_confirm = create_checkbox(hwnd_, 207, "我看过截图，只上传框里的表格", false, hinst);

    auto rs = RecognitionSettings::load(service_.data_directory());
    std::string def_label = (rs.default_provider == "DeepSeek") ? "用 DeepSeek 识别（默认）" : "用千问识别（便宜）";
    impl_->btn_cloud = create_flat_btn(hwnd_, 208, def_label, BtnVariant::Success, hinst);
    impl_->btn_upgrade = create_flat_btn(hwnd_, 209, "换 DeepSeek 再认一次", BtnVariant::Wholesale, hinst);
    ShowWindow(impl_->btn_upgrade, SW_HIDE);
    impl_->btn_stop = create_flat_btn(hwnd_, 210, "停下", BtnVariant::SoftDanger, hinst);
    ShowWindow(impl_->btn_stop, SW_HIDE);
    impl_->btn_offline = create_flat_btn(hwnd_, 211, "本机识别（不花钱）", BtnVariant::Secondary, hinst);
    impl_->btn_settings = create_flat_btn(hwnd_, 212, "识别设置", BtnVariant::Ghost, hinst);

    impl_->btn_add = create_flat_btn(hwnd_, 301, "补一行", BtnVariant::Secondary, hinst);
    impl_->btn_del = create_flat_btn(hwnd_, 302, "删这行", BtnVariant::SoftDanger, hinst);
    impl_->btn_match = create_flat_btn(hwnd_, 303, "选已有货品", BtnVariant::Secondary, hinst);
    impl_->btn_create = create_flat_btn(hwnd_, 304, "按这行新建", BtnVariant::Secondary, hinst);
    impl_->btn_check_all = create_flat_btn(hwnd_, 305, "全部标为已核对", BtnVariant::Primary, hinst);

    impl_->gst.columns = {
        {"类型", 78, false, DT_CENTER},
        {"名称", 110, true, DT_LEFT},
        {"颜色", 100, true, DT_LEFT},
        {"规格/型号", 170, true, DT_LEFT},
        {"数量", 116, false, DT_CENTER},
        {"已核对", 72, false, DT_CENTER},
        {"俗名 / 提醒", 145, true, DT_LEFT}
    };
    impl_->gst.row_height = 50;
    impl_->gst.allow_sort = UiSettings::load(service_.data_directory()).allow_column_sort;
    impl_->gst.row_bg = [this](int r, bool sel) -> COLORREF {
        if (sel) return Colors::SelectedSurface;
        if (r >= 0 && static_cast<size_t>(r) < impl_->rows.size() && impl_->rows[static_cast<size_t>(r)].needs_attention())
            return Colors::WarningSurface;
        return (r % 2) ? Colors::ZebraSurface : Colors::Surface;
    };
    impl_->gst.draw_cell = [this](HDC hdc, int r, int c, const RECT& cell, bool, bool) {
        if (r < 0 || static_cast<size_t>(r) >= impl_->rows.size()) return;
        const auto& item = impl_->rows[static_cast<size_t>(r)];
        auto& th = app_theme();
        RECT pad{cell.left + th.sx(6), cell.top, cell.right - th.sx(6), cell.bottom};
        if (c == 0) {
            draw_text_utf8(hdc, item.type_name(), pad, Colors::Ink, th.font_body_bold, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else if (c == 1) draw_text_utf8(hdc, item.name, pad, Colors::Ink, th.font_body);
        else if (c == 2) draw_text_utf8(hdc, item.color, pad, Colors::Ink, th.font_body);
        else if (c == 3) draw_text_utf8(hdc, item.spec, pad, Colors::Ink, th.font_small, DT_LEFT | DT_VCENTER | DT_WORDBREAK);
        else if (c == 4) {
            int my = (cell.top + cell.bottom) / 2, bh = th.sx(30), bw = th.sx(26);
            RECT bm{cell.left + th.sx(4), my - bh / 2, cell.left + th.sx(4) + bw, my + bh / 2};
            RECT bp{cell.right - th.sx(4) - bw, my - bh / 2, cell.right - th.sx(4), my + bh / 2};
            fill_round_rect(hdc, bm, th.sx(5), Colors::SubtleSurface, Colors::Line, 1);
            draw_text_utf8(hdc, "−", bm, Colors::Ink, th.font_body_bold, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            fill_round_rect(hdc, bp, th.sx(5), Colors::SubtleSurface, Colors::Line, 1);
            draw_text_utf8(hdc, "+", bp, Colors::Ink, th.font_body_bold, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            draw_text_utf8(hdc, item.qty_text, {bm.right + 2, bm.top, bp.left - 2, bm.bottom}, Colors::Ink, th.font_body_bold, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else if (c == 5) {
            int sz = th.sx(20);
            int cx = (cell.left + cell.right) / 2, cy = (cell.top + cell.bottom) / 2;
            RECT box{cx - sz / 2, cy - sz / 2, cx + sz / 2, cy + sz / 2};
            fill_round_rect(hdc, box, th.sx(4), item.is_checked ? Colors::Success : Colors::Surface, item.is_checked ? Colors::Success : Colors::Muted, 1);
            if (item.is_checked) draw_text_utf8(hdc, "✓", box, Colors::White, th.font_body_bold, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else if (c == 6) {
            bool has_h = !trim_utf8(item.hint).empty();
            std::string l1 = has_h ? ProductNameFormatter::clean_single_line(item.hint)
                : (!trim_utf8(item.alias).empty() ? item.alias : "待设俗名");
            std::string l2 = has_h ? (!trim_utf8(item.alias).empty() ? ("俗名：" + item.alias) : item.product_text)
                : (item.product_id.has_value() ? "✓ 已有货品" : "新建货品");
            draw_text_utf8(hdc, l1, {pad.left, pad.top + th.sx(4), pad.right, pad.top + th.sx(26)}, has_h ? Colors::WarningInk : Colors::Ink, th.font_small);
            draw_text_utf8(hdc, l2, {pad.left, pad.top + th.sx(26), pad.right, pad.bottom - th.sx(2)}, item.product_id.has_value() ? Colors::SuccessInk : Colors::Muted, th.font_small);
        }
    };
    impl_->gst.on_select = [this](int) { impl_->sync_quick_bar(); };
    impl_->gst.on_cell_click = [this](int r, int c) {
        if (r < 0 || static_cast<size_t>(r) >= impl_->rows.size()) return;
        auto& item = impl_->rows[static_cast<size_t>(r)];
        if (c == 5) {
            item.is_checked = !item.is_checked;
            impl_->update_summary();
            InvalidateRect(impl_->grid, nullptr, FALSE);
        } else if (c == 4) {
            RECT cr{}; vgrid_get_cell_rect(impl_->grid, r, c, cr);
            POINT pt{}; GetCursorPos(&pt); ScreenToClient(impl_->grid, &pt);
            int w = cr.right - cr.left;
            if (pt.x < cr.left + w / 3) {
                int64_t q = 0; try_parse_uint_digits(trim_utf8(item.qty_text), 0, Rules::MaxQuantity, q);
                item.qty_text = std::to_string(std::max<int64_t>(0, q - 1));
                item.edited = true; impl_->update_summary(); InvalidateRect(impl_->grid, nullptr, FALSE);
            } else if (pt.x > cr.right - w / 3) {
                int64_t q = 0; try_parse_uint_digits(trim_utf8(item.qty_text), 0, Rules::MaxQuantity, q);
                item.qty_text = std::to_string(q + 1);
                item.edited = true; impl_->update_summary(); InvalidateRect(impl_->grid, nullptr, FALSE);
            } else {
                impl_->begin_inline_edit(r, c);
            }
        } else if (c >= 0 && c <= 3) {
            impl_->begin_inline_edit(r, c);
        }
    };
    impl_->gst.on_cell_dblclick = [this](int r, int c) {
        if (c == 6 && r >= 0 && static_cast<size_t>(r) < impl_->rows.size()) {
            auto& item = impl_->rows[static_cast<size_t>(r)];
            if (auto p = show_pick_product_dialog(hwnd_, service_, !item.name.empty() ? item.name : item.spec)) {
                item.apply_product(*p, "已选：" + p->display());
                item.manually_selected = true;
                impl_->sync_quick_bar();
                impl_->update_summary();
                InvalidateRect(impl_->grid, nullptr, FALSE);
            }
        }
    };
    impl_->grid = create_virtual_grid(hwnd_, 400, &impl_->gst, hinst);

    impl_->ed_alias = create_edit(hwnd_, 501, "", hinst, "俗名（店里叫法）");
    impl_->ed_code = create_edit(hwnd_, 502, "", hinst, "物料编码");
    impl_->lbl_hint = create_label(hwnd_, 503, "", t.font_small, hinst);
    impl_->lbl_summary = create_label(hwnd_, 504, "", t.font_body_bold, hinst);
    impl_->lbl_status = create_label(hwnd_, 505, impl_->status_text, t.font_body, hinst);
    impl_->btn_commit = create_flat_btn(hwnd_, 601, "确认入库", BtnVariant::Success, hinst);
    impl_->btn_cancel = create_flat_btn(hwnd_, IDCANCEL, "取消（不入库）", BtnVariant::Secondary, hinst);

    impl_->sync_quick_bar();
    impl_->update_summary();

    sort_listener_id_ = UiSettings::add_sort_listener([this](bool allow) {
        if (hwnd_ && IsWindow(hwnd_)) { impl_->gst.allow_sort = allow; InvalidateRect(impl_->grid, nullptr, FALSE); }
    });

    RECT cr{}; GetClientRect(hwnd_, &cr);
    SendMessageW(hwnd_, WM_SIZE, 0, MAKELPARAM(cr.right, cr.bottom));
}

PhotoPurchaseWindow::~PhotoPurchaseWindow() {
    if (sort_listener_id_) UiSettings::remove_sort_listener(sort_listener_id_);
    impl_->cancel_flag.store(true);
    delete_dir_recursive_w(impl_->work_dir);
}

void PhotoPurchaseWindow::show_and_activate() {
    if (!hwnd_) return;
    if (IsIconic(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
    else ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
}

void PhotoPurchaseWindow::close() {
    if (hwnd_ && IsWindow(hwnd_)) DestroyWindow(hwnd_);
}

LRESULT CALLBACK PhotoPurchaseWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<PhotoPurchaseWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_NCCREATE:
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
            return TRUE;
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN: {
            SetBkMode(reinterpret_cast<HDC>(wp), TRANSPARENT); SetTextColor(reinterpret_cast<HDC>(wp), Colors::Ink);
            return reinterpret_cast<LRESULT>(app_theme().br_surface);
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_DROPFILES: {
            if (!self) return 0;
            HDROP hd = reinterpret_cast<HDROP>(wp);
            wchar_t file[MAX_PATH]{};
            if (DragQueryFileW(hd, 0, file, MAX_PATH)) self->impl_->load_photo(file);
            DragFinish(hd);
            return 0;
        }
        case WM_APP_REC_DONE: {
            if (self) self->impl_->handle_rec_done(reinterpret_cast<AsyncRecResult*>(lp), wp != 0);
            return 0;
        }
        case WM_LBUTTONDOWN: {
            if (!self || !self->impl_->current_img) return 0;
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            const RECT& ir = self->impl_->img_draw_rect;
            if (!PtInRect(&ir, pt) || ir.right <= ir.left || ir.bottom <= ir.top) return 0;
            double nx = std::clamp(static_cast<double>(pt.x - ir.left) / (ir.right - ir.left), 0.0, 1.0);
            double ny = std::clamp(static_cast<double>(pt.y - ir.top) / (ir.bottom - ir.top), 0.0, 1.0);
            if (self->impl_->crop_mode == CropMode::Box) {
                self->impl_->dragging_box = true;
                self->impl_->box_start = {nx, ny};
                self->impl_->box_end = {nx, ny};
                SetCapture(hwnd);
                InvalidateRect(hwnd, nullptr, FALSE);
            } else if (self->impl_->crop_mode == CropMode::Quad) {
                self->impl_->quad_pts.push_back({nx, ny});
                if (self->impl_->quad_pts.size() == 4) {
                    try {
                        self->impl_->current_img = ImagePrep::warp_quad(*self->impl_->current_img, self->impl_->quad_pts);
                        self->impl_->crop_mode = CropMode::None;
                        self->impl_->quad_pts.clear();
                        SendMessageW(self->impl_->chk_confirm, BM_SETCHECK, BST_UNCHECKED, 0);
                        self->impl_->set_status("四角校正完成。请核对截图后点识别。");
                    } catch (const std::exception& ex) {
                        self->impl_->quad_pts.clear();
                        show_warn(hwnd, ex.what());
                    }
                } else {
                    static constexpr const char* kNames[] = {"左上","右上","右下","左下"};
                    self->impl_->set_status(std::string("已点 ") + std::to_string(self->impl_->quad_pts.size()) + " 个角，请点" + kNames[self->impl_->quad_pts.size()]);
                }
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (!self || !self->impl_->dragging_box) return 0;
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            const RECT& ir = self->impl_->img_draw_rect;
            if (ir.right > ir.left && ir.bottom > ir.top) {
                self->impl_->box_end = {
                    std::clamp(static_cast<double>(pt.x - ir.left) / (ir.right - ir.left), 0.0, 1.0),
                    std::clamp(static_cast<double>(pt.y - ir.top) / (ir.bottom - ir.top), 0.0, 1.0)
                };
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            if (!self || !self->impl_->dragging_box) return 0;
            self->impl_->dragging_box = false;
            ReleaseCapture();
            double x0 = std::min(self->impl_->box_start.x, self->impl_->box_end.x);
            double y0 = std::min(self->impl_->box_start.y, self->impl_->box_end.y);
            double w = std::abs(self->impl_->box_end.x - self->impl_->box_start.x);
            double h = std::abs(self->impl_->box_end.y - self->impl_->box_start.y);
            if (w >= 0.02 && h >= 0.02 && self->impl_->current_img) {
                self->impl_->current_img = ImagePrep::crop_box(*self->impl_->current_img, x0, y0, w, h);
                self->impl_->crop_mode = CropMode::None;
                SendMessageW(self->impl_->chk_confirm, BM_SETCHECK, BST_UNCHECKED, 0);
                self->impl_->set_status("框选裁剪完成。确认只剩表格后勾选确认并点识别。");
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps; DoubleBuffer db(hwnd, ps);
            auto& t = app_theme();
            FillRect(db.hdc, &db.rc, t.br_page);
            int cw = db.rc.right, ch = db.rc.bottom;
            int split = cw * 38 / 100;
            fill_round_rect(db.hdc, {t.sx(10), t.sx(10), split - t.sx(5), ch - t.sx(10)}, t.sx(10), Colors::Surface, Colors::Line, 1);
            fill_round_rect(db.hdc, {split + t.sx(5), t.sx(10), cw - t.sx(10), ch - t.sx(10)}, t.sx(10), Colors::Surface, Colors::Line, 1);

            RECT img_area{t.sx(20), t.sx(104), split - t.sx(15), ch - t.sx(196)};
            fill_round_rect(db.hdc, img_area, t.sx(8), Colors::SubtleSurface, Colors::Line, 1);
            if (self && self->impl_->current_img) {
                const auto& img = *self->impl_->current_img;
                int bw = img_area.right - img_area.left - t.sx(12);
                int bh = img_area.bottom - img_area.top - t.sx(12);
                double sc = std::min(static_cast<double>(bw) / img.width, static_cast<double>(bh) / img.height);
                int dw = std::max(1, static_cast<int>(img.width * sc));
                int dh = std::max(1, static_cast<int>(img.height * sc));
                int dx = img_area.left + t.sx(6) + (bw - dw) / 2;
                int dy = img_area.top + t.sx(6) + (bh - dh) / 2;
                self->impl_->img_draw_rect = {dx, dy, dx + dw, dy + dh};
                draw_image_fit(db.hdc, img, self->impl_->img_draw_rect, t.sx(2));

                if (self->impl_->dragging_box) {
                    int bx0 = dx + static_cast<int>(std::min(self->impl_->box_start.x, self->impl_->box_end.x) * dw);
                    int by0 = dy + static_cast<int>(std::min(self->impl_->box_start.y, self->impl_->box_end.y) * dh);
                    int bx1 = dx + static_cast<int>(std::max(self->impl_->box_start.x, self->impl_->box_end.x) * dw);
                    int by1 = dy + static_cast<int>(std::max(self->impl_->box_start.y, self->impl_->box_end.y) * dh);
                    HPEN pen = CreatePen(PS_SOLID, 3, RGB(255, 69, 0));
                    HGDIOBJ op = SelectObject(db.hdc, pen);
                    HGDIOBJ ob = SelectObject(db.hdc, GetStockObject(NULL_BRUSH));
                    Rectangle(db.hdc, bx0, by0, bx1, by1);
                    SelectObject(db.hdc, op); SelectObject(db.hdc, ob); DeleteObject(pen);
                }
                for (const auto& pt : self->impl_->quad_pts) {
                    int px = dx + static_cast<int>(pt.x * dw), py = dy + static_cast<int>(pt.y * dh);
                    HBRUSH br = CreateSolidBrush(RGB(255, 69, 0));
                    HGDIOBJ ob = SelectObject(db.hdc, br);
                    Ellipse(db.hdc, px - 7, py - 7, px + 7, py + 7);
                    SelectObject(db.hdc, ob); DeleteObject(br);
                }
            } else {
                draw_text_utf8(db.hdc, "把送货单照片拖到这里\n或点上方「选照片」", img_area, Colors::Muted, t.font_ui, DT_CENTER | DT_VCENTER);
            }
            // Quick edit bar bg
            RECT qbar{split + t.sx(15), ch - t.sx(144), cw - t.sx(20), ch - t.sx(68)};
            fill_round_rect(db.hdc, qbar, t.sx(8), Colors::SubtleSurface, Colors::Line, 1);
            draw_text_utf8(db.hdc, "俗名：", {qbar.left + t.sx(10), qbar.top + t.sx(8), qbar.left + t.sx(64), qbar.top + t.sx(42)}, Colors::Ink, t.font_body_bold);
            return 0;
        }
        case WM_SIZE: {
            if (!self || !self->impl_) return 0;
            auto& t = app_theme();
            int cw = LOWORD(lp), ch = HIWORD(lp);
            int split = cw * 38 / 100;
            int lx = t.sx(20), lw = split - t.sx(35);
            MoveWindow(self->impl_->btn_pick, lx, t.sx(20), t.sx(86), t.sx(36), TRUE);
            MoveWindow(self->impl_->btn_cam, lx + t.sx(92), t.sx(20), t.sx(70), t.sx(36), TRUE);
            MoveWindow(self->impl_->btn_box, lx + t.sx(168), t.sx(20), t.sx(92), t.sx(36), TRUE);
            MoveWindow(self->impl_->btn_quad, lx + t.sx(266), t.sx(20), t.sx(92), t.sx(36), TRUE);
            MoveWindow(self->impl_->btn_rot, lx, t.sx(62), t.sx(86), t.sx(34), TRUE);
            MoveWindow(self->impl_->btn_reset, lx + t.sx(92), t.sx(62), t.sx(92), t.sx(34), TRUE);

            MoveWindow(self->impl_->chk_confirm, lx, ch - t.sx(186), lw, t.sx(26), TRUE);
            MoveWindow(self->impl_->btn_cloud, lx, ch - t.sx(154), lw - t.sx(92), t.sx(40), TRUE);
            MoveWindow(self->impl_->btn_stop, lx + lw - t.sx(84), ch - t.sx(154), t.sx(84), t.sx(40), TRUE);
            MoveWindow(self->impl_->btn_upgrade, lx, ch - t.sx(108), lw, t.sx(36), TRUE);
            MoveWindow(self->impl_->btn_offline, lx, ch - t.sx(66), lw - t.sx(96), t.sx(38), TRUE);
            MoveWindow(self->impl_->btn_settings, lx + lw - t.sx(88), ch - t.sx(66), t.sx(88), t.sx(38), TRUE);

            int rx = split + t.sx(15), rw = cw - split - t.sx(35);
            MoveWindow(self->impl_->btn_add, rx, t.sx(20), t.sx(84), t.sx(38), TRUE);
            MoveWindow(self->impl_->btn_del, rx + t.sx(92), t.sx(20), t.sx(84), t.sx(38), TRUE);
            MoveWindow(self->impl_->btn_match, rx + t.sx(184), t.sx(20), t.sx(112), t.sx(38), TRUE);
            MoveWindow(self->impl_->btn_create, rx + t.sx(304), t.sx(20), t.sx(112), t.sx(38), TRUE);
            MoveWindow(self->impl_->btn_check_all, rx + rw - t.sx(150), t.sx(20), t.sx(150), t.sx(38), TRUE);

            MoveWindow(self->impl_->grid, rx, t.sx(68), rw, ch - t.sx(222), TRUE);
            MoveWindow(self->impl_->ed_alias, rx + t.sx(60), ch - t.sx(136), rw - t.sx(240), t.sx(32), TRUE);
            MoveWindow(self->impl_->ed_code, rx + rw - t.sx(168), ch - t.sx(136), t.sx(158), t.sx(32), TRUE);
            MoveWindow(self->impl_->lbl_hint, rx + t.sx(10), ch - t.sx(98), rw - t.sx(20), t.sx(24), TRUE);

            MoveWindow(self->impl_->lbl_summary, rx, ch - t.sx(58), rw - t.sx(290), t.sx(22), TRUE);
            MoveWindow(self->impl_->lbl_status, rx, ch - t.sx(34), rw - t.sx(290), t.sx(20), TRUE);
            MoveWindow(self->impl_->btn_commit, rx + rw - t.sx(276), ch - t.sx(56), t.sx(132), t.sx(42), TRUE);
            MoveWindow(self->impl_->btn_cancel, rx + rw - t.sx(134), ch - t.sx(56), t.sx(134), t.sx(42), TRUE);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_COMMAND: {
            if (!self) return 0;
            int id = LOWORD(wp), code = HIWORD(wp);
            auto& im = *self->impl_;
            if (id == IDCANCEL) { DestroyWindow(hwnd); return 0; }
            if (id == 501 && code == EN_CHANGE && !im.updating_bar && im.gst.selected_row >= 0 && static_cast<size_t>(im.gst.selected_row) < im.rows.size()) {
                auto& r = im.rows[static_cast<size_t>(im.gst.selected_row)];
                r.alias = get_window_text_utf8(im.ed_alias);
                r.alias_edited = true;
                InvalidateRect(im.grid, nullptr, FALSE);
                return 0;
            }
            if (id == 502 && code == EN_CHANGE && !im.updating_bar && im.gst.selected_row >= 0 && static_cast<size_t>(im.gst.selected_row) < im.rows.size()) {
                auto& r = im.rows[static_cast<size_t>(im.gst.selected_row)];
                r.code = get_window_text_utf8(im.ed_code);
                r.invalidate_match();
                InvalidateRect(im.grid, nullptr, FALSE);
                return 0;
            }
            if (id == 201) {
                auto f = open_file_dialog(hwnd, L"照片 (*.jpg;*.jpeg;*.png)\0*.jpg;*.jpeg;*.png\0", L"选择送货单照片");
                if (!f.empty()) im.load_photo(f);
            } else if (id == 202) {
                try { auto f = CameraCapture::capture_sync(hwnd); if (!f.empty()) im.load_photo(f); }
                catch (const std::exception& ex) { show_warn(hwnd, ex.what()); }
            } else if (id == 203 && im.current_img) {
                im.crop_mode = (im.crop_mode == CropMode::Box) ? CropMode::None : CropMode::Box;
                im.quad_pts.clear();
                im.set_status(im.crop_mode == CropMode::Box ? "在左边照片上按住鼠标拖动框选表格。" : "已退出框选。");
            } else if (id == 204 && im.current_img) {
                im.crop_mode = CropMode::Quad; im.quad_pts.clear();
                im.set_status("请依次点表格四个角：左上 → 右上 → 右下 → 左下。");
            } else if (id == 205 && im.current_img) {
                im.current_img = ImagePrep::rotate_90(*im.current_img);
                SendMessageW(im.chk_confirm, BM_SETCHECK, BST_UNCHECKED, 0);
                InvalidateRect(hwnd, nullptr, FALSE);
            } else if (id == 206 && im.original_img) {
                im.current_img = im.original_img; im.crop_mode = CropMode::None; im.quad_pts.clear();
                SendMessageW(im.chk_confirm, BM_SETCHECK, BST_UNCHECKED, 0);
                InvalidateRect(hwnd, nullptr, FALSE);
            } else if (id == 208) {
                auto rs = RecognitionSettings::load(self->service_.data_directory());
                im.start_cloud_recognition(rs.default_provider == "DeepSeek" ? RecognitionProviderKind::DeepSeek : RecognitionProviderKind::Qwen, false);
            } else if (id == 209) {
                std::string cost = RecognitionPolicy::cost_text(RecognitionProviderKind::DeepSeek, im.last_segment_count);
                if (Dialogs::confirm(hwnd, "换 DeepSeek 再认一次？",
                    "将替换刚刚这张照片的识别行。\n\n" + cost + "\n确认升级吗？", "确认升级", "先不用")) {
                    im.start_cloud_recognition(RecognitionProviderKind::DeepSeek, true);
                }
            } else if (id == 210) {
                im.cancel_flag.store(true);
            } else if (id == 211) {
                im.start_offline_ocr();
            } else if (id == 212) {
                show_recognition_settings_dialog(hwnd, self->service_);
            } else if (id == 301) {
                im.destroy_inline_edit(true);
                ReviewItem r; r.qty_text = "1"; r.type_index = 0;
                im.rows.push_back(std::move(r));
                im.gst.row_count = static_cast<int>(im.rows.size());
                im.gst.selected_row = im.gst.row_count - 1;
                vgrid_refresh(im.grid); im.update_summary(); im.sync_quick_bar();
            } else if (id == 302 && im.gst.selected_row >= 0 && static_cast<size_t>(im.gst.selected_row) < im.rows.size()) {
                im.destroy_inline_edit(false);
                im.rows.erase(im.rows.begin() + im.gst.selected_row);
                im.gst.row_count = static_cast<int>(im.rows.size());
                vgrid_refresh(im.grid); im.update_summary(); im.sync_quick_bar();
            } else if (id == 303 && im.gst.selected_row >= 0 && static_cast<size_t>(im.gst.selected_row) < im.rows.size()) {
                auto& item = im.rows[static_cast<size_t>(im.gst.selected_row)];
                if (auto p = show_pick_product_dialog(hwnd, self->service_, !item.name.empty() ? item.name : item.spec)) {
                    item.apply_product(*p, "已选：" + p->display());
                    item.manually_selected = true;
                    im.sync_quick_bar(); im.update_summary(); InvalidateRect(im.grid, nullptr, FALSE);
                }
            } else if (id == 304 && im.gst.selected_row >= 0 && static_cast<size_t>(im.gst.selected_row) < im.rows.size()) {
                if (Dialogs::new_product(hwnd, self->service_, "按这行新建货品", "0")) im.set_status("货品已建好，可点「选已有货品」关联。");
            } else if (id == 305) {
                int skipped = 0;
                for (auto& r : im.rows) {
                    if (!r.needs_attention()) r.is_checked = true;
                    else ++skipped;
                }
                im.update_summary(); InvalidateRect(im.grid, nullptr, FALSE);
                im.set_status(skipped > 0 ? ("已勾选无提醒行；跳过 " + std::to_string(skipped) + " 行黄色待核对行。") : "全部行已标为已核对。");
            } else if (id == 601) {
                im.commit_purchase();
            }
            return 0;
        }
        case WM_DESTROY:
            if (self) {
                self->impl_->destroy_inline_edit(false);
                self->hwnd_ = nullptr;
                auto cb = std::move(self->on_closed_);
                bool c = self->committed_;
                if (cb) cb(c);
            }
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace lsm::ui
