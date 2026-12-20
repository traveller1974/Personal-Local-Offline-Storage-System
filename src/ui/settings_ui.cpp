#include "ui/settings_ui.h"
#include "core/data_paths.h"
#include "core/excel_exporter.h"
#include "core/recognition_core.h"
#include "platform/image_prep.h"
#include "platform/settings_store.h"
#include "ui/controls.h"
#include "ui/dialogs.h"
#include "ui/theme.h"
#include "ui/wholesale_ui.h"

#include <atomic>
#include <thread>

namespace lsm::ui {

namespace {
constexpr UINT WM_APP_EXPORT_DONE = WM_APP + 301;
struct ExportDoneMsg { bool ok = false; bool cancelled = false; std::string msg; };

void show_memory_dialog(HWND owner, StockService& service) {
    auto& t = app_theme();
    bool done = false;
    auto entries = service.correction_memory();
    VirtualGridState gst;
    gst.columns = {{"核对记录", 4, true, DT_LEFT}, {"状态", 70, false, DT_CENTER}};
    gst.row_height = 46;
    gst.row_count = static_cast<int>(entries.size());
    gst.draw_cell = [&](HDC hdc, int r, int c, const RECT& cell, bool, bool) {
        if (r < 0 || static_cast<size_t>(r) >= entries.size()) return;
        const auto& e = entries[static_cast<size_t>(r)];
        RECT pad{cell.left + t.sx(8), cell.top, cell.right - t.sx(8), cell.bottom};
        if (c == 0) draw_text_utf8(hdc, e.display(), pad, Colors::Ink, t.font_small, DT_LEFT | DT_VCENTER | DT_WORDBREAK);
        else draw_text_utf8(hdc, e.enabled ? "启用" : "停用", pad, e.enabled ? Colors::SuccessInk : Colors::Muted, t.font_body_bold, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    };
    HWND grid = nullptr, btn_tog = nullptr, btn_close = nullptr;
    std::function<LRESULT(HWND, UINT, WPARAM, LPARAM)> handler = [&](HWND hwnd, UINT msg, WPARAM wp, LPARAM) -> LRESULT {
        if (msg == WM_ERASEBKGND) return 1;
        if (msg == WM_PAINT) {
            PAINTSTRUCT ps; DoubleBuffer db(hwnd, ps);
            FillRect(db.hdc, &db.rc, t.br_page);
            fill_round_rect(db.hdc, {t.sx(12), t.sx(12), db.rc.right - t.sx(12), db.rc.bottom - t.sx(12)}, t.sx(10), Colors::Surface, Colors::Line, 1);
            return 0;
        }
        if (msg == WM_SIZE) {
            RECT r{}; GetClientRect(hwnd, &r);
            MoveWindow(grid, t.sx(24), t.sx(24), r.right - t.sx(48), r.bottom - t.sx(100), TRUE);
            MoveWindow(btn_tog, t.sx(24), r.bottom - t.sx(62), t.sx(140), t.sx(42), TRUE);
            MoveWindow(btn_close, r.right - t.sx(134), r.bottom - t.sx(62), t.sx(110), t.sx(42), TRUE);
            return 0;
        }
        if (msg == WM_COMMAND) {
            if (LOWORD(wp) == IDCANCEL) { done = true; return 0; }
            if (LOWORD(wp) == 201 && gst.selected_row >= 0 && static_cast<size_t>(gst.selected_row) < entries.size()) {
                auto& e = entries[static_cast<size_t>(gst.selected_row)];
                e.enabled = !e.enabled;
                service.set_correction_enabled(e.document_id, e.row_id, e.enabled);
                InvalidateRect(grid, nullptr, FALSE);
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
        wc.hInstance = hinst; wc.lpszClassName = L"LsmMemoryDlg"; wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc); reg = true;
    }
    HWND dlg = CreateWindowExW(0, L"LsmMemoryDlg", L"记住的核对记录", WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, t.sx(740), t.sx(520), owner, nullptr, hinst, &handler);
    hide_minimize_button(dlg);
    grid = create_virtual_grid(dlg, 100, &gst, hinst);
    btn_tog = create_flat_btn(dlg, 201, "启用 / 停用", BtnVariant::Primary, hinst);
    btn_close = create_flat_btn(dlg, IDCANCEL, "关闭", BtnVariant::Secondary, hinst);
    RECT cr{}; GetClientRect(dlg, &cr);
    SendMessageW(dlg, WM_SIZE, 0, MAKELPARAM(cr.right, cr.bottom));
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
} // namespace

struct SettingsWindow::Impl {
    SettingsWindow* self = nullptr;
    HWND lbl_status = nullptr, btn_close = nullptr;
    HWND btn_sort_off = nullptr, btn_sort_on = nullptr;
    HWND btn_partners = nullptr;
    HWND btn_seed = nullptr, btn_clear_sample = nullptr;
    HWND btn_exp_inv = nullptr, btn_exp_doc = nullptr, btn_exp_cancel = nullptr;
    HWND btn_backup = nullptr, btn_restore = nullptr, btn_diag = nullptr;
    HWND btn_preconfig = nullptr, cb_provider = nullptr, ed_qkey = nullptr, ed_dkey = nullptr;
    HWND ed_ep = nullptr, ed_ws = nullptr, chk_sup = nullptr, chk_learn = nullptr;
    HWND btn_save_rec = nullptr, btn_clear_cache = nullptr, btn_mem_view = nullptr, btn_mem_rebuild = nullptr, btn_mem_export = nullptr;
    std::atomic<bool> export_cancel{false};
    bool exporting = false;

    void set_status(const std::string& s) {
        if (lbl_status) set_window_text_utf8(lbl_status, s);
    }

    void refresh_rec_fields() {
        auto rs = RecognitionSettings::load(self->service_.data_directory());
        SendMessageW(cb_provider, CB_SETCURSEL, rs.default_provider == "DeepSeek" ? 1 : 0, 0);
        set_window_text_utf8(ed_qkey, rs.qwen_key);
        set_window_text_utf8(ed_dkey, rs.deepseek_key);
        set_window_text_utf8(ed_ep, rs.qwen_endpoint);
        set_window_text_utf8(ed_ws, rs.workspace);
        SendMessageW(chk_sup, BM_SETCHECK, rs.supplement_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
        SendMessageW(chk_learn, BM_SETCHECK, self->service_.learning_enabled() ? BST_CHECKED : BST_UNCHECKED, 0);
    }

    void start_export(bool inventory) {
        if (exporting) return;
        auto path = save_file_dialog(self->hwnd_, L"Excel 表格 (*.xlsx)\0*.xlsx\0",
            inventory ? L"库存.xlsx" : L"单据.xlsx", L"xlsx", L"导出 Excel");
        if (path.empty()) return;
        exporting = true;
        export_cancel.store(false);
        EnableWindow(btn_exp_inv, FALSE);
        EnableWindow(btn_exp_doc, FALSE);
        EnableWindow(btn_exp_cancel, TRUE);
        set_status("正在导出 Excel 表格，请稍候…");
        HWND target = self->hwnd_;
        std::thread([this, inventory, path, target]() {
            auto* m = new ExportDoneMsg();
            try {
                if (inventory) {
                    ExcelExporter::export_inventory(self->service_, std::nullopt, "", path, {}, &export_cancel);
                } else {
                    auto [st, en] = Rules::dates(DatePreset::Last3Months, local_today());
                    QueryFilter f; f.start = st; f.end = en; f.status = StatusFilter::All;
                    ExcelExporter::export_ledger(self->service_, f, path, {}, &export_cancel);
                }
                m->ok = true;
                m->msg = "导出完成：" + wide_to_utf8(path);
            } catch (const OperationCancelledException&) {
                m->cancelled = true;
                m->msg = "已取消导出。";
            } catch (const std::exception& ex) {
                m->msg = std::string("导出失败：") + ex.what();
            }
            if (IsWindow(target)) PostMessageW(target, WM_APP_EXPORT_DONE, 0, reinterpret_cast<LPARAM>(m));
            else delete m;
        }).detach();
    }
};

SettingsWindow::SettingsWindow(StockService& service, std::function<void(bool)> on_closed)
    : service_(service), on_closed_(std::move(on_closed)), impl_(std::make_unique<Impl>()) {
    impl_->self = this;
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = SettingsWindow::WndProc;
        wc.hInstance = hinst;
        wc.lpszClassName = L"LsmSettingsWin";
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        reg = true;
    }
    auto& t = app_theme();
    hwnd_ = CreateWindowExW(0, L"LsmSettingsWin", L"更多设置（平时不用动）", WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, t.sx(780), t.sx(720), nullptr, nullptr, hinst, this);
    center_window_on(hwnd_, nullptr);

    auto ui = UiSettings::load(service_.data_directory());
    int y = 26;
    // Card 1: Interface
    create_label(hwnd_, 10, "界面与操作习惯", t.font_ui_bold, hinst, t.sx(28), t.sx(y), t.sx(300), t.sx(24));
    impl_->btn_sort_off = create_flat_btn(hwnd_, 201, "不允许点表头排序（推荐）", ui.allow_column_sort ? BtnVariant::Choice : BtnVariant::ChoiceActive, hinst, t.sx(28), t.sx(y + 28), t.sx(240), t.sx(38));
    impl_->btn_sort_on = create_flat_btn(hwnd_, 202, "允许点表头排序", ui.allow_column_sort ? BtnVariant::ChoiceActive : BtnVariant::Choice, hinst, t.sx(280), t.sx(y + 28), t.sx(190), t.sx(38));
    y += 88;

    // Card 2: Wholesale
    create_label(hwnd_, 11, "乡镇批发门店", t.font_ui_bold, hinst, t.sx(28), t.sx(y), t.sx(300), t.sx(24));
    impl_->btn_partners = create_flat_btn(hwnd_, 203, "管理乡镇门店档案", BtnVariant::Primary, hinst, t.sx(28), t.sx(y + 28), t.sx(200), t.sx(38));
    y += 88;

    // Card 3: Practice
    create_label(hwnd_, 12, "练手和陪练（第一次用看这里）", t.font_ui_bold, hinst, t.sx(28), t.sx(y), t.sx(400), t.sx(24));
    impl_->btn_seed = create_flat_btn(hwnd_, 204, "放入示例数据练手", BtnVariant::Primary, hinst, t.sx(28), t.sx(y + 28), t.sx(200), t.sx(38));
    impl_->btn_clear_sample = create_flat_btn(hwnd_, 205, "清空示例数据", BtnVariant::SoftDanger, hinst, t.sx(240), t.sx(y + 28), t.sx(160), t.sx(38));
    y += 88;

    // Card 4: Export & Backup
    create_label(hwnd_, 13, "导出和备份（每天自动备份，留最近 14 份）", t.font_ui_bold, hinst, t.sx(28), t.sx(y), t.sx(500), t.sx(24));
    impl_->btn_exp_inv = create_flat_btn(hwnd_, 206, "导出库存表格", BtnVariant::Secondary, hinst, t.sx(28), t.sx(y + 28), t.sx(150), t.sx(38));
    impl_->btn_exp_doc = create_flat_btn(hwnd_, 207, "导出近3月单据", BtnVariant::Secondary, hinst, t.sx(188), t.sx(y + 28), t.sx(160), t.sx(38));
    impl_->btn_exp_cancel = create_flat_btn(hwnd_, 208, "取消导出", BtnVariant::SoftDanger, hinst, t.sx(358), t.sx(y + 28), t.sx(110), t.sx(38));
    EnableWindow(impl_->btn_exp_cancel, FALSE);
    impl_->btn_backup = create_flat_btn(hwnd_, 209, "保存一份备份", BtnVariant::Secondary, hinst, t.sx(28), t.sx(y + 74), t.sx(150), t.sx(38));
    impl_->btn_restore = create_flat_btn(hwnd_, 210, "从备份恢复", BtnVariant::SoftDanger, hinst, t.sx(188), t.sx(y + 74), t.sx(140), t.sx(38));
    impl_->btn_diag = create_flat_btn(hwnd_, 211, "导出诊断包给家人", BtnVariant::Secondary, hinst, t.sx(338), t.sx(y + 74), t.sx(180), t.sx(38));
    y += 134;

    // Card 5: Recognition Settings
    create_label(hwnd_, 14, "拍照识别设置（一般由家人预先填好，密钥 DPAPI 加密存本机）", t.font_ui_bold, hinst, t.sx(28), t.sx(y), t.sx(640), t.sx(24));
    impl_->btn_preconfig = create_flat_btn(hwnd_, 212, "导入预配置 JSON", BtnVariant::Primary, hinst, t.sx(28), t.sx(y + 28), t.sx(180), t.sx(36));
    impl_->cb_provider = create_combo(hwnd_, 213, hinst, t.sx(220), t.sx(y + 28), t.sx(240), t.sx(120));
    SendMessageW(impl_->cb_provider, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"千问（便宜，默认）"));
    SendMessageW(impl_->cb_provider, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"DeepSeek（认不准时用）"));
    create_label(hwnd_, 15, "千问密钥", t.font_body, hinst, t.sx(28), t.sx(y + 72), t.sx(90), t.sx(24));
    impl_->ed_qkey = create_edit(hwnd_, 214, "", hinst, "", true, false, t.sx(122), t.sx(y + 68), t.sx(250), t.sx(30));
    create_label(hwnd_, 16, "DS 密钥", t.font_body, hinst, t.sx(386), t.sx(y + 72), t.sx(80), t.sx(24));
    impl_->ed_dkey = create_edit(hwnd_, 215, "", hinst, "", true, false, t.sx(468), t.sx(y + 68), t.sx(250), t.sx(30));
    create_label(hwnd_, 17, "地址", t.font_body, hinst, t.sx(28), t.sx(y + 108), t.sx(90), t.sx(24));
    impl_->ed_ep = create_edit(hwnd_, 216, "", hinst, "", false, false, t.sx(122), t.sx(y + 104), t.sx(340), t.sx(30));
    impl_->ed_ws = create_edit(hwnd_, 217, "", hinst, "Workspace(选填)", false, false, t.sx(470), t.sx(y + 104), t.sx(248), t.sx(30));
    impl_->chk_sup = create_checkbox(hwnd_, 218, "缺字段时补充识别", false, hinst, t.sx(28), t.sx(y + 142), t.sx(190), t.sx(26));
    impl_->chk_learn = create_checkbox(hwnd_, 219, "记住我的核对修正", true, hinst, t.sx(226), t.sx(y + 142), t.sx(190), t.sx(26));
    impl_->btn_save_rec = create_flat_btn(hwnd_, 220, "保存识别设置", BtnVariant::Primary, hinst, t.sx(28), t.sx(y + 174), t.sx(144), t.sx(36));
    impl_->btn_clear_cache = create_flat_btn(hwnd_, 221, "清除识别缓存", BtnVariant::Secondary, hinst, t.sx(182), t.sx(y + 174), t.sx(138), t.sx(36));
    impl_->btn_mem_view = create_flat_btn(hwnd_, 222, "看核对记忆", BtnVariant::Secondary, hinst, t.sx(330), t.sx(y + 174), t.sx(122), t.sx(36));
    impl_->btn_mem_rebuild = create_flat_btn(hwnd_, 223, "补记修正", BtnVariant::Secondary, hinst, t.sx(462), t.sx(y + 174), t.sx(112), t.sx(36));
    impl_->btn_mem_export = create_flat_btn(hwnd_, 224, "导出记忆", BtnVariant::Secondary, hinst, t.sx(584), t.sx(y + 174), t.sx(112), t.sx(36));

    impl_->lbl_status = create_label(hwnd_, 300, "需要哪项点哪项，做完点右下角“关闭设置”。", t.font_body_bold, hinst, t.sx(24), t.sx(642), t.sx(580), t.sx(28));
    impl_->btn_close = create_flat_btn(hwnd_, IDCANCEL, "关闭设置", BtnVariant::Primary, hinst, t.sx(620), t.sx(632), t.sx(126), t.sx(42));
    impl_->refresh_rec_fields();
}

SettingsWindow::~SettingsWindow() {
    impl_->export_cancel.store(true);
}

void SettingsWindow::show_and_activate() {
    if (!hwnd_) return;
    if (IsIconic(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
    else ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
}

void SettingsWindow::close() {
    if (hwnd_ && IsWindow(hwnd_)) DestroyWindow(hwnd_);
}

LRESULT CALLBACK SettingsWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<SettingsWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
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
        case WM_PAINT: {
            PAINTSTRUCT ps; DoubleBuffer db(hwnd, ps);
            auto& t = app_theme();
            FillRect(db.hdc, &db.rc, t.br_page);
            int w = db.rc.right;
            fill_round_rect(db.hdc, {t.sx(14), t.sx(14), w - t.sx(14), t.sx(102)}, t.sx(10), Colors::Surface, Colors::Line, 1);
            fill_round_rect(db.hdc, {t.sx(14), t.sx(108), w - t.sx(14), t.sx(192)}, t.sx(10), Colors::Surface, Colors::Line, 1);
            fill_round_rect(db.hdc, {t.sx(14), t.sx(198), w - t.sx(14), t.sx(282)}, t.sx(10), Colors::Surface, Colors::Line, 1);
            fill_round_rect(db.hdc, {t.sx(14), t.sx(288), w - t.sx(14), t.sx(414)}, t.sx(10), Colors::Surface, Colors::Line, 1);
            fill_round_rect(db.hdc, {t.sx(14), t.sx(420), w - t.sx(14), t.sx(620)}, t.sx(10), Colors::Surface, Colors::Line, 1);
            fill_round_rect(db.hdc, {t.sx(14), t.sx(626), w - t.sx(14), t.sx(682)}, t.sx(10), Colors::SubtleSurface, Colors::Line, 1);
            return 0;
        }
        case WM_APP_EXPORT_DONE: {
            auto* m = reinterpret_cast<ExportDoneMsg*>(lp);
            if (self) {
                self->impl_->exporting = false;
                EnableWindow(self->impl_->btn_exp_inv, TRUE);
                EnableWindow(self->impl_->btn_exp_doc, TRUE);
                EnableWindow(self->impl_->btn_exp_cancel, FALSE);
                self->impl_->set_status(m->msg);
            }
            delete m;
            return 0;
        }
        case WM_COMMAND: {
            if (!self) return 0;
            auto& im = *self->impl_;
            int id = LOWORD(wp);
            try {
                if (id == IDCANCEL) { DestroyWindow(hwnd); return 0; }
                if (id == 201 || id == 202) {
                    bool allow = (id == 202);
                    UiSettings u{allow}; u.save(self->service_.data_directory());
                    set_btn_variant(im.btn_sort_off, allow ? BtnVariant::Choice : BtnVariant::ChoiceActive);
                    set_btn_variant(im.btn_sort_on, allow ? BtnVariant::ChoiceActive : BtnVariant::Choice);
                    im.set_status(allow ? "已允许点击表头排序。" : "已禁止点击表头排序（主界面和拍照页已同步）。");
                } else if (id == 203) {
                    if (WholesaleDialog::manage_partners(hwnd, self->service_)) { self->changed_ = true; im.set_status("乡镇门店档案已更新。"); }
                } else if (id == 204) {
                    int added = self->service_.seed_sample_data();
                    self->changed_ = true;
                    show_info(hwnd, added > 0 ? "已放入示例数据，回主页就能练手！" : "示例数据已经在里面了。");
                } else if (id == 205) {
                    if (Dialogs::confirm(hwnd, "清空示例数据？", "只删示例假货和纯示例单据，不会动真实账。", "确认清空示例", "取消", true)) {
                        int n = self->service_.clear_sample_data();
                        self->changed_ = true;
                        show_info(hwnd, "已清空 " + std::to_string(n) + " 件示例货品。");
                    }
                } else if (id == 206) im.start_export(true);
                else if (id == 207) im.start_export(false);
                else if (id == 208) im.export_cancel.store(true);
                else if (id == 209) {
                    auto p = save_file_dialog(hwnd, L"库存备份 (*.stockbackup)\0*.stockbackup\0",
                        utf8_to_wide("库存备份-" + local_today().to_compact() + ".stockbackup").c_str(), L"stockbackup", L"保存备份");
                    if (!p.empty()) { self->service_.backup(p); im.set_status("备份已保存：" + wide_to_utf8(p)); }
                } else if (id == 210) {
                    auto p = open_file_dialog(hwnd, L"库存备份 (*.stockbackup)\0*.stockbackup\0所有文件 (*.*)\0*.*\0", L"选择备份文件恢复");
                    if (!p.empty() && Dialogs::confirm(hwnd, "从备份恢复？",
                        "恢复会换掉现在的账（软件会先自动留一份恢复前备份）。确认继续吗？", "确认恢复", "先不恢复", true)) {
                        auto ab = DataPaths::auto_backups_directory_for(self->service_.data_directory());
                        ensure_dir_w(ab);
                        self->service_.backup(path_combine_w(ab, utf8_to_wide("恢复前-" + local_now_parts().to_doc_number_prefix() + ".stockbackup")));
                        self->service_.restore(p);
                        ProductPhotoLoader::clear_cache();
                        self->changed_ = true;
                        im.set_status("已从备份恢复完成！");
                    }
                } else if (id == 211) {
                    auto p = save_file_dialog(hwnd, L"诊断包 (*.zip)\0*.zip\0", L"诊断包.zip", L"zip", L"导出诊断包");
                    if (!p.empty()) {
                        auto rs = RecognitionSettings::load(self->service_.data_directory());
                        self->service_.export_diagnostic_package(p, {
                            {"默认识别", rs.default_provider},
                            {"补充请求", rs.supplement_enabled ? "开" : "关"},
                            {"纠错记忆", self->service_.learning_enabled() ? "开" : "关"},
                            {"千问已配", rs.qwen_key.empty() ? "否" : "是"},
                            {"DeepSeek已配", rs.deepseek_key.empty() ? "否" : "是"}
                        });
                        im.set_status("诊断包已导出（不含密钥和明细）：" + wide_to_utf8(p));
                    }
                } else if (id == 212) {
                    auto p = open_file_dialog(hwnd, L"预配置 JSON (*.json)\0*.json\0", L"选择家人给的预配置文件");
                    if (!p.empty()) {
                        auto cfg = Preconfig::parse(read_all_text_utf8(p));
                        RecognitionSettings rs;
                        rs.default_provider = cfg.default_provider;
                        rs.qwen_endpoint = cfg.qwen_endpoint;
                        rs.workspace = cfg.workspace;
                        rs.supplement_enabled = cfg.supplement_enabled;
                        rs.qwen_key = cfg.qwen_key;
                        rs.deepseek_key = cfg.deepseek_key;
                        rs.save(self->service_.data_directory());
                        im.refresh_rec_fields();
                        show_info(hwnd, "预配置导入成功！密钥已加密保存到本机，请立刻删除刚才那个明文预配置文件。");
                    }
                } else if (id == 219) {
                    bool en = SendMessageW(im.chk_learn, BM_GETCHECK, 0, 0) == BST_CHECKED;
                    self->service_.set_learning_enabled(en);
                    im.set_status(en ? "已开启纠错记忆。" : "已暂停纠错记忆。");
                } else if (id == 220) {
                    RecognitionSettings rs;
                    rs.default_provider = (SendMessageW(im.cb_provider, CB_GETCURSEL, 0, 0) == 1) ? "DeepSeek" : "Qwen";
                    rs.qwen_key = trim_utf8(get_window_text_utf8(im.ed_qkey));
                    rs.deepseek_key = trim_utf8(get_window_text_utf8(im.ed_dkey));
                    rs.qwen_endpoint = trim_utf8(get_window_text_utf8(im.ed_ep));
                    rs.workspace = trim_utf8(get_window_text_utf8(im.ed_ws));
                    rs.supplement_enabled = (SendMessageW(im.chk_sup, BM_GETCHECK, 0, 0) == BST_CHECKED);
                    rs.save(self->service_.data_directory());
                    im.set_status("识别设置已加密保存到本机。");
                } else if (id == 221) {
                    RecognitionCache cache(self->service_.recognition_cache_path());
                    int n = cache.count();
                    cache.clear();
                    im.set_status("已清除 " + std::to_string(n) + " 张识别缓存。");
                } else if (id == 222) show_memory_dialog(hwnd, self->service_);
                else if (id == 223) { self->service_.rebuild_recognition_memory(); im.set_status("已补记已入库的核对修正。"); }
                else if (id == 224) {
                    auto p = save_file_dialog(hwnd, L"JSON 文件 (*.json)\0*.json\0", L"纠错记忆.json", L"json", L"导出纠错记忆");
                    if (!p.empty()) { self->service_.export_correction_memory(p); im.set_status("已导出纠错记忆：" + wide_to_utf8(p)); }
                }
            } catch (const std::exception& ex) {
                show_warn(hwnd, ex.what());
            }
            return 0;
        }
        case WM_DESTROY:
            if (self) {
                self->hwnd_ = nullptr;
                auto cb = std::move(self->on_closed_);
                bool c = self->changed_;
                if (cb) cb(c);
            }
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace lsm::ui
