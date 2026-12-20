#include "ui/wholesale_ui.h"
#include "core/formatter.h"
#include "platform/settings_store.h"
#include "ui/controls.h"
#include "ui/dialogs.h"
#include "ui/theme.h"

#include <algorithm>

namespace lsm::ui {

namespace WholesaleDialog {

std::optional<WholesalePartner> edit_partner_dialog(HWND owner, StockService& service,
                                                    const WholesalePartner* existing,
                                                    const std::string& initial_township) {
    auto& t = app_theme();
    std::optional<WholesalePartner> result;
    bool done = false;
    std::string err_msg;

    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = [](HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
            if (msg == WM_NCCREATE) {
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
                return TRUE;
            }
            auto* fn = reinterpret_cast<std::function<LRESULT(HWND, UINT, WPARAM, LPARAM)>*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            return fn ? (*fn)(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
        };
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"LsmPartnerEdit";
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        reg = true;
    }

    HINSTANCE hinst = GetModuleHandleW(nullptr);
    int h = existing ? 440 : 400;
    HWND ed_t = nullptr, ed_s = nullptr, ed_c = nullptr, ed_n = nullptr, chk_act = nullptr, lbl_err = nullptr;
    std::function<LRESULT(HWND, UINT, WPARAM, LPARAM)> handler = [&](HWND hwnd, UINT msg, WPARAM wp, LPARAM) -> LRESULT {
        if (msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLORBTN) {
            SetBkMode(reinterpret_cast<HDC>(wp), TRANSPARENT);
            SetTextColor(reinterpret_cast<HDC>(wp), Colors::Ink);
            return reinterpret_cast<LRESULT>(t.br_surface);
        }
        if (msg == WM_ERASEBKGND) return 1;
        if (msg == WM_PAINT) {
            PAINTSTRUCT ps; DoubleBuffer db(hwnd, ps);
            FillRect(db.hdc, &db.rc, t.br_page);
            RECT card{t.sx(12), t.sx(12), db.rc.right - t.sx(12), db.rc.bottom - t.sx(12)};
            fill_round_rect(db.hdc, card, t.sx(10), Colors::Surface, Colors::Line, 1);
            return 0;
        }
        if (msg == WM_COMMAND) {
            int id = LOWORD(wp);
            if (id == IDCANCEL) { done = true; return 0; }
            if (id == IDOK) {
                try {
                    if (!existing) {
                        int64_t nid = service.create_partner(get_window_text_utf8(ed_t), get_window_text_utf8(ed_s),
                            get_window_text_utf8(ed_c), get_window_text_utf8(ed_n));
                        result = service.get_partner(nid);
                    } else {
                        bool act = SendMessageW(chk_act, BM_GETCHECK, 0, 0) == BST_CHECKED;
                        service.update_partner(existing->id, get_window_text_utf8(ed_t), get_window_text_utf8(ed_s),
                            get_window_text_utf8(ed_c), get_window_text_utf8(ed_n), act);
                        result = service.get_partner(existing->id);
                    }
                    done = true;
                } catch (const std::exception& ex) { set_window_text_utf8(lbl_err, ex.what()); }
                return 0;
            }
        }
        if (msg == WM_CLOSE) { done = true; return 0; }
        return DefWindowProcW(hwnd, msg, wp, 0);
    };

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    RECT wr{0, 0, t.sx(520), t.sx(h)};
    AdjustWindowRectEx(&wr, style, FALSE, 0);
    HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"LsmPartnerEdit",
        utf8_to_wide(existing ? "编辑乡镇门店" : "新建乡镇门店").c_str(),
        style, CW_USEDEFAULT, CW_USEDEFAULT, wr.right - wr.left, wr.bottom - wr.top, owner, nullptr, hinst, &handler);
    create_label(dlg, 10, existing ? "修改档案只影响以后的新批发单，历史单据会保留当时记录。" : "只需填所属乡镇（如“王集镇”），门店名/电话选填。",
        t.font_small, hinst, t.sx(28), t.sx(22), t.sx(464), t.sx(32));
    create_label(dlg, 11, "所属乡镇（必填）", t.font_body_bold, hinst, t.sx(28), t.sx(60), t.sx(464), t.sx(22));
    ed_t = create_edit(dlg, 101, existing ? existing->township : initial_township, hinst, "", false, false, t.sx(28), t.sx(84), t.sx(464), t.sx(34));
    create_label(dlg, 12, "门店 / 老板称呼（选填）", t.font_body_bold, hinst, t.sx(28), t.sx(126), t.sx(464), t.sx(22));
    ed_s = create_edit(dlg, 102, existing ? existing->store_name : "", hinst, "", false, false, t.sx(28), t.sx(150), t.sx(464), t.sx(34));
    create_label(dlg, 13, "联系电话（选填）", t.font_body_bold, hinst, t.sx(28), t.sx(192), t.sx(464), t.sx(22));
    ed_c = create_edit(dlg, 103, existing ? existing->contact : "", hinst, "", false, false, t.sx(28), t.sx(216), t.sx(464), t.sx(34));
    create_label(dlg, 14, "备注 / 送货路线（选填）", t.font_body_bold, hinst, t.sx(28), t.sx(258), t.sx(464), t.sx(22));
    ed_n = create_edit(dlg, 104, existing ? existing->note : "", hinst, "", false, false, t.sx(28), t.sx(282), t.sx(464), t.sx(34));
    int by = 326;
    if (existing) {
        chk_act = create_checkbox(dlg, 105, "在用（取消勾选代表停用，不删历史单据）", existing->active, hinst, t.sx(28), t.sx(by), t.sx(464), t.sx(26));
        by += 34;
    }
    lbl_err = create_label(dlg, 15, "", t.font_body_bold, hinst, t.sx(28), t.sx(by), t.sx(464), t.sx(22));
    create_flat_btn(dlg, IDOK, existing ? "保存修改" : "保存并选用", BtnVariant::Primary, hinst, t.sx(28), t.sx(by + 26), t.sx(160), t.sx(42));
    create_flat_btn(dlg, IDCANCEL, "取消", BtnVariant::Secondary, hinst, t.sx(200), t.sx(by + 26), t.sx(110), t.sx(42));

    center_window_on(dlg, owner);
    if (owner) EnableWindow(owner, FALSE);
    ShowWindow(dlg, SW_SHOW);
    SetFocus(ed_t);
    SendMessageW(ed_t, EM_SETSEL, 0, -1);
    MSG msg{};
    while (!done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) break;
        if (IsDialogMessageW(dlg, &msg)) continue;
        TranslateMessage(&msg); DispatchMessageW(&msg);
    }
    if (owner) { EnableWindow(owner, TRUE); SetForegroundWindow(owner); }
    DestroyWindow(dlg);
    return result;
}

std::optional<WholesalePartner> quick_create_partner(HWND owner, StockService& service, const std::string& initial_township) {
    return edit_partner_dialog(owner, service, nullptr, initial_township);
}

bool manage_partners(HWND owner, StockService& service) {
    auto& t = app_theme();
    bool changed = false;
    bool done = false;
    std::vector<WholesalePartner> items;
    VirtualGridState gst;
    gst.columns = {
        {"乡镇 / 门店", 2, true, DT_LEFT},
        {"电话", 1, true, DT_LEFT},
        {"上次拿货", 110, false, DT_CENTER},
        {"状态", 80, false, DT_CENTER},
        {"备注", 2, true, DT_LEFT}
    };
    gst.row_height = 46;

    HWND ed_search = nullptr, chk_inc = nullptr, grid = nullptr, lbl_status = nullptr;
    HWND btn_new = nullptr, btn_edit = nullptr, btn_toggle = nullptr, btn_close = nullptr;

    auto reload = [&]() {
        bool inc = SendMessageW(chk_inc, BM_GETCHECK, 0, 0) == BST_CHECKED;
        items = service.list_partners(get_window_text_utf8(ed_search), inc);
        gst.row_count = static_cast<int>(items.size());
        vgrid_refresh(grid);
        set_window_text_utf8(lbl_status, "共 " + std::to_string(items.size()) + " 家乡镇门店");
    };

    gst.draw_cell = [&](HDC hdc, int r, int c, const RECT& cell, bool, bool) {
        if (r < 0 || static_cast<size_t>(r) >= items.size()) return;
        const auto& p = items[static_cast<size_t>(r)];
        RECT pad{cell.left + t.sx(8), cell.top, cell.right - t.sx(8), cell.bottom};
        if (c == 0) draw_text_utf8(hdc, p.display(), pad, Colors::Ink, t.font_body_bold);
        else if (c == 1) draw_text_utf8(hdc, p.contact.empty() ? "—" : p.contact, pad, Colors::Muted, t.font_body);
        else if (c == 2) draw_text_utf8(hdc, p.last_used.empty() ? "未拿货" : p.last_used, pad, Colors::Muted, t.font_body, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        else if (c == 3) draw_text_utf8(hdc, p.active ? "在用" : "已停用", pad, p.active ? Colors::SuccessInk : Colors::Muted, t.font_body_bold, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        else if (c == 4) draw_text_utf8(hdc, p.note.empty() ? "—" : p.note, pad, Colors::Muted, t.font_body);
    };

    std::function<LRESULT(HWND, UINT, WPARAM, LPARAM)> handler = [&](HWND hwnd, UINT msg, WPARAM wp, LPARAM) -> LRESULT {
        if (msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLORBTN) {
            SetBkMode(reinterpret_cast<HDC>(wp), TRANSPARENT);
            SetTextColor(reinterpret_cast<HDC>(wp), Colors::Ink);
            return reinterpret_cast<LRESULT>(t.br_surface);
        }
        if (msg == WM_ERASEBKGND) return 1;
        if (msg == WM_PAINT) {
            PAINTSTRUCT ps; DoubleBuffer db(hwnd, ps);
            FillRect(db.hdc, &db.rc, t.br_page);
            RECT card{t.sx(12), t.sx(12), db.rc.right - t.sx(12), db.rc.bottom - t.sx(12)};
            fill_round_rect(db.hdc, card, t.sx(10), Colors::Surface, Colors::Line, 1);
            return 0;
        }
        if (msg == WM_SIZE) {
            RECT r{}; GetClientRect(hwnd, &r);
            int cw = r.right, ch = r.bottom;
            MoveWindow(btn_new, cw - t.sx(148), t.sx(24), t.sx(120), t.sx(38), TRUE);
            MoveWindow(chk_inc, cw - t.sx(276), t.sx(30), t.sx(120), t.sx(26), TRUE);
            MoveWindow(ed_search, t.sx(26), t.sx(24), cw - t.sx(312), t.sx(38), TRUE);
            MoveWindow(grid, t.sx(26), t.sx(74), cw - t.sx(52), ch - t.sx(150), TRUE);
            MoveWindow(btn_edit, t.sx(26), ch - t.sx(64), t.sx(120), t.sx(42), TRUE);
            MoveWindow(btn_toggle, t.sx(156), ch - t.sx(64), t.sx(130), t.sx(42), TRUE);
            MoveWindow(lbl_status, t.sx(300), ch - t.sx(54), cw - t.sx(440), t.sx(26), TRUE);
            MoveWindow(btn_close, cw - t.sx(136), ch - t.sx(64), t.sx(110), t.sx(42), TRUE);
            return 0;
        }
        if (msg == WM_COMMAND) {
            int id = LOWORD(wp), code = HIWORD(wp);
            if (id == IDCANCEL) { done = true; return 0; }
            if ((id == 101 && code == EN_CHANGE) || id == 102) { reload(); return 0; }
            if (id == 201) {
                if (quick_create_partner(hwnd, service)) { changed = true; reload(); }
                return 0;
            }
            if (id == 202 && gst.selected_row >= 0 && static_cast<size_t>(gst.selected_row) < items.size()) {
                if (edit_partner_dialog(hwnd, service, &items[static_cast<size_t>(gst.selected_row)])) { changed = true; reload(); }
                return 0;
            }
            if (id == 203 && gst.selected_row >= 0 && static_cast<size_t>(gst.selected_row) < items.size()) {
                const auto& p = items[static_cast<size_t>(gst.selected_row)];
                try {
                    service.update_partner(p.id, p.township, p.store_name, p.contact, p.note, !p.active);
                    changed = true; reload();
                } catch (const std::exception& ex) { show_warn(hwnd, ex.what()); }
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
            if (msg == WM_NCCREATE) {
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
                return TRUE;
            }
            auto* fn = reinterpret_cast<std::function<LRESULT(HWND, UINT, WPARAM, LPARAM)>*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            return fn ? (*fn)(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
        };
        wc.hInstance = hinst; wc.lpszClassName = L"LsmPartnerMgr"; wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc); reg = true;
    }
    DWORD style = WS_OVERLAPPEDWINDOW;
    HWND dlg = CreateWindowExW(0, L"LsmPartnerMgr", L"乡镇批发门店管理", style,
        CW_USEDEFAULT, CW_USEDEFAULT, t.sx(820), t.sx(600), owner, nullptr, hinst, &handler);
    hide_minimize_button(dlg);
    ed_search = create_edit(dlg, 101, "", hinst, "搜乡镇、门店名或电话");
    chk_inc = create_checkbox(dlg, 102, "显示已停用", false, hinst);
    btn_new = create_flat_btn(dlg, 201, "新建门店", BtnVariant::Primary, hinst);
    grid = create_virtual_grid(dlg, 300, &gst, hinst);
    btn_edit = create_flat_btn(dlg, 202, "编辑选中", BtnVariant::Secondary, hinst);
    btn_toggle = create_flat_btn(dlg, 203, "停用 / 启用", BtnVariant::Secondary, hinst);
    lbl_status = create_label(dlg, 301, "", t.font_body_bold, hinst);
    btn_close = create_flat_btn(dlg, IDCANCEL, "关闭", BtnVariant::Secondary, hinst);
    gst.on_cell_dblclick = [&](int r, int) {
        if (r >= 0 && static_cast<size_t>(r) < items.size()) {
            if (edit_partner_dialog(dlg, service, &items[static_cast<size_t>(r)])) { changed = true; reload(); }
        }
    };

    RECT cr{}; GetClientRect(dlg, &cr);
    SendMessageW(dlg, WM_SIZE, 0, MAKELPARAM(cr.right, cr.bottom));
    reload();
    center_window_on(dlg, owner);
    if (owner) EnableWindow(owner, FALSE);
    ShowWindow(dlg, SW_SHOW);
    MSG msg{};
    while (!done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) break;
        if (IsDialogMessageW(dlg, &msg)) continue;
        TranslateMessage(&msg); DispatchMessageW(&msg);
    }
    if (owner) { EnableWindow(owner, TRUE); SetForegroundWindow(owner); }
    DestroyWindow(dlg);
    return changed;
}

} // namespace WholesaleDialog

// ---------- WholesaleOrderWindow ----------

struct OrderLine {
    Product product;
    int64_t qty = 1;
};

struct WholesaleOrderWindow::Impl {
    WholesaleOrderWindow* self = nullptr;
    HWND cb_partner = nullptr, btn_add_partner = nullptr, ed_reason = nullptr;
    HWND ed_search = nullptr, btn_add_init = nullptr, cat_grid = nullptr, line_grid = nullptr;
    HWND lbl_summary = nullptr, btn_commit = nullptr, btn_close = nullptr;
    std::vector<WholesalePartner> partners;
    std::vector<Product> catalog;
    std::vector<OrderLine> lines;
    VirtualGridState cat_state, line_state;

    void reload_partners(int64_t select_id = -1) {
        partners = self->service_.list_partners("", false);
        SendMessageW(cb_partner, CB_RESETCONTENT, 0, 0);
        SendMessageW(cb_partner, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"不记具体乡镇（散批）"));
        int sel_idx = 0;
        for (size_t i = 0; i < partners.size(); ++i) {
            SendMessageW(cb_partner, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(utf8_to_wide(partners[i].display()).c_str()));
            if (partners[i].id == select_id) sel_idx = static_cast<int>(i + 1);
        }
        SendMessageW(cb_partner, CB_SETCURSEL, sel_idx, 0);
    }

    void reload_catalog() {
        catalog = self->service_.quick_products(get_window_text_utf8(ed_search), 200);
        cat_state.row_count = static_cast<int>(catalog.size());
        vgrid_refresh(cat_grid);
    }

    void update_summary() {
        int64_t v = 0, b = 0, c = 0, a = 0, tot = 0;
        for (const auto& l : lines) {
            tot += l.qty;
            if (l.product.type == ProductType::Vehicle) v += l.qty;
            else if (l.product.type == ProductType::Battery) b += l.qty;
            else if (l.product.type == ProductType::Charger) c += l.qty;
            else a += l.qty;
        }
        if (lines.empty()) set_window_text_utf8(lbl_summary, "先在左边点「加入 +」添加要批发的货品。");
        else set_window_text_utf8(lbl_summary, "本单共 " + std::to_string(lines.size()) + " 项：" +
            DocumentDisplay::format_township_category_summary(v, b, c, a, tot));
    }

    void add_product(const Product& p) {
        for (auto& l : lines) {
            if (l.product.id == p.id) {
                ++l.qty;
                vgrid_refresh(line_grid);
                update_summary();
                return;
            }
        }
        lines.push_back({self->service_.get_product(p.id), 1});
        line_state.row_count = static_cast<int>(lines.size());
        vgrid_refresh(line_grid);
        update_summary();
    }

    void submit() {
        if (lines.empty()) { show_warn(self->hwnd_, "请先从左边加入至少一种要批发的货品。"); return; }
        std::vector<std::pair<Product, int64_t>> transfers;
        std::vector<LineInput> inputs;
        std::string key = new_guid_n();
        for (const auto& l : lines) {
            if (l.qty <= 0) { show_warn(self->hwnd_, "数量必须大于 0。"); return; }
            Product cur = self->service_.get_product(l.product.id);
            if (!cur.allow_negative() && cur.total() < l.qty) {
                show_warn(self->hwnd_, "「" + cur.short_title() + "」库存不够（仓库+店面共 " + std::to_string(cur.total()) + "）。");
                return;
            }
            if (!cur.allow_negative() && cur.warehouse < l.qty) {
                transfers.emplace_back(cur, l.qty - cur.warehouse);
            }
            inputs.push_back({cur.id, l.qty});
        }
        if (!transfers.empty()) {
            if (!Dialogs::confirm(self->hwnd_, "仓库不够，从店面一起出？",
                "有 " + std::to_string(transfers.size()) + " 种货仓库数量不够，需要从店面自动调拨后再批发出货。",
                "好，自动调拨并出货", "先不出货")) return;
            for (const auto& [p, need] : transfers) {
                self->service_.transfer(p.id, need, false, key + "-tr-" + std::to_string(p.id));
            }
        }
        int sel_p = static_cast<int>(SendMessageW(cb_partner, CB_GETCURSEL, 0, 0));
        std::optional<int64_t> partner_id;
        if (sel_p > 0 && static_cast<size_t>(sel_p - 1) < partners.size()) partner_id = partners[static_cast<size_t>(sel_p - 1)].id;
        try {
            std::string doc_id = self->service_.commit(DocumentKind::Sale, "批发", inputs, key, {}, {}, partner_id, get_window_text_utf8(ed_reason));
            self->committed_ = true;
            DocumentRecord doc = self->service_.get_document(doc_id);
            std::string wechat = DocumentDisplay::format_wholesale_wechat_text(doc, [&](int64_t pid) {
                try { return self->service_.get_product(pid).alias; } catch (...) { return std::string{}; }
            });
            if (Dialogs::confirm(self->hwnd_, "批发单已记好！",
                "库存已自动扣减。要复制微信发货清单发给门店老板或仓库吗？", "复制微信清单", "不用了")) {
                copy_to_clipboard_utf8(self->hwnd_, wechat);
            }
            lines.clear();
            line_state.row_count = 0;
            set_window_text_utf8(ed_reason, "");
            vgrid_refresh(line_grid);
            reload_catalog();
            reload_partners(partner_id.value_or(-1));
            update_summary();
        } catch (const std::exception& ex) {
            show_warn(self->hwnd_, ex.what());
        }
    }
};

WholesaleOrderWindow::WholesaleOrderWindow(StockService& service, const Product* initial_product,
                                           std::function<void(bool)> on_closed)
    : service_(service),
      initial_product_(initial_product ? std::optional<Product>(*initial_product) : std::nullopt),
      on_closed_(std::move(on_closed)),
      impl_(std::make_unique<Impl>()) {
    impl_->self = this;
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = WholesaleOrderWindow::WndProc;
        wc.hInstance = hinst;
        wc.lpszClassName = L"LsmWholesaleWin";
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        reg = true;
    }
    auto& t = app_theme();
    hwnd_ = CreateWindowExW(0, L"LsmWholesaleWin", L"乡镇批发开单", WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, t.sx(1120), t.sx(700), nullptr, nullptr, hinst, this);
    center_window_on(hwnd_, nullptr);

    impl_->cb_partner = create_combo(hwnd_, 101, hinst);
    impl_->btn_add_partner = create_flat_btn(hwnd_, 201, "+ 新建门店", BtnVariant::Secondary, hinst);
    impl_->ed_reason = create_edit(hwnd_, 102, "", hinst, "备注 / 收据号（选填）");
    impl_->ed_search = create_edit(hwnd_, 103, "", hinst, "搜型号、俗名、颜色或编码");
    if (initial_product_.has_value()) {
        impl_->btn_add_init = create_flat_btn(hwnd_, 202, "一键加入：" + initial_product_->short_title(), BtnVariant::Primary, hinst);
    }

    bool allow_sort = UiSettings::load(service_.data_directory()).allow_column_sort;
    impl_->cat_state.columns = {
        {"类型", 60, false, DT_CENTER},
        {"货品（俗名 / 原厂）", 3, true, DT_LEFT},
        {"仓/店", 62, false, DT_RIGHT},
        {"加入", 74, false, DT_CENTER}
    };
    impl_->cat_state.row_height = 54;
    impl_->cat_state.allow_sort = allow_sort;
    impl_->cat_state.draw_cell = [this](HDC hdc, int r, int c, const RECT& cell, bool, bool) {
        if (r < 0 || static_cast<size_t>(r) >= impl_->catalog.size()) return;
        const auto& p = impl_->catalog[static_cast<size_t>(r)];
        auto& th = app_theme();
        RECT pad{cell.left + th.sx(6), cell.top, cell.right - th.sx(6), cell.bottom};
        if (c == 0) draw_text_utf8(hdc, p.type_text(), pad, Colors::Muted, th.font_body, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        else if (c == 1) {
            RECT r1{pad.left, pad.top + th.sx(6), pad.right, pad.top + th.sx(28)};
            RECT r2{pad.left, pad.top + th.sx(28), pad.right, pad.bottom - th.sx(4)};
            draw_text_utf8(hdc, p.short_title(), r1, Colors::Ink, th.font_body_bold);
            draw_text_utf8(hdc, p.factory_summary(), r2, Colors::Muted, th.font_small);
        } else if (c == 2) {
            draw_text_utf8(hdc, std::to_string(p.total()), pad, Colors::Ink, th.font_body_bold, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        } else if (c == 3) {
            RECT btn{cell.left + th.sx(6), cell.top + th.sx(10), cell.right - th.sx(6), cell.bottom - th.sx(10)};
            fill_round_rect(hdc, btn, th.sx(6), Colors::WholesaleBg, Colors::WholesaleBorder, 1);
            draw_text_utf8(hdc, "加入 +", btn, Colors::WholesaleInk, th.font_small, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
    };
    impl_->cat_state.on_cell_click = [this](int r, int c) {
        if (c == 3 && r >= 0 && static_cast<size_t>(r) < impl_->catalog.size()) impl_->add_product(impl_->catalog[static_cast<size_t>(r)]);
    };
    impl_->cat_state.on_cell_dblclick = [this](int r, int) {
        if (r >= 0 && static_cast<size_t>(r) < impl_->catalog.size()) impl_->add_product(impl_->catalog[static_cast<size_t>(r)]);
    };
    impl_->cat_grid = create_virtual_grid(hwnd_, 301, &impl_->cat_state, hinst);

    impl_->line_state.columns = {
        {"类型", 56, false, DT_CENTER},
        {"货品与库存提醒", 3, true, DT_LEFT},
        {"数量 (- / +)", 130, false, DT_CENTER},
        {"移除", 62, false, DT_CENTER}
    };
    impl_->line_state.row_height = 58;
    impl_->line_state.allow_sort = allow_sort;
    impl_->line_state.draw_cell = [this](HDC hdc, int r, int c, const RECT& cell, bool, bool) {
        if (r < 0 || static_cast<size_t>(r) >= impl_->lines.size()) return;
        const auto& l = impl_->lines[static_cast<size_t>(r)];
        auto& th = app_theme();
        RECT pad{cell.left + th.sx(6), cell.top, cell.right - th.sx(6), cell.bottom};
        if (c == 0) draw_text_utf8(hdc, l.product.type_text(), pad, Colors::Muted, th.font_body, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        else if (c == 1) {
            RECT r1{pad.left, pad.top + th.sx(6), pad.right, pad.top + th.sx(28)};
            RECT r2{pad.left, pad.top + th.sx(28), pad.right, pad.bottom - th.sx(4)};
            draw_text_utf8(hdc, l.product.short_title(), r1, Colors::Ink, th.font_body_bold);
            std::string sub = "仓 " + std::to_string(l.product.warehouse) + " / 店 " + std::to_string(l.product.store);
            COLORREF col = Colors::Muted;
            if (l.qty > l.product.warehouse) {
                if (l.product.allow_negative()) { sub += " · 配件将记负"; col = Colors::WarningInk; }
                else if (l.qty <= l.product.total()) { sub += " · 需从店面拿 " + std::to_string(l.qty - l.product.warehouse); col = Colors::WarningInk; }
                else { sub += " · 库存不够"; col = Colors::DangerInk; }
            }
            draw_text_utf8(hdc, sub, r2, col, th.font_small);
        } else if (c == 2) {
            int my = (cell.top + cell.bottom) / 2;
            int bh = th.sx(32), bw = th.sx(30);
            RECT bm{cell.left + th.sx(8), my - bh / 2, cell.left + th.sx(8) + bw, my + bh / 2};
            RECT bp{cell.right - th.sx(8) - bw, my - bh / 2, cell.right - th.sx(8), my + bh / 2};
            RECT mid{bm.right + th.sx(4), bm.top, bp.left - th.sx(4), bm.bottom};
            fill_round_rect(hdc, bm, th.sx(6), Colors::SubtleSurface, Colors::Line, 1);
            draw_text_utf8(hdc, "−", bm, Colors::Ink, th.font_body_bold, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            fill_round_rect(hdc, bp, th.sx(6), Colors::SubtleSurface, Colors::Line, 1);
            draw_text_utf8(hdc, "+", bp, Colors::Ink, th.font_body_bold, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            draw_text_utf8(hdc, std::to_string(l.qty), mid, Colors::Ink, th.font_num, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else if (c == 3) {
            RECT btn{cell.left + th.sx(8), cell.top + th.sx(13), cell.right - th.sx(8), cell.bottom - th.sx(13)};
            fill_round_rect(hdc, btn, th.sx(6), Colors::SoftDangerBg, Colors::SoftDangerBorder, 1);
            draw_text_utf8(hdc, "删", btn, Colors::DangerInk, th.font_small, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
    };
    impl_->line_state.on_cell_click = [this](int r, int c) {
        if (r < 0 || static_cast<size_t>(r) >= impl_->lines.size()) return;
        if (c == 3) {
            impl_->lines.erase(impl_->lines.begin() + r);
            impl_->line_state.row_count = static_cast<int>(impl_->lines.size());
            vgrid_refresh(impl_->line_grid);
            impl_->update_summary();
        } else if (c == 2) {
            RECT cr{}; vgrid_get_cell_rect(impl_->line_grid, r, c, cr);
            POINT pt{}; GetCursorPos(&pt); ScreenToClient(impl_->line_grid, &pt);
            int mid = (cr.left + cr.right) / 2;
            if (pt.x < mid) impl_->lines[static_cast<size_t>(r)].qty = std::max<int64_t>(1, impl_->lines[static_cast<size_t>(r)].qty - 1);
            else impl_->lines[static_cast<size_t>(r)].qty++;
            vgrid_refresh(impl_->line_grid);
            impl_->update_summary();
        }
    };
    impl_->line_grid = create_virtual_grid(hwnd_, 302, &impl_->line_state, hinst);

    impl_->lbl_summary = create_label(hwnd_, 303, "", t.font_body_bold, hinst);
    impl_->btn_commit = create_flat_btn(hwnd_, 203, "确认批发出货", BtnVariant::Primary, hinst);
    impl_->btn_close = create_flat_btn(hwnd_, IDCANCEL, "关闭", BtnVariant::Secondary, hinst);

    impl_->reload_partners();
    impl_->reload_catalog();
    impl_->update_summary();

    sort_listener_id_ = UiSettings::add_sort_listener([this](bool allow) {
        if (hwnd_ && IsWindow(hwnd_)) {
            impl_->cat_state.allow_sort = allow;
            impl_->line_state.allow_sort = allow;
            InvalidateRect(impl_->cat_grid, nullptr, FALSE);
            InvalidateRect(impl_->line_grid, nullptr, FALSE);
        }
    });

    RECT cr{}; GetClientRect(hwnd_, &cr);
    SendMessageW(hwnd_, WM_SIZE, 0, MAKELPARAM(cr.right, cr.bottom));
}

WholesaleOrderWindow::~WholesaleOrderWindow() {
    if (sort_listener_id_) UiSettings::remove_sort_listener(sort_listener_id_);
}

void WholesaleOrderWindow::show_and_activate() {
    if (!hwnd_) return;
    if (IsIconic(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
    else ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
}

void WholesaleOrderWindow::close() {
    if (hwnd_ && IsWindow(hwnd_)) DestroyWindow(hwnd_);
}

LRESULT CALLBACK WholesaleOrderWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<WholesaleOrderWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_NCCREATE:
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
            return TRUE;
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN: {
            SetBkMode(reinterpret_cast<HDC>(wp), TRANSPARENT);
            SetTextColor(reinterpret_cast<HDC>(wp), Colors::Ink);
            return reinterpret_cast<LRESULT>(app_theme().br_surface);
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps; DoubleBuffer db(hwnd, ps);
            auto& t = app_theme();
            FillRect(db.hdc, &db.rc, t.br_page);
            int cw = db.rc.right, ch = db.rc.bottom;
            RECT top{t.sx(12), t.sx(12), cw - t.sx(12), t.sx(74)};
            fill_round_rect(db.hdc, top, t.sx(10), Colors::Surface, Colors::Line, 1);
            RECT bot{t.sx(12), ch - t.sx(72), cw - t.sx(12), ch - t.sx(12)};
            fill_round_rect(db.hdc, bot, t.sx(10), Colors::Surface, Colors::Line, 1);
            int mid = cw * 44 / 100;
            RECT left{t.sx(12), t.sx(84), mid - t.sx(6), ch - t.sx(82)};
            RECT right{mid + t.sx(6), t.sx(84), cw - t.sx(12), ch - t.sx(82)};
            fill_round_rect(db.hdc, left, t.sx(10), Colors::Surface, Colors::Line, 1);
            fill_round_rect(db.hdc, right, t.sx(10), Colors::Surface, Colors::Line, 1);
            draw_text_utf8(db.hdc, "批发给：", {t.sx(24), t.sx(24), t.sx(96), t.sx(62)}, Colors::Ink, t.font_body_bold);
            draw_text_utf8(db.hdc, "本次批发清单", {mid + t.sx(20), t.sx(94), cw - t.sx(24), t.sx(122)}, Colors::WholesaleInk, t.font_ui_bold);
            return 0;
        }
        case WM_SIZE: {
            if (!self || !self->impl_) return 0;
            auto& t = app_theme();
            int cw = LOWORD(lp), ch = HIWORD(lp);
            int mid = cw * 44 / 100;
            MoveWindow(self->impl_->cb_partner, t.sx(98), t.sx(24), t.sx(300), t.sx(280), TRUE);
            MoveWindow(self->impl_->btn_add_partner, t.sx(408), t.sx(24), t.sx(120), t.sx(38), TRUE);
            MoveWindow(self->impl_->ed_reason, t.sx(540), t.sx(24), cw - t.sx(564), t.sx(38), TRUE);
            int ly = t.sx(96);
            MoveWindow(self->impl_->ed_search, t.sx(24), ly, mid - t.sx(42), t.sx(36), TRUE);
            ly += t.sx(44);
            if (self->impl_->btn_add_init) {
                MoveWindow(self->impl_->btn_add_init, t.sx(24), ly, mid - t.sx(42), t.sx(38), TRUE);
                ly += t.sx(46);
            }
            MoveWindow(self->impl_->cat_grid, t.sx(24), ly, mid - t.sx(42), ch - t.sx(94) - ly, TRUE);
            MoveWindow(self->impl_->line_grid, mid + t.sx(18), t.sx(128), cw - mid - t.sx(42), ch - t.sx(222), TRUE);
            MoveWindow(self->impl_->lbl_summary, t.sx(26), ch - t.sx(54), cw - t.sx(330), t.sx(28), TRUE);
            MoveWindow(self->impl_->btn_commit, cw - t.sx(286), ch - t.sx(62), t.sx(154), t.sx(42), TRUE);
            MoveWindow(self->impl_->btn_close, cw - t.sx(122), ch - t.sx(62), t.sx(96), t.sx(42), TRUE);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_COMMAND: {
            if (!self || !self->impl_) return 0;
            int id = LOWORD(wp), code = HIWORD(wp);
            if (id == IDCANCEL) { DestroyWindow(hwnd); return 0; }
            if (id == 103 && code == EN_CHANGE) { self->impl_->reload_catalog(); return 0; }
            if (id == 201) {
                if (auto np = WholesaleDialog::quick_create_partner(hwnd, self->service_)) {
                    self->impl_->reload_partners(np->id);
                }
                return 0;
            }
            if (id == 202 && self->initial_product_.has_value()) {
                self->impl_->add_product(*self->initial_product_);
                return 0;
            }
            if (id == 203) { self->impl_->submit(); return 0; }
            return 0;
        }
        case WM_DESTROY: {
            if (self) {
                self->hwnd_ = nullptr;
                auto cb = std::move(self->on_closed_);
                bool c = self->committed_;
                if (cb) cb(c);
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace lsm::ui
