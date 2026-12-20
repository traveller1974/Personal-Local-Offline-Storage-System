#include "ui/dialogs.h"
#include "core/formatter.h"
#include "platform/image_prep.h"
#include "ui/controls.h"
#include "ui/theme.h"

#include <commctrl.h>
#include <algorithm>
#include <functional>

namespace lsm::ui::Dialogs {

namespace {

constexpr const wchar_t* kModalClass = L"LsmModalDlg";
bool g_modal_reg = false;

struct ModalState {
    bool done = false;
    bool accepted = false;
    std::function<void(HWND, int id)> on_cmd;
    std::function<void(HDC, HWND)> on_paint;
    std::function<void(HWND, int w, int h)> on_size;
};

LRESULT CALLBACK ModalWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<ModalState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_NCCREATE:
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
            return TRUE;
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN: {
            HDC hdc = reinterpret_cast<HDC>(wp);
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, Colors::Ink);
            return reinterpret_cast<LRESULT>(app_theme().br_surface);
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            DoubleBuffer db(hwnd, ps);
            FillRect(db.hdc, &db.rc, app_theme().br_page);
            auto& t = app_theme();
            RECT card{t.sx(12), t.sx(12), db.rc.right - t.sx(12), db.rc.bottom - t.sx(12)};
            fill_round_rect(db.hdc, card, t.sx(10), Colors::Surface, Colors::Line, 1);
            if (st && st->on_paint) st->on_paint(db.hdc, hwnd);
            return 0;
        }
        case WM_SIZE:
            if (st && st->on_size) st->on_size(hwnd, LOWORD(lp), HIWORD(lp));
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_COMMAND:
            if (st && st->on_cmd) st->on_cmd(hwnd, LOWORD(wp));
            return 0;
        case WM_CLOSE:
            if (st) { st->done = true; st->accepted = false; }
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void ensure_modal_class(HINSTANCE hinst) {
    if (g_modal_reg) return;
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = ModalWndProc;
    wc.hInstance = hinst;
    wc.lpszClassName = kModalClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    RegisterClassExW(&wc);
    g_modal_reg = true;
}

HWND create_modal(HWND owner, const std::string& title, int w96, int h96, bool resizable, ModalState* st) {
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    ensure_modal_class(hinst);
    register_custom_controls(hinst);
    auto& t = app_theme();
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    if (resizable) style |= WS_THICKFRAME | WS_MAXIMIZEBOX;
    RECT wr{0, 0, t.sx(w96), t.sx(h96)};
    AdjustWindowRectEx(&wr, style, FALSE, 0);
    HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, kModalClass, utf8_to_wide(title).c_str(),
        style, CW_USEDEFAULT, CW_USEDEFAULT, wr.right - wr.left, wr.bottom - wr.top,
        owner, nullptr, hinst, st);
    if (resizable) hide_minimize_button(hwnd);
    center_window_on(hwnd, owner);
    return hwnd;
}

bool run_modal_loop(HWND owner, HWND dlg, ModalState& st, HWND initial_focus = nullptr) {
    if (owner && IsWindow(owner)) EnableWindow(owner, FALSE);
    ShowWindow(dlg, SW_SHOW);
    UpdateWindow(dlg);
    if (initial_focus) SetFocus(initial_focus);
    MSG msg{};
    while (!st.done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
            st.done = true; st.accepted = false; break;
        }
        if (IsDialogMessageW(dlg, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (owner && IsWindow(owner)) {
        EnableWindow(owner, TRUE);
        SetForegroundWindow(owner);
    }
    DestroyWindow(dlg);
    return st.accepted;
}

// Generic form builder for clean, consistent modal forms
struct FormField {
    std::string label;
    HWND ctrl = nullptr;
    enum class Kind { Edit, Combo, Checkbox } kind = Kind::Edit;
    std::vector<std::string> items;
};

int64_t parse_qty_strict(std::string_view s, bool zero_ok) {
    std::string t = trim_utf8(s);
    int64_t v = 0;
    if (!try_parse_uint_digits(t, zero_ok ? 0 : 1, Rules::MaxQuantity, v)) {
        throw BusinessException(zero_ok ? "请填 0 或正整数。" : "请填大于 0 的整数。");
    }
    return v;
}

} // namespace

// ---------- Confirm ----------

bool confirm(HWND owner, const std::string& title, const std::string& message,
             const std::string& confirm_text, const std::string& cancel_text, bool danger) {
    auto& t = app_theme();
    int lines = 2 + static_cast<int>(message.size() / 42);
    int h = std::clamp(160 + lines * 26, 200, 420);
    ModalState st;
    HWND dlg = create_modal(owner, title, 540, h, false, &st);
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    HWND lbl = create_label(dlg, 10, message, t.font_ui, hinst, t.sx(28), t.sx(28), t.sx(484), t.sx(h - 110));
    (void)lbl;
    // Cancel left (safe default), Confirm right
    HWND btn_cancel = create_flat_btn(dlg, IDCANCEL, cancel_text, BtnVariant::Secondary, hinst,
        t.sx(28), t.sx(h - 70), t.sx(220), t.sx(44));
    create_flat_btn(dlg, IDOK, confirm_text, danger ? BtnVariant::Danger : BtnVariant::Primary, hinst,
        t.sx(268), t.sx(h - 70), t.sx(244), t.sx(44));
    st.on_cmd = [&](HWND, int id) {
        if (id == IDOK) { st.accepted = true; st.done = true; }
        else if (id == IDCANCEL) { st.accepted = false; st.done = true; }
    };
    return run_modal_loop(owner, dlg, st, btn_cancel);
}

// ---------- Photo Pick & Viewers ----------

bool pick_and_save_product_photo(HWND owner, StockService& service, const Product& product) {
    auto file = open_file_dialog(owner, L"图片文件 (*.jpg;*.jpeg;*.png)\0*.jpg;*.jpeg;*.png\0", L"选一张货品照片");
    if (file.empty()) return false;
    auto check = ProductPhotoLoader::load_local_preview(file, ProductPhotoLoader::PreviewWidth);
    if (!check.has_image()) {
        show_warn(owner, check.detail_message.empty() ? "这张照片打不开，换一张正常的 JPG 或 PNG 照片试试。" : check.detail_message);
        return false;
    }
    try {
        service.set_product_photo(product.id, file);
        ProductPhotoLoader::clear_cache();
        return true;
    } catch (const BusinessException& ex) {
        show_warn(owner, ex.what());
        return false;
    }
}

bool show_photo_viewer(HWND owner, StockService& service, const Product& product) {
    auto& t = app_theme();
    bool changed = false;
    Product cur = product;
    auto photo = ProductPhotoLoader::load(service, cur.photo_path, ProductPhotoLoader::ViewerWidth);
    ModalState st;
    HWND dlg = create_modal(owner, "查看货品照片", 820, 640, true, &st);
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    HWND lbl_title = create_label(dlg, 10, cur.display(), t.font_ui_bold, hinst, t.sx(28), t.sx(24), t.sx(760), t.sx(28));
    std::string stock_txt = "仓库 " + std::to_string(cur.warehouse) + " · 店面 " + std::to_string(cur.store) + " · 一共 " + std::to_string(cur.total()) + cur.unit;
    HWND lbl_sub = create_label(dlg, 11, stock_txt, t.font_body, hinst, t.sx(28), t.sx(54), t.sx(760), t.sx(24));
    HWND btn_pick = create_flat_btn(dlg, 200, photo.has_image() ? "换一张照片" : "添加照片", BtnVariant::Primary, hinst, 0, 0, t.sx(150), t.sx(44));
    HWND btn_close = create_flat_btn(dlg, IDCANCEL, "关闭", BtnVariant::Secondary, hinst, 0, 0, t.sx(110), t.sx(44));

    auto layout = [&](HWND wnd, int cw, int ch) {
        MoveWindow(lbl_title, t.sx(28), t.sx(24), cw - t.sx(56), t.sx(28), TRUE);
        MoveWindow(lbl_sub, t.sx(28), t.sx(54), cw - t.sx(56), t.sx(24), TRUE);
        MoveWindow(btn_close, cw - t.sx(138), ch - t.sx(70), t.sx(110), t.sx(44), TRUE);
        MoveWindow(btn_pick, cw - t.sx(302), ch - t.sx(70), t.sx(150), t.sx(44), TRUE);
        (void)wnd;
    };
    RECT cr{}; GetClientRect(dlg, &cr);
    layout(dlg, cr.right, cr.bottom);
    st.on_size = layout;
    st.on_paint = [&](HDC hdc, HWND wnd) {
        RECT r{}; GetClientRect(wnd, &r);
        RECT img_box{t.sx(28), t.sx(86), r.right - t.sx(28), r.bottom - t.sx(86)};
        fill_round_rect(hdc, img_box, t.sx(8), Colors::SubtleSurface, Colors::Line, 1);
        if (photo.has_image()) {
            RECT inner{img_box.left + t.sx(8), img_box.top + t.sx(8), img_box.right - t.sx(8), img_box.bottom - t.sx(8)};
            draw_image_fit(hdc, *photo.image, inner, t.sx(4));
        } else {
            draw_text_utf8(hdc, photo.detail_message.empty() ? "暂无照片" : photo.detail_message,
                img_box, Colors::Muted, t.font_ui, DT_CENTER | DT_VCENTER | DT_WORDBREAK);
        }
    };
    st.on_cmd = [&](HWND wnd, int id) {
        if (id == IDCANCEL) { st.done = true; }
        else if (id == 200) {
            if (pick_and_save_product_photo(wnd, service, cur)) {
                cur = service.get_product(cur.id);
                photo = ProductPhotoLoader::load(service, cur.photo_path, ProductPhotoLoader::ViewerWidth);
                set_btn_text(btn_pick, photo.has_image() ? "换一张照片" : "添加照片");
                changed = true;
                InvalidateRect(wnd, nullptr, FALSE);
            }
        }
    };
    run_modal_loop(owner, dlg, st);
    return changed;
}

void show_attachment_viewer(HWND owner, StockService& service, const DocumentRecord& doc) {
    if (doc.attachments.empty()) { show_info(owner, "这张单据没有附带原单照片。"); return; }
    auto& t = app_theme();
    size_t idx = 0;
    auto load_cur = [&]() {
        try {
            auto p = service.attachment_path(doc.attachments[idx]);
            return ProductPhotoLoader::load_local_preview(p, ProductPhotoLoader::ViewerWidth);
        } catch (...) {
            return ProductPhotoDisplay::empty();
        }
    };
    auto photo = load_cur();
    ModalState st;
    HWND dlg = create_modal(owner, "查看原单照片", 900, 700, true, &st);
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    HWND lbl = create_label(dlg, 10, "", t.font_ui_bold, hinst, t.sx(28), t.sx(24), t.sx(840), t.sx(28));
    auto update_title = [&]() {
        set_window_text_utf8(lbl, "原单照片（第 " + std::to_string(idx + 1) + " / " + std::to_string(doc.attachments.size()) +
            " 张） · " + DocumentDisplay::format_category_summary(doc.lines));
    };
    update_title();
    HWND btn_prev = doc.attachments.size() > 1 ? create_flat_btn(dlg, 201, "上一张", BtnVariant::Secondary, hinst, 0, 0, t.sx(110), t.sx(44)) : nullptr;
    HWND btn_next = doc.attachments.size() > 1 ? create_flat_btn(dlg, 202, "下一张", BtnVariant::Secondary, hinst, 0, 0, t.sx(110), t.sx(44)) : nullptr;
    HWND btn_close = create_flat_btn(dlg, IDCANCEL, "关闭", BtnVariant::Secondary, hinst, 0, 0, t.sx(110), t.sx(44));

    auto layout = [&](HWND, int cw, int ch) {
        MoveWindow(lbl, t.sx(28), t.sx(24), cw - t.sx(56), t.sx(28), TRUE);
        MoveWindow(btn_close, cw - t.sx(138), ch - t.sx(70), t.sx(110), t.sx(44), TRUE);
        if (btn_prev) MoveWindow(btn_prev, t.sx(28), ch - t.sx(70), t.sx(110), t.sx(44), TRUE);
        if (btn_next) MoveWindow(btn_next, t.sx(148), ch - t.sx(70), t.sx(110), t.sx(44), TRUE);
    };
    RECT cr{}; GetClientRect(dlg, &cr);
    layout(dlg, cr.right, cr.bottom);
    st.on_size = layout;
    st.on_paint = [&](HDC hdc, HWND wnd) {
        RECT r{}; GetClientRect(wnd, &r);
        RECT box{t.sx(28), t.sx(62), r.right - t.sx(28), r.bottom - t.sx(84)};
        fill_round_rect(hdc, box, t.sx(8), Colors::SubtleSurface, Colors::Line, 1);
        if (photo.has_image()) {
            RECT inner{box.left + t.sx(8), box.top + t.sx(8), box.right - t.sx(8), box.bottom - t.sx(8)};
            draw_image_fit(hdc, *photo.image, inner, t.sx(4));
        } else {
            draw_text_utf8(hdc, "这张原单照片暂时打不开或文件已移走。", box, Colors::Muted, t.font_ui, DT_CENTER | DT_VCENTER);
        }
    };
    st.on_cmd = [&](HWND wnd, int id) {
        if (id == IDCANCEL) st.done = true;
        else if (id == 201 && idx > 0) { --idx; photo = load_cur(); update_title(); InvalidateRect(wnd, nullptr, FALSE); }
        else if (id == 202 && idx + 1 < doc.attachments.size()) { ++idx; photo = load_cur(); update_title(); InvalidateRect(wnd, nullptr, FALSE); }
    };
    run_modal_loop(owner, dlg, st);
}

// ---------- Simple 1-to-4 field modal forms ----------

bool purchase(HWND owner, StockService& service, const Product& product) {
    auto& t = app_theme();
    ModalState st;
    HWND dlg = create_modal(owner, "自己填单进货", 540, 290, false, &st);
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    create_label(dlg, 10, product.display(), t.font_ui_bold, hinst, t.sx(28), t.sx(28), t.sx(484), t.sx(28));
    create_label(dlg, 11, "当前：仓库 " + std::to_string(product.warehouse) + " · 店面 " + std::to_string(product.store) + " · 一共 " + std::to_string(product.total()) + product.unit,
        t.font_body, hinst, t.sx(28), t.sx(58), t.sx(484), t.sx(24));
    create_label(dlg, 12, "进了多少（记入仓库）", t.font_body_bold, hinst, t.sx(28), t.sx(96), t.sx(484), t.sx(24));
    HWND ed_qty = create_edit(dlg, 101, "1", hinst, "", false, false, t.sx(28), t.sx(124), t.sx(484), t.sx(38));
    HWND lbl_err = create_label(dlg, 13, "", t.font_body_bold, hinst, t.sx(28), t.sx(170), t.sx(484), t.sx(34));
    create_flat_btn(dlg, IDOK, "确认进货入库", BtnVariant::Primary, hinst, t.sx(28), t.sx(216), t.sx(180), t.sx(44));
    create_flat_btn(dlg, IDCANCEL, "取消", BtnVariant::Secondary, hinst, t.sx(220), t.sx(216), t.sx(120), t.sx(44));

    std::string key = new_guid_n();
    st.on_cmd = [&](HWND, int id) {
        if (id == IDCANCEL) { st.done = true; return; }
        if (id == IDOK) {
            try {
                int64_t q = parse_qty_strict(get_window_text_utf8(ed_qty), false);
                service.commit(DocumentKind::Purchase, "厂家", {{product.id, q}}, key);
                st.accepted = true; st.done = true;
            } catch (const std::exception& ex) { set_window_text_utf8(lbl_err, ex.what()); }
        }
    };
    SendMessageW(ed_qty, EM_SETSEL, 0, -1);
    return run_modal_loop(owner, dlg, st, ed_qty);
}

bool sale(HWND owner, StockService& service, const Product& product, std::string* warning_out) {
    auto& t = app_theme();
    ModalState st;
    HWND dlg = create_modal(owner, "零售出货", 540, 360, false, &st);
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    create_label(dlg, 10, product.display(), t.font_ui_bold, hinst, t.sx(28), t.sx(28), t.sx(484), t.sx(28));
    create_label(dlg, 11, "当前：仓库 " + std::to_string(product.warehouse) + " · 店面 " + std::to_string(product.store) + " · 一共 " + std::to_string(product.total()) + product.unit,
        t.font_body, hinst, t.sx(28), t.sx(58), t.sx(484), t.sx(24));
    create_label(dlg, 12, "卖了多少（零售）", t.font_body_bold, hinst, t.sx(28), t.sx(96), t.sx(484), t.sx(24));
    HWND ed_qty = create_edit(dlg, 101, "1", hinst, "", false, false, t.sx(28), t.sx(124), t.sx(484), t.sx(38));
    create_label(dlg, 13, "备注 / 收据号（选填）", t.font_body_bold, hinst, t.sx(28), t.sx(172), t.sx(484), t.sx(24));
    HWND ed_note = create_edit(dlg, 102, "", hinst, "比如：两联收据 #012", false, false, t.sx(28), t.sx(200), t.sx(484), t.sx(38));
    HWND lbl_err = create_label(dlg, 14, "", t.font_body_bold, hinst, t.sx(28), t.sx(246), t.sx(484), t.sx(32));
    create_flat_btn(dlg, IDOK, "确认零售出货", BtnVariant::Primary, hinst, t.sx(28), t.sx(286), t.sx(180), t.sx(44));
    create_flat_btn(dlg, IDCANCEL, "取消", BtnVariant::Secondary, hinst, t.sx(220), t.sx(286), t.sx(120), t.sx(44));

    std::string key = new_guid_n();
    st.on_cmd = [&](HWND wnd, int id) {
        if (id == IDCANCEL) { st.done = true; return; }
        if (id == IDOK) {
            try {
                int64_t q = parse_qty_strict(get_window_text_utf8(ed_qty), false);
                Product cur = service.get_product(product.id);
                if (!cur.allow_negative() && cur.warehouse < q && cur.total() >= q) {
                    int64_t need = q - cur.warehouse;
                    if (!confirm(wnd, "仓库不够，从店面一起出？",
                        "仓库只有 " + std::to_string(cur.warehouse) + " " + cur.unit + "，需要再从店面拿 " +
                        std::to_string(need) + " " + cur.unit + "。\n\n确认会自动记一笔调拨并完成出货。",
                        "好，自动调拨并出货", "先不卖了")) return;
                    service.transfer(cur.id, need, false, key + "-tr");
                }
                service.commit(DocumentKind::Sale, "零售", {{cur.id, q}}, key, {}, {}, std::nullopt, get_window_text_utf8(ed_note));
                Product after = service.get_product(cur.id);
                if (after.warehouse < 0 && warning_out) {
                    *warning_out = "提醒：" + cur.short_title() + " 仓库已经卖到 " + std::to_string(after.warehouse) + " 了，记得补录进货或盘点。";
                }
                st.accepted = true; st.done = true;
            } catch (const std::exception& ex) { set_window_text_utf8(lbl_err, ex.what()); }
        }
    };
    SendMessageW(ed_qty, EM_SETSEL, 0, -1);
    return run_modal_loop(owner, dlg, st, ed_qty);
}

bool transfer(HWND owner, StockService& service, const Product& product) {
    auto& t = app_theme();
    ModalState st;
    HWND dlg = create_modal(owner, "仓库 ↔ 店面调拨", 540, 350, false, &st);
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    create_label(dlg, 10, product.display(), t.font_ui_bold, hinst, t.sx(28), t.sx(28), t.sx(484), t.sx(28));
    create_label(dlg, 11, "当前：仓库 " + std::to_string(product.warehouse) + " · 店面 " + std::to_string(product.store),
        t.font_body, hinst, t.sx(28), t.sx(58), t.sx(484), t.sx(24));
    create_label(dlg, 12, "怎么搬", t.font_body_bold, hinst, t.sx(28), t.sx(96), t.sx(484), t.sx(24));
    HWND cb = create_combo(dlg, 101, hinst, t.sx(28), t.sx(124), t.sx(484), t.sx(120));
    SendMessageW(cb, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"仓库搬到店面"));
    SendMessageW(cb, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"店面搬回仓库"));
    SendMessageW(cb, CB_SETCURSEL, 0, 0);
    create_label(dlg, 13, "搬多少", t.font_body_bold, hinst, t.sx(28), t.sx(172), t.sx(484), t.sx(24));
    HWND ed_qty = create_edit(dlg, 102, "1", hinst, "", false, false, t.sx(28), t.sx(200), t.sx(484), t.sx(38));
    HWND lbl_err = create_label(dlg, 14, "", t.font_body_bold, hinst, t.sx(28), t.sx(244), t.sx(484), t.sx(28));
    create_flat_btn(dlg, IDOK, "确认调拨", BtnVariant::Primary, hinst, t.sx(28), t.sx(280), t.sx(160), t.sx(44));
    create_flat_btn(dlg, IDCANCEL, "取消", BtnVariant::Secondary, hinst, t.sx(200), t.sx(280), t.sx(120), t.sx(44));
    std::string key = new_guid_n();
    st.on_cmd = [&](HWND, int id) {
        if (id == IDCANCEL) { st.done = true; return; }
        if (id == IDOK) {
            try {
                bool w2s = (SendMessageW(cb, CB_GETCURSEL, 0, 0) == 0);
                int64_t q = parse_qty_strict(get_window_text_utf8(ed_qty), false);
                service.transfer(product.id, q, w2s, key);
                st.accepted = true; st.done = true;
            } catch (const std::exception& ex) { set_window_text_utf8(lbl_err, ex.what()); }
        }
    };
    return run_modal_loop(owner, dlg, st, ed_qty);
}

bool adjust(HWND owner, StockService& service, const Product& product) {
    auto& t = app_theme();
    ModalState st;
    HWND dlg = create_modal(owner, "盘点校准", 540, 400, false, &st);
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    create_label(dlg, 10, product.display(), t.font_ui_bold, hinst, t.sx(28), t.sx(28), t.sx(484), t.sx(28));
    create_label(dlg, 11, "账上：仓库 " + std::to_string(product.warehouse) + " · 店面 " + std::to_string(product.store),
        t.font_body, hinst, t.sx(28), t.sx(58), t.sx(484), t.sx(24));
    create_label(dlg, 12, "仓库实际数出几件", t.font_body_bold, hinst, t.sx(28), t.sx(94), t.sx(484), t.sx(24));
    HWND ed_w = create_edit(dlg, 101, std::to_string(std::max<int64_t>(0, product.warehouse)), hinst, "", false, false, t.sx(28), t.sx(120), t.sx(484), t.sx(38));
    create_label(dlg, 13, "店面实际数出几件", t.font_body_bold, hinst, t.sx(28), t.sx(166), t.sx(484), t.sx(24));
    HWND ed_s = create_edit(dlg, 102, std::to_string(std::max<int64_t>(0, product.store)), hinst, "", false, false, t.sx(28), t.sx(192), t.sx(484), t.sx(38));
    create_label(dlg, 14, "为什么对不上", t.font_body_bold, hinst, t.sx(28), t.sx(238), t.sx(484), t.sx(24));
    HWND ed_r = create_edit(dlg, 103, "数过了", hinst, "", false, false, t.sx(28), t.sx(264), t.sx(484), t.sx(38));
    HWND lbl_err = create_label(dlg, 15, "", t.font_body_bold, hinst, t.sx(28), t.sx(306), t.sx(484), t.sx(24));
    create_flat_btn(dlg, IDOK, "保存盘点结果", BtnVariant::Primary, hinst, t.sx(28), t.sx(334), t.sx(180), t.sx(44));
    create_flat_btn(dlg, IDCANCEL, "取消", BtnVariant::Secondary, hinst, t.sx(220), t.sx(334), t.sx(120), t.sx(44));
    std::string key = new_guid_n();
    st.on_cmd = [&](HWND, int id) {
        if (id == IDCANCEL) { st.done = true; return; }
        if (id == IDOK) {
            try {
                int64_t w = parse_qty_strict(get_window_text_utf8(ed_w), true);
                int64_t s = parse_qty_strict(get_window_text_utf8(ed_s), true);
                service.adjust_stock(product.id, w, s, get_window_text_utf8(ed_r), key);
                st.accepted = true; st.done = true;
            } catch (const std::exception& ex) { set_window_text_utf8(lbl_err, ex.what()); }
        }
    };
    return run_modal_loop(owner, dlg, st, ed_w);
}

bool missing_mark(HWND owner, StockService& service, const Product& product) {
    auto& t = app_theme();
    ModalState st;
    HWND dlg = create_modal(owner, "缺件标记（只作提醒）", 540, 340, false, &st);
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    create_label(dlg, 10, product.display(), t.font_ui_bold, hinst, t.sx(28), t.sx(28), t.sx(484), t.sx(28));
    create_label(dlg, 11, "缺件只作备忘参考，不扣可卖数、不拦截出货。", t.font_body, hinst, t.sx(28), t.sx(58), t.sx(484), t.sx(24));
    create_label(dlg, 12, "有几件缺东西", t.font_body_bold, hinst, t.sx(28), t.sx(94), t.sx(484), t.sx(24));
    HWND ed_c = create_edit(dlg, 101, std::to_string(product.missing_count), hinst, "", false, false, t.sx(28), t.sx(120), t.sx(484), t.sx(38));
    create_label(dlg, 13, "缺什么（比如：缺后视镜、缺充电器）", t.font_body_bold, hinst, t.sx(28), t.sx(168), t.sx(484), t.sx(24));
    HWND ed_n = create_edit(dlg, 102, product.missing_note, hinst, "", false, false, t.sx(28), t.sx(194), t.sx(484), t.sx(38));
    HWND lbl_err = create_label(dlg, 14, "", t.font_body_bold, hinst, t.sx(28), t.sx(240), t.sx(484), t.sx(26));
    create_flat_btn(dlg, IDOK, "保存标记", BtnVariant::Primary, hinst, t.sx(28), t.sx(274), t.sx(160), t.sx(44));
    create_flat_btn(dlg, IDCANCEL, "取消，不保存", BtnVariant::Secondary, hinst, t.sx(200), t.sx(274), t.sx(160), t.sx(44));
    st.on_cmd = [&](HWND, int id) {
        if (id == IDCANCEL) { st.done = true; return; }
        if (id == IDOK) {
            try {
                int64_t cnt = parse_qty_strict(get_window_text_utf8(ed_c), true);
                service.set_missing_mark(product.id, cnt, get_window_text_utf8(ed_n));
                st.accepted = true; st.done = true;
            } catch (const std::exception& ex) { set_window_text_utf8(lbl_err, ex.what()); }
        }
    };
    return run_modal_loop(owner, dlg, st, ed_c);
}

bool product_detail(HWND owner, StockService& service, const Product& product) {
    auto& t = app_theme();
    bool photo_changed = false;
    Product cur = product;
    auto photo = ProductPhotoLoader::load(service, cur.photo_path, ProductPhotoLoader::PreviewWidth);
    ModalState st;
    HWND dlg = create_modal(owner, "货品详情与备注", 620, 620, false, &st);
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    create_label(dlg, 10, cur.display(), t.font_ui_bold, hinst, t.sx(28), t.sx(24), t.sx(564), t.sx(28));
    create_label(dlg, 11, "仓库 " + std::to_string(cur.warehouse) + " · 店面 " + std::to_string(cur.store) + " · 缺件 " + std::to_string(cur.missing_count),
        t.font_body, hinst, t.sx(28), t.sx(54), t.sx(564), t.sx(22));
    HWND btn_pick = create_flat_btn(dlg, 201, photo.has_image() ? "换一张照片" : "给这件货选一张照片", BtnVariant::Secondary, hinst,
        t.sx(256), t.sx(96), t.sx(200), t.sx(42));
    HWND btn_view = create_flat_btn(dlg, 202, "查看大图", BtnVariant::Ghost, hinst,
        t.sx(256), t.sx(146), t.sx(140), t.sx(38));

    create_label(dlg, 12, "俗名 / 店里叫法（优先显示，随时改不锁账）", t.font_body_bold, hinst, t.sx(28), t.sx(206), t.sx(564), t.sx(22));
    HWND ed_alias = create_edit(dlg, 101, cur.alias, hinst, "比如：路行M3 红", false, false, t.sx(28), t.sx(230), t.sx(564), t.sx(36));
    create_label(dlg, 13, "放在哪（比如：靠墙第二排、后院、店门口）", t.font_body_bold, hinst, t.sx(28), t.sx(274), t.sx(564), t.sx(22));
    HWND ed_loc = create_edit(dlg, 102, cur.location, hinst, "", false, false, t.sx(28), t.sx(298), t.sx(564), t.sx(36));
    create_label(dlg, 14, "备注（其他补充说明，可空着）", t.font_body_bold, hinst, t.sx(28), t.sx(342), t.sx(564), t.sx(22));
    HWND ed_note = create_edit(dlg, 103, cur.note, hinst, "", false, false, t.sx(28), t.sx(366), t.sx(564), t.sx(36));
    create_label(dlg, 15, "适配车型（多种车用顿号“、”隔开）", t.font_body_bold, hinst, t.sx(28), t.sx(410), t.sx(564), t.sx(22));
    HWND ed_fit = create_edit(dlg, 104, cur.fit_models, hinst, "", false, false, t.sx(28), t.sx(434), t.sx(564), t.sx(36));
    HWND chk_active = create_checkbox(dlg, 105, "正在卖（去掉勾选就是停用，旧账不动、列表不显示）", cur.active, hinst,
        t.sx(28), t.sx(482), t.sx(564), t.sx(28));
    HWND lbl_err = create_label(dlg, 16, "", t.font_body_bold, hinst, t.sx(28), t.sx(514), t.sx(564), t.sx(24));
    create_flat_btn(dlg, IDOK, "保存修改", BtnVariant::Primary, hinst, t.sx(28), t.sx(548), t.sx(160), t.sx(44));
    create_flat_btn(dlg, IDCANCEL, "取消，不保存", BtnVariant::Secondary, hinst, t.sx(200), t.sx(548), t.sx(160), t.sx(44));

    st.on_paint = [&](HDC hdc, HWND) {
        RECT box{t.sx(28), t.sx(86), t.sx(242), t.sx(196)};
        fill_round_rect(hdc, box, t.sx(8), Colors::SubtleSurface, Colors::Line, 1);
        if (photo.has_image()) {
            RECT inner{box.left + t.sx(4), box.top + t.sx(4), box.right - t.sx(4), box.bottom - t.sx(4)};
            draw_image_fit(hdc, *photo.image, inner, t.sx(4));
        } else {
            draw_text_utf8(hdc, photo.short_label.empty() ? "无图" : photo.short_label, box, Colors::Muted, t.font_body, DT_CENTER | DT_VCENTER);
        }
    };
    st.on_cmd = [&](HWND wnd, int id) {
        if (id == IDCANCEL) { st.accepted = photo_changed; st.done = true; return; }
        if (id == 201) {
            if (pick_and_save_product_photo(wnd, service, cur)) {
                cur = service.get_product(cur.id);
                photo = ProductPhotoLoader::load(service, cur.photo_path, ProductPhotoLoader::PreviewWidth);
                set_btn_text(btn_pick, "换一张照片");
                photo_changed = true;
                InvalidateRect(wnd, nullptr, FALSE);
            }
            return;
        }
        if (id == 202 && photo.has_image()) {
            if (show_photo_viewer(wnd, service, cur)) {
                cur = service.get_product(cur.id);
                photo = ProductPhotoLoader::load(service, cur.photo_path, ProductPhotoLoader::PreviewWidth);
                photo_changed = true;
                InvalidateRect(wnd, nullptr, FALSE);
            }
            return;
        }
        if (id == IDOK) {
            try {
                std::string loc = get_window_text_utf8(ed_loc);
                std::string alias = get_window_text_utf8(ed_alias);
                service.update_product_extras(cur.id, get_window_text_utf8(ed_note), get_window_text_utf8(ed_fit), &loc, &alias);
                bool active = (SendMessageW(chk_active, BM_GETCHECK, 0, 0) == BST_CHECKED);
                if (active != cur.active) service.update_product(cur.id, cur.name, cur.spec, active);
                st.accepted = true; st.done = true;
            } catch (const std::exception& ex) { set_window_text_utf8(lbl_err, ex.what()); }
        }
    };
    (void)btn_view;
    return run_modal_loop(owner, dlg, st, ed_alias);
}

bool new_product(HWND owner, StockService& service, const std::string& title, const std::string& default_quantity) {
    auto& t = app_theme();
    std::wstring chosen_photo;
    ModalState st;
    HWND dlg = create_modal(owner, title, 580, 680, false, &st);
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    create_label(dlg, 10, "是什么货", t.font_body_bold, hinst, t.sx(28), t.sx(22), t.sx(524), t.sx(22));
    HWND cb_type = create_combo(dlg, 101, hinst, t.sx(28), t.sx(46), t.sx(524), t.sx(180));
    SendMessageW(cb_type, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"成车"));
    SendMessageW(cb_type, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"电池"));
    SendMessageW(cb_type, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"充电器"));
    SendMessageW(cb_type, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"配件（附件）"));
    SendMessageW(cb_type, CB_SETCURSEL, 0, 0);

    int y = 90;
    auto add_field = [&](int id, const char* lbl, const std::string& val = "") -> HWND {
        create_label(dlg, id + 50, lbl, t.font_body_bold, hinst, t.sx(28), t.sx(y), t.sx(524), t.sx(22));
        HWND ed = create_edit(dlg, id, val, hinst, "", false, false, t.sx(28), t.sx(y + 22), t.sx(524), t.sx(34));
        y += 62;
        return ed;
    };
    HWND ed_name = add_field(102, "名称 / 型号");
    HWND ed_spec = add_field(103, "规格（比如 48V20Ah）");
    HWND ed_color = add_field(104, "颜色（电池和充电器不用填）");
    HWND ed_code = add_field(105, "编码（没有可空着）");
    HWND ed_qty = add_field(106, "先进多少（可以先填 0）", default_quantity);
    HWND ed_alias = add_field(107, "俗名 / 店里叫法（选填）");
    HWND ed_loc = add_field(108, "放在哪（选填）");
    HWND ed_note = add_field(109, "备注（选填）");

    HWND btn_photo = create_flat_btn(dlg, 201, "选一张照片（可选）", BtnVariant::Secondary, hinst, t.sx(28), t.sx(y + 4), t.sx(190), t.sx(38));
    HWND lbl_photo = create_label(dlg, 170, "未选照片", t.font_small, hinst, t.sx(228), t.sx(y + 12), t.sx(320), t.sx(24));
    HWND lbl_err = create_label(dlg, 171, "", t.font_body_bold, hinst, t.sx(28), t.sx(y + 48), t.sx(524), t.sx(24));
    create_flat_btn(dlg, IDOK, "保存货品", BtnVariant::Primary, hinst, t.sx(28), t.sx(614), t.sx(160), t.sx(44));
    create_flat_btn(dlg, IDCANCEL, "取消", BtnVariant::Secondary, hinst, t.sx(200), t.sx(614), t.sx(120), t.sx(44));
    (void)btn_photo;

    std::string key = new_guid_n();
    st.on_cmd = [&](HWND wnd, int id) {
        if (id == IDCANCEL) { st.done = true; return; }
        if (id == 101) {
            int sel = static_cast<int>(SendMessageW(cb_type, CB_GETCURSEL, 0, 0));
            bool no_color = (sel == 1 || sel == 2);
            EnableWindow(ed_color, !no_color);
            if (no_color) set_window_text_utf8(ed_color, "");
            return;
        }
        if (id == 201) {
            auto f = open_file_dialog(wnd, L"图片文件 (*.jpg;*.jpeg;*.png)\0*.jpg;*.jpeg;*.png\0", L"选择货品照片");
            if (!f.empty()) {
                chosen_photo = f;
                set_window_text_utf8(lbl_photo, wide_to_utf8(path_filename_w(f)));
            }
            return;
        }
        if (id == IDOK) {
            try {
                int sel = static_cast<int>(SendMessageW(cb_type, CB_GETCURSEL, 0, 0));
                ProductType pt = static_cast<ProductType>(sel + 1);
                int64_t q = parse_qty_strict(get_window_text_utf8(ed_qty), true);
                std::string loc = get_window_text_utf8(ed_loc);
                std::string alias = get_window_text_utf8(ed_alias);
                if (utf8_codepoint_length(trim_utf8(loc)) > 120) throw BusinessException("「放在哪」最多写 120 字。");
                int64_t pid = service.purchase_new_product(pt, get_window_text_utf8(ed_name),
                    get_window_text_utf8(ed_spec), get_window_text_utf8(ed_color),
                    get_window_text_utf8(ed_code), q, key);
                service.update_product_extras(pid, get_window_text_utf8(ed_note), "", &loc, &alias);
                if (!chosen_photo.empty()) service.set_product_photo(pid, chosen_photo);
                ProductPhotoLoader::clear_cache();
                st.accepted = true; st.done = true;
            } catch (const std::exception& ex) { set_window_text_utf8(lbl_err, ex.what()); }
        }
    };
    return run_modal_loop(owner, dlg, st, ed_name);
}

bool new_accessory(HWND owner, StockService& service) {
    auto& t = app_theme();
    std::wstring chosen_photo;
    ModalState st;
    HWND dlg = create_modal(owner, "配件建档", 560, 560, false, &st);
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    int y = 24;
    auto add_field = [&](int id, const char* lbl, const std::string& val = "") -> HWND {
        create_label(dlg, id + 50, lbl, t.font_body_bold, hinst, t.sx(28), t.sx(y), t.sx(504), t.sx(22));
        HWND ed = create_edit(dlg, id, val, hinst, "", false, false, t.sx(28), t.sx(y + 22), t.sx(504), t.sx(34));
        y += 64;
        return ed;
    };
    HWND ed_name = add_field(101, "型号 / 名字（必填）");
    HWND ed_alias = add_field(102, "俗名 / 店里叫法（选填）");
    HWND ed_loc = add_field(103, "放在哪（选填）");
    HWND ed_note = add_field(104, "备注（选填）");
    HWND ed_fit = add_field(105, "能装什么车（选填）");
    HWND ed_qty = add_field(106, "仓库有几件", "0");
    create_flat_btn(dlg, 201, "选一张照片（可选）", BtnVariant::Secondary, hinst, t.sx(28), t.sx(y + 4), t.sx(190), t.sx(38));
    HWND lbl_photo = create_label(dlg, 170, "未选照片", t.font_small, hinst, t.sx(228), t.sx(y + 12), t.sx(300), t.sx(24));
    HWND lbl_err = create_label(dlg, 171, "", t.font_body_bold, hinst, t.sx(28), t.sx(y + 48), t.sx(504), t.sx(24));
    create_flat_btn(dlg, IDOK, "建好配件", BtnVariant::Primary, hinst, t.sx(28), t.sx(494), t.sx(160), t.sx(44));
    create_flat_btn(dlg, IDCANCEL, "取消，不建了", BtnVariant::Secondary, hinst, t.sx(200), t.sx(494), t.sx(160), t.sx(44));

    std::string key = new_guid_n();
    st.on_cmd = [&](HWND wnd, int id) {
        if (id == IDCANCEL) { st.done = true; return; }
        if (id == 201) {
            auto f = open_file_dialog(wnd, L"图片文件 (*.jpg;*.jpeg;*.png)\0*.jpg;*.jpeg;*.png\0", L"选择配件照片");
            if (!f.empty()) { chosen_photo = f; set_window_text_utf8(lbl_photo, wide_to_utf8(path_filename_w(f))); }
            return;
        }
        if (id == IDOK) {
            try {
                int64_t q = parse_qty_strict(get_window_text_utf8(ed_qty), true);
                std::string loc = get_window_text_utf8(ed_loc);
                std::string alias = get_window_text_utf8(ed_alias);
                int64_t pid = service.create_accessory(get_window_text_utf8(ed_name),
                    get_window_text_utf8(ed_note), get_window_text_utf8(ed_fit),
                    q, 0, chosen_photo.empty() ? nullptr : &chosen_photo, key);
                service.update_product_extras(pid, get_window_text_utf8(ed_note), get_window_text_utf8(ed_fit), &loc, &alias);
                ProductPhotoLoader::clear_cache();
                st.accepted = true; st.done = true;
            } catch (const std::exception& ex) { set_window_text_utf8(lbl_err, ex.what()); }
        }
    };
    return run_modal_loop(owner, dlg, st, ed_name);
}

bool void_document(HWND owner, StockService& service, const DocumentRecord& doc) {
    if (!DocumentDisplay::can_void(doc.kind, doc.status)) {
        show_info(owner, "这张单据不能作废（只能作废还没作废的进货单和出货单）。");
        return false;
    }
    auto& t = app_theme();
    ModalState st;
    HWND dlg = create_modal(owner, "作废这张单据", 560, 320, false, &st);
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    std::string summary = doc.business_date.to_iso() + " " + Rules::kind_name(doc.kind) + "（" + doc.channel + "） " +
                          DocumentDisplay::format_category_summary(doc.lines);
    create_label(dlg, 10, summary, t.font_ui_bold, hinst, t.sx(28), t.sx(28), t.sx(504), t.sx(44));
    create_label(dlg, 11, "作废后库存会自动恢复，原单保留并标注“已作废”。", t.font_body, hinst, t.sx(28), t.sx(76), t.sx(504), t.sx(24));
    create_label(dlg, 12, "为什么作废", t.font_body_bold, hinst, t.sx(28), t.sx(114), t.sx(504), t.sx(24));
    HWND ed_r = create_edit(dlg, 101, "记错了", hinst, "", false, false, t.sx(28), t.sx(140), t.sx(504), t.sx(38));
    HWND lbl_err = create_label(dlg, 13, "", t.font_body_bold, hinst, t.sx(28), t.sx(186), t.sx(504), t.sx(34));
    HWND btn_cancel = create_flat_btn(dlg, IDCANCEL, "点错了，不作废", BtnVariant::Secondary, hinst, t.sx(28), t.sx(234), t.sx(180), t.sx(44));
    create_flat_btn(dlg, IDOK, "确认作废这笔", BtnVariant::Danger, hinst, t.sx(224), t.sx(234), t.sx(180), t.sx(44));
    std::string key = new_guid_n();
    st.on_cmd = [&](HWND, int id) {
        if (id == IDCANCEL) { st.done = true; return; }
        if (id == IDOK) {
            try {
                service.void_document(doc.id, get_window_text_utf8(ed_r), key);
                st.accepted = true; st.done = true;
            } catch (const std::exception& ex) { set_window_text_utf8(lbl_err, ex.what()); }
        }
    };
    return run_modal_loop(owner, dlg, st, btn_cancel);
}

bool void_recent(HWND owner, StockService& service) {
    auto today = local_today();
    auto [start, end] = Rules::dates(DatePreset::Last30Days, today);
    QueryFilter f; f.start = start; f.end = end; f.status = StatusFilter::Valid; f.inventory = false;
    auto docs = service.query_page(f, 0, 100).items;
    if (docs.empty()) { show_info(owner, "最近 30 天没有可以作废的进货或出货单。"); return false; }

    auto& t = app_theme();
    ModalState st;
    HWND dlg = create_modal(owner, "作废单据", 600, 320, false, &st);
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    create_label(dlg, 10, "选要作废的那一单", t.font_body_bold, hinst, t.sx(28), t.sx(28), t.sx(544), t.sx(24));
    HWND cb = create_combo(dlg, 101, hinst, t.sx(28), t.sx(56), t.sx(544), t.sx(260));
    for (const auto& d : docs) {
        std::string txt = format_doc_time_label(d.occurred_at, today) + " " +
                          DocumentDisplay::list_tag_text(d.kind, d.channel, d.status) + " · " +
                          DocumentDisplay::format_category_summary(d.lines);
        SendMessageW(cb, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(utf8_to_wide(txt).c_str()));
    }
    SendMessageW(cb, CB_SETCURSEL, 0, 0);
    create_label(dlg, 11, "为什么作废", t.font_body_bold, hinst, t.sx(28), t.sx(108), t.sx(544), t.sx(24));
    HWND ed_r = create_edit(dlg, 102, "记错了", hinst, "", false, false, t.sx(28), t.sx(134), t.sx(544), t.sx(38));
    HWND lbl_err = create_label(dlg, 12, "", t.font_body_bold, hinst, t.sx(28), t.sx(182), t.sx(544), t.sx(34));
    HWND btn_cancel = create_flat_btn(dlg, IDCANCEL, "点错了，不作废", BtnVariant::Secondary, hinst, t.sx(28), t.sx(234), t.sx(180), t.sx(44));
    create_flat_btn(dlg, IDOK, "确认作废这笔", BtnVariant::Danger, hinst, t.sx(224), t.sx(234), t.sx(180), t.sx(44));
    std::string key = new_guid_n();
    st.on_cmd = [&](HWND, int id) {
        if (id == IDCANCEL) { st.done = true; return; }
        if (id == IDOK) {
            int sel = static_cast<int>(SendMessageW(cb, CB_GETCURSEL, 0, 0));
            if (sel < 0 || static_cast<size_t>(sel) >= docs.size()) return;
            try {
                service.void_document(docs[static_cast<size_t>(sel)].id, get_window_text_utf8(ed_r), key);
                st.accepted = true; st.done = true;
            } catch (const std::exception& ex) { set_window_text_utf8(lbl_err, ex.what()); }
        }
    };
    return run_modal_loop(owner, dlg, st, btn_cancel);
}

} // namespace lsm::ui::Dialogs
