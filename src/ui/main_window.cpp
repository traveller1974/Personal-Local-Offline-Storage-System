#include "ui/main_window.h"
#include "core/formatter.h"
#include "platform/image_prep.h"
#include "platform/settings_store.h"
#include "ui/controls.h"
#include "ui/dialogs.h"
#include "ui/photo_purchase_ui.h"
#include "ui/settings_ui.h"
#include "ui/theme.h"
#include "ui/wholesale_ui.h"

#include <commctrl.h>
#include <objbase.h>
#include <windowsx.h>
#include <algorithm>
#include <map>
#include <thread>
#include <unordered_map>

namespace lsm::ui {

namespace {

constexpr UINT_PTR kUndoTimerId = 1;

struct DocListItem {
    DocumentRecord record;
    std::string time_text;
    std::string tag_text;
    std::string tag_kind;
    std::string product_text;
    std::string preview_text;
    std::string sub_text;
    std::string qty_text;
    std::string qty_sign;
    bool is_voided = false;
};

struct DetailLineView {
    std::string type_text;
    std::string type_kind;
    std::string title;
    std::string detail;
    std::string qty_text;
    std::string qty_sign;
};

struct SummaryView {
    std::string name;
    std::string detail;
    std::string color_text;
    std::string tag_text;
    std::string tag_kind;
    std::string qty_text;
    std::string qty_sign;
};

struct TownshipRowView {
    bool is_township = false;
    std::string township;
    std::string title;
    std::string meta;
    std::string summary;
};

struct PresetOpt {
    std::string label;
    DatePreset preset;
};

std::vector<PresetOpt> build_older_presets(int year) {
    return {
        {"上个月", DatePreset::PreviousMonth},
        {"近3个月", DatePreset::Last3Months},
        {"近6个月", DatePreset::Last6Months},
        {"过去12个月", DatePreset::Last12Months},
        {std::to_string(year) + "年（今年）", DatePreset::CurrentYear},
        {std::to_string(year - 1) + "年", DatePreset::PreviousYear},
        {"自定义日期…", DatePreset::Custom}
    };
}

} // namespace

struct MainWindow::Impl {
    MainWindow* self = nullptr;
    int active_tab = 0; // 0: 库存与卖出, 1: 查单据
    bool undo_banner_visible = false;
    std::string undo_banner_text;
    std::string last_doc_id;
    std::string status_text = "搜型号或颜色，点“卖出减 1”就能记账。";
    std::string current_selected_text = "当前选中：还没选货。";
    std::string selected_summary_text = "点选上面任意一行货品，就能卖出、调拨或盘点。";
    std::string selected_recent_text;
    std::string selected_photo_hint;
    ProductPhotoDisplay selected_photo = ProductPhotoDisplay::empty();
    bool is_empty_library = false;
    bool com_initialized = false;

    std::vector<Product> products;
    std::optional<int64_t> selected_product_id;
    std::unordered_map<int64_t, std::string> alias_cache;

    // Documents tab state
    DatePreset selected_preset = DatePreset::Today;
    std::string channel_key = "All";
    std::string township_filter = "全部乡镇";
    std::string right_mode = "Summary"; // Detail | Summary | Township
    std::string query_date_range_text;
    std::string query_status_text = "左边是单据（最多显示 100 单），点选一张看整齐明细。";
    std::vector<PresetOpt> older_presets;
    std::vector<std::string> township_options;
    std::vector<DocListItem> doc_items;
    std::vector<DetailLineView> detail_lines;
    std::vector<SummaryView> summary_items;
    std::vector<TownshipRowView> township_rows;
    std::vector<WholesalePartner> dormant_partners;
    int selected_doc_idx = -1;

    // Non-modal child windows
    std::unique_ptr<PhotoPurchaseWindow> photo_win;
    std::unique_ptr<SettingsWindow> settings_win;
    std::unique_ptr<WholesaleOrderWindow> wholesale_win;

    // Tab header buttons
    HWND btn_tab0 = nullptr, btn_tab1 = nullptr;

    // Tab 0 controls
    HWND ed_search = nullptr, btn_clear_search = nullptr, chk_low = nullptr;
    HWND btn_sell = nullptr, btn_undo = nullptr;
    HWND btn_photo_buy = nullptr, btn_wholesale = nullptr, btn_retail_sale = nullptr;
    HWND btn_buy = nullptr, btn_transfer = nullptr, btn_adjust = nullptr, btn_new_menu = nullptr;
    HWND btn_void = nullptr, btn_settings = nullptr;
    HWND prod_grid = nullptr;
    HWND btn_edit_detail = nullptr, btn_missing = nullptr, btn_pick_photo = nullptr, btn_view_photo = nullptr;
    // Empty onboarding buttons
    HWND btn_empty_photo = nullptr, btn_empty_buy = nullptr, btn_empty_new = nullptr, btn_empty_sample = nullptr;
    VirtualGridState prod_state;
    RECT selected_photo_rect{};

    // Tab 1 controls
    HWND btn_p_today = nullptr, btn_p_yest = nullptr, btn_p_7d = nullptr, btn_p_30d = nullptr;
    HWND cb_older = nullptr, chk_inc_adj = nullptr;
    HWND dp_start = nullptr, dp_end = nullptr;
    HWND btn_ch_all = nullptr, btn_ch_buy = nullptr, btn_ch_ret = nullptr, btn_ch_wh = nullptr;
    HWND cb_township = nullptr, btn_clear_tw = nullptr;
    HWND ed_qsearch = nullptr, btn_qclear = nullptr, btn_qrefresh = nullptr, btn_qvoid = nullptr;
    HWND doc_grid = nullptr;
    HWND btn_rm_detail = nullptr, btn_rm_summary = nullptr, btn_rm_township = nullptr;
    HWND btn_doc_wechat = nullptr, btn_doc_photo = nullptr;
    HWND right_grid = nullptr;
    VirtualGridState doc_state, right_state;
    bool updating_combos = false;

    const Product* selected_product() const {
        if (prod_state.selected_row >= 0 && static_cast<size_t>(prod_state.selected_row) < products.size()) {
            return &products[static_cast<size_t>(prod_state.selected_row)];
        }
        return nullptr;
    }

    void show_tab(int idx) {
        active_tab = idx;
        set_btn_variant(btn_tab0, idx == 0 ? BtnVariant::TabActive : BtnVariant::TabInactive);
        set_btn_variant(btn_tab1, idx == 1 ? BtnVariant::TabActive : BtnVariant::TabInactive);
        update_tab_visibility();
        if (idx == 1) run_query();
        InvalidateRect(self->hwnd_, nullptr, FALSE);
    }

    void update_tab_visibility() {
        int s0 = (active_tab == 0) ? SW_SHOW : SW_HIDE;
        int s1 = (active_tab == 1) ? SW_SHOW : SW_HIDE;
        for (HWND h : {ed_search, chk_low, btn_sell, btn_undo, btn_photo_buy, btn_wholesale, btn_retail_sale,
                       btn_buy, btn_transfer, btn_adjust, btn_new_menu, btn_void, btn_settings,
                       btn_edit_detail, btn_missing, btn_pick_photo}) {
            ShowWindow(h, s0);
        }
        ShowWindow(btn_clear_search, (active_tab == 0 && !trim_utf8(get_window_text_utf8(ed_search)).empty()) ? SW_SHOW : SW_HIDE);
        ShowWindow(btn_view_photo, (active_tab == 0 && selected_photo.has_image()) ? SW_SHOW : SW_HIDE);
        ShowWindow(prod_grid, (active_tab == 0 && !is_empty_library) ? SW_SHOW : SW_HIDE);
        int se = (active_tab == 0 && is_empty_library) ? SW_SHOW : SW_HIDE;
        for (HWND h : {btn_empty_photo, btn_empty_buy, btn_empty_new, btn_empty_sample}) ShowWindow(h, se);

        for (HWND h : {btn_p_today, btn_p_yest, btn_p_7d, btn_p_30d, cb_older, chk_inc_adj,
                       btn_ch_all, btn_ch_buy, btn_ch_ret, btn_ch_wh,
                       ed_qsearch, btn_qrefresh, btn_qvoid, doc_grid,
                       btn_rm_detail, btn_rm_summary, btn_rm_township, right_grid}) {
            ShowWindow(h, s1);
        }
        bool show_custom = (active_tab == 1 && selected_preset == DatePreset::Custom);
        ShowWindow(dp_start, show_custom ? SW_SHOW : SW_HIDE);
        ShowWindow(dp_end, show_custom ? SW_SHOW : SW_HIDE);
        bool show_tw = (active_tab == 1 && channel_key == "Wholesale");
        ShowWindow(cb_township, show_tw ? SW_SHOW : SW_HIDE);
        ShowWindow(btn_clear_tw, (show_tw && township_filter != "全部乡镇") ? SW_SHOW : SW_HIDE);
        ShowWindow(btn_qclear, (active_tab == 1 && !trim_utf8(get_window_text_utf8(ed_qsearch)).empty()) ? SW_SHOW : SW_HIDE);
        bool show_doc_actions = (active_tab == 1 && right_mode == "Detail" && selected_doc_idx >= 0 && static_cast<size_t>(selected_doc_idx) < doc_items.size());
        bool can_wc = show_doc_actions && doc_items[static_cast<size_t>(selected_doc_idx)].record.kind == DocumentKind::Sale &&
                      doc_items[static_cast<size_t>(selected_doc_idx)].record.channel == "批发";
        bool has_att = show_doc_actions && !doc_items[static_cast<size_t>(selected_doc_idx)].record.attachments.empty();
        ShowWindow(btn_doc_wechat, can_wc ? SW_SHOW : SW_HIDE);
        ShowWindow(btn_doc_photo, has_att ? SW_SHOW : SW_HIDE);
    }

    void update_selected_summary() {
        const Product* p = selected_product();
        if (!p) {
            current_selected_text = "当前选中：还没选货。先在下面表格里点一行，再点「卖出减 1」。";
            selected_summary_text = "点选上面任意一行货品，就能卖出、调拨或盘点。";
            selected_recent_text.clear();
            selected_photo_hint.clear();
            selected_photo = ProductPhotoDisplay::empty();
            set_btn_text(btn_pick_photo, "添加照片");
            ShowWindow(btn_view_photo, SW_HIDE);
            InvalidateRect(self->hwnd_, nullptr, FALSE);
            return;
        }
        selected_product_id = p->id;
        current_selected_text = "当前选中：" + p->short_title() + "（仓库 " + std::to_string(p->warehouse) +
                                " · 店面 " + std::to_string(p->store) + " · 一共 " + std::to_string(p->total()) + p->unit + "）";
        std::vector<std::string> extras;
        if (p->has_alias() && !p->factory_summary().empty()) extras.push_back("原厂：" + p->factory_summary());
        if (!p->location.empty()) extras.push_back("放在哪：" + p->location);
        if (p->missing_count > 0) extras.push_back(p->missing_note.empty() ? ("缺件 " + std::to_string(p->missing_count)) : ("缺件 " + std::to_string(p->missing_count) + "（" + p->missing_note + "）"));
        if (!p->fit_models.empty()) extras.push_back("适配：" + p->fit_models);
        if (!p->note.empty()) extras.push_back("备注：" + p->note);
        selected_summary_text = extras.empty() ? "选中详情：没有补充说明。" : ("选中详情：" + join_utf8(extras, " · "));

        try {
            auto act = self->service_->get_product_recent_activity(p->id);
            selected_recent_text = "上次动静：" + act.format_human_text(local_today(), p->unit);
        } catch (...) { selected_recent_text.clear(); }

        selected_photo = ProductPhotoLoader::load(*self->service_, p->photo_path, ProductPhotoLoader::PreviewWidth);
        set_btn_text(btn_pick_photo, selected_photo.status == ProductPhotoStatus::Ready ? "换一张照片" :
            (selected_photo.status == ProductPhotoStatus::None ? "添加照片" : "重选照片"));
        selected_photo_hint = selected_photo.is_problem() ? selected_photo.detail_message : "";
        ShowWindow(btn_view_photo, (active_tab == 0 && selected_photo.has_image()) ? SW_SHOW : SW_HIDE);
        InvalidateRect(self->hwnd_, nullptr, FALSE);
    }

    void refresh_products() {
        try {
            auto keep = selected_product_id;
            std::string search = get_window_text_utf8(ed_search);
            bool only_low = SendMessageW(chk_low, BM_GETCHECK, 0, 0) == BST_CHECKED;
            auto items = self->service_->quick_products(search, only_low ? 1000 : 200);
            products.clear();
            int low_cnt = 0;
            for (auto& p : items) {
                if (p.is_low_stock()) ++low_cnt;
                if (!only_low || p.is_low_stock()) products.push_back(std::move(p));
            }
            is_empty_library = products.empty() && trim_utf8(search).empty() && !only_low;
            prod_state.row_count = static_cast<int>(products.size());
            int new_sel = -1;
            if (keep.has_value()) {
                for (size_t i = 0; i < products.size(); ++i) if (products[i].id == *keep) { new_sel = static_cast<int>(i); break; }
            }
            if (new_sel < 0 && !products.empty()) new_sel = 0;
            prod_state.selected_row = new_sel;
            vgrid_refresh(prod_grid);
            EnableWindow(btn_undo, !last_doc_id.empty());

            if (is_empty_library) status_text = "还没有录货品：有送货单点「拍照进货」，也可以先放入示例假货练手。";
            else if (only_low) status_text = products.empty() ? "没有快没货的货品。" : ("共 " + std::to_string(products.size()) + " 种快没货了（≤5），记得补货。");
            else status_text = low_cnt > 0 ? ("共 " + std::to_string(products.size()) + " 种货（" + std::to_string(low_cnt) + " 种快没了）。")
                                            : ("共 " + std::to_string(products.size()) + " 种货，最常卖的排在最上面。");
            update_selected_summary();
            update_tab_visibility();
            InvalidateRect(self->hwnd_, nullptr, FALSE);
        } catch (const std::exception& ex) {
            status_text = ex.what();
            InvalidateRect(self->hwnd_, nullptr, FALSE);
        }
    }

    void sell_one() {
        const Product* p = selected_product();
        if (!p) { show_info(self->hwnd_, "还没选货，先在表格里点一行货品，再点「卖出减 1」。", "先选一种货"); return; }
        try {
            Product cur = self->service_->get_product(p->id);
            if (cur.warehouse < 1 && cur.store >= 1 && !cur.allow_negative()) {
                if (!Dialogs::confirm(self->hwnd_,
                    "仓库没货了，但店面还有 " + std::to_string(cur.store) + " 个",
                    "「" + cur.short_title() + "」仓库里是 0 件，店面还有 " + std::to_string(cur.store) + " 件。\n\n可以从店面扣 1 个算卖出。",
                    "好，从店面扣1个", "先不卖了")) return;
                self->service_->transfer(cur.id, 1, false, new_guid_n());
            }
            auto res = self->service_->sell_one(cur.id, new_guid_n());
            last_doc_id = res.document_id;
            refresh_products();
            status_text = res.warning.value_or("已卖出 1 " + res.product.unit + "：" + res.product.short_title() + "，仓库还剩 " + std::to_string(res.product.warehouse) + "。");
            InvalidateRect(self->hwnd_, nullptr, FALSE);
        } catch (const std::exception& ex) { show_warn(self->hwnd_, ex.what()); }
    }

    void undo_last() {
        if (last_doc_id.empty()) return;
        try {
            auto doc = self->service_->get_document(last_doc_id);
            self->service_->undo_document(last_doc_id, new_guid_n());
            last_doc_id.clear();
            refresh_products();
            undo_banner_text = "✓ 已撤销上一笔" + Rules::kind_name(doc.kind) + "，库存已恢复原样。";
            undo_banner_visible = true;
            SetTimer(self->hwnd_, kUndoTimerId, 5000, nullptr);
            InvalidateRect(self->hwnd_, nullptr, FALSE);
        } catch (const std::exception& ex) { show_warn(self->hwnd_, ex.what()); }
    }

    void open_photo_or_pick(const Product& p) {
        auto chk = self->service_->inspect_photo(p.photo_path);
        if (chk.is_ready()) {
            if (Dialogs::show_photo_viewer(self->hwnd_, *self->service_, p)) refresh_products();
        } else {
            if (Dialogs::pick_and_save_product_photo(self->hwnd_, *self->service_, p)) refresh_products();
        }
    }

    DateOnly read_picker_date(HWND dp) {
        SYSTEMTIME st{};
        if (SendMessageW(dp, DTM_GETSYSTEMTIME, 0, reinterpret_cast<LPARAM>(&st)) == GDT_VALID) {
            return {st.wYear, st.wMonth, st.wDay};
        }
        return local_today();
    }

    void run_query() {
        try {
            DateOnly today = local_today();
            DateOnly start, end;
            if (selected_preset == DatePreset::Custom) {
                start = read_picker_date(dp_start);
                end = read_picker_date(dp_end);
                if (start > end) {
                    query_date_range_text = "统计范围：" + start.to_iso() + " 至 " + end.to_iso() + "（日期选反了）";
                    query_status_text = "开始日期不能晚于结束日期，请重新选一下。";
                    InvalidateRect(self->hwnd_, nullptr, FALSE);
                    return;
                }
            } else {
                std::tie(start, end) = Rules::dates(selected_preset, today);
            }
            query_date_range_text = "统计范围：" + start.to_iso() + " 至 " + end.to_iso();

            updating_combos = true;
            std::string prev_tw = township_filter;
            township_options = {"全部乡镇"};
            for (const auto& tw : self->service_->list_townships(true)) township_options.push_back(tw);
            township_options.push_back(StockService::UnknownTownshipLabel);
            SendMessageW(cb_township, CB_RESETCONTENT, 0, 0);
            int sel_tw = 0;
            for (size_t i = 0; i < township_options.size(); ++i) {
                SendMessageW(cb_township, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(utf8_to_wide(township_options[i]).c_str()));
                if (township_options[i] == prev_tw) sel_tw = static_cast<int>(i);
            }
            SendMessageW(cb_township, CB_SETCURSEL, sel_tw, 0);
            township_filter = township_options[static_cast<size_t>(sel_tw)];
            updating_combos = false;

            std::optional<DocumentKind> kf;
            std::optional<std::string> chf;
            if (channel_key == "Purchase") kf = DocumentKind::Purchase;
            else if (channel_key == "Retail") { kf = DocumentKind::Sale; chf = "零售"; }
            else if (channel_key == "Wholesale") { kf = DocumentKind::Sale; chf = "批发"; }
            std::optional<std::string> twf;
            if (channel_key == "Wholesale" && township_filter != "全部乡镇") twf = township_filter;

            QueryFilter filter;
            filter.start = start; filter.end = end; filter.kind = kf; filter.channel = chf;
            filter.search = get_window_text_utf8(ed_qsearch);
            filter.inventory = (SendMessageW(chk_inc_adj, BM_GETCHECK, 0, 0) == BST_CHECKED) && !kf.has_value();
            filter.township = twf;

            auto all_prods = self->service_->products("", true);
            alias_cache.clear();
            std::unordered_map<std::string, std::string> alias_by_key;
            for (const auto& p : all_prods) {
                alias_cache[p.id] = p.alias;
                if (p.has_alias()) {
                    std::string k = to_string(p.type) + "|" + rules_exact_identity(p.name) + "|" + rules_exact_identity(p.spec) + "|" + DocumentDisplay::color_text(p.color.value_or(""));
                    if (!alias_by_key.count(k)) alias_by_key[k] = p.alias;
                }
            }

            std::string keep_id = (selected_doc_idx >= 0 && static_cast<size_t>(selected_doc_idx) < doc_items.size())
                ? doc_items[static_cast<size_t>(selected_doc_idx)].record.id : "";

            doc_items.clear();
            auto page = self->service_->query_page(filter, 0, 100);
            for (auto& doc : page.items) {
                DocListItem di;
                di.time_text = format_doc_time_label(doc.occurred_at, today);
                di.tag_text = DocumentDisplay::list_tag_text(doc.kind, doc.channel, doc.status);
                di.tag_kind = DocumentDisplay::list_tag_kind(doc.kind, doc.channel, doc.status);
                di.is_voided = (doc.status == RecordStatus::Voided);
                if (doc.lines.size() > 1) {
                    di.product_text = DocumentDisplay::format_category_summary(doc.lines);
                    di.preview_text = DocumentDisplay::format_compact_preview(doc.lines, [&](int64_t id) {
                        auto it = alias_cache.find(id); return it != alias_cache.end() ? it->second : std::string{};
                    }, 3);
                } else if (doc.lines.size() == 1) {
                    const auto& l = doc.lines[0];
                    auto it = alias_cache.find(l.product_id);
                    std::string a = it != alias_cache.end() ? it->second : "";
                    di.product_text = DocumentDisplay::format_line_title(l, a);
                    di.preview_text = ProductNameFormatter::factory_summary(l.name, l.spec, l.color.value_or(""), l.material_code.value_or(""), !a.empty());
                } else {
                    di.product_text = "（空单据）";
                }
                std::vector<std::string> subs;
                if (!doc.partner_display().empty()) subs.push_back("批发 · " + doc.partner_display());
                else if (!doc.channel.empty()) subs.push_back(doc.channel);
                if (!doc.attachments.empty()) subs.push_back("附 " + std::to_string(doc.attachments.size()) + " 张原单照片");
                if (di.is_voided) subs.push_back("这张已经作废");
                if (!doc.reason.empty()) subs.push_back("备注：" + doc.reason);
                di.sub_text = join_utf8(subs, " · ");
                int64_t tq = 0, nd = 0;
                for (const auto& l : doc.lines) { tq += l.quantity; nd += l.warehouse_delta + l.store_delta; }
                di.qty_text = DocumentDisplay::quantity_text(doc.kind, tq, nd);
                di.qty_sign = DocumentDisplay::quantity_sign(doc.kind, tq, nd);
                di.record = std::move(doc);
                doc_items.push_back(std::move(di));
            }
            doc_state.row_count = static_cast<int>(doc_items.size());
            selected_doc_idx = -1;
            for (size_t i = 0; i < doc_items.size(); ++i) if (doc_items[i].record.id == keep_id) { selected_doc_idx = static_cast<int>(i); break; }
            doc_state.selected_row = selected_doc_idx;
            vgrid_refresh(doc_grid);

            summary_items.clear();
            for (const auto& row : self->service_->summarize(GroupFields{}, std::nullopt, "", filter)) {
                std::string k = to_string(row.type) + "|" + rules_exact_identity(row.name) + "|" + rules_exact_identity(row.spec) + "|" + DocumentDisplay::color_text(row.color);
                auto it = alias_by_key.find(k);
                std::string a = it != alias_by_key.end() ? it->second : "";
                std::string name = !a.empty() ? a : ProductNameFormatter::compact_title(row.type, row.name, row.spec, row.color);
                if (!row.channel.empty()) name += "（" + row.channel + "）";
                DocumentKind dk = DocumentKind::Purchase; parse_document_kind(row.kind, dk);
                summary_items.push_back({
                    name,
                    ProductNameFormatter::factory_summary(row.name, row.spec, row.color, "", !a.empty()),
                    DocumentDisplay::color_text(row.color),
                    DocumentDisplay::tag_text(dk, RecordStatus::Valid),
                    DocumentDisplay::tag_kind(dk, RecordStatus::Valid),
                    DocumentDisplay::summary_quantity_text(row.kind, row.quantity, row.unit),
                    dk == DocumentKind::Sale ? "Negative" : "Positive"
                });
            }

            township_rows.clear();
            for (const auto& ts : self->service_->summarize_wholesale_by_township(start, end, filter.search, std::nullopt, twf)) {
                township_rows.push_back({
                    true, ts.township, ts.township,
                    "批了 " + std::to_string(ts.document_count) + " 单（" + std::to_string(ts.store_count) + " 家店）· 最近 " + ts.last_date.to_iso().substr(5),
                    DocumentDisplay::format_township_category_summary(ts.vehicle_count, ts.battery_count, ts.charger_count, ts.accessory_count, ts.total_quantity)
                });
                for (const auto& st : ts.stores) {
                    township_rows.push_back({
                        false, ts.township, "  └ " + st.store_display(),
                        std::to_string(st.document_count) + " 单 · 最近 " + st.last_date.to_iso().substr(5),
                        DocumentDisplay::format_township_category_summary(st.vehicle_count, st.battery_count, st.charger_count, st.accessory_count, st.total_quantity)
                    });
                }
            }
            dormant_partners = self->service_->list_dormant_partners(start, end);
            if (!dormant_partners.empty()) {
                township_rows.push_back({false, "", "⚠ 这段时间没拿过货的门店（可回访）", std::to_string(dormant_partners.size()) + " 家", ""});
                for (const auto& dp : dormant_partners) {
                    township_rows.push_back({false, "", "  · " + dp.display(), dp.last_used.empty() ? "还没拿过货" : ("上次：" + dp.last_used), ""});
                }
            }

            rebuild_detail_lines();
            if (selected_doc_idx < 0 && right_mode == "Detail") right_mode = "Summary";
            refresh_right_pane();
            update_preset_buttons();
            update_channel_buttons();
            update_tab_visibility();

            query_status_text = doc_items.empty() ? "这个范围内没有单据。"
                : ("查到 " + std::to_string(page.count) + " 张单据（最多显示 100 张）。");
            EnableWindow(btn_qvoid, selected_doc_idx >= 0 && DocumentDisplay::can_void(doc_items[static_cast<size_t>(selected_doc_idx)].record.kind, doc_items[static_cast<size_t>(selected_doc_idx)].record.status));
            InvalidateRect(self->hwnd_, nullptr, FALSE);
        } catch (const std::exception& ex) {
            query_status_text = ex.what();
            InvalidateRect(self->hwnd_, nullptr, FALSE);
        }
    }

    void rebuild_detail_lines() {
        detail_lines.clear();
        if (selected_doc_idx < 0 || static_cast<size_t>(selected_doc_idx) >= doc_items.size()) return;
        const auto& doc = doc_items[static_cast<size_t>(selected_doc_idx)].record;
        for (const auto& l : doc.lines) {
            auto it = alias_cache.find(l.product_id);
            std::string a = it != alias_cache.end() ? it->second : "";
            std::string qty_t = doc.kind == DocumentKind::Transfer ? (std::to_string(l.quantity) + " " + l.unit)
                : doc.kind == DocumentKind::Adjust ? ((l.warehouse_delta + l.store_delta >= 0 ? "+" : "") + std::to_string(l.warehouse_delta + l.store_delta) + " " + l.unit)
                : doc.kind == DocumentKind::Sale ? ("-" + std::to_string(l.quantity) + " " + l.unit)
                : ("+" + std::to_string(l.quantity) + " " + l.unit);
            detail_lines.push_back({
                l.type == ProductType::Unknown ? "其他" : Rules::type_name(l.type),
                to_string(l.type),
                DocumentDisplay::format_line_title(l, a),
                ProductNameFormatter::factory_summary(l.name, l.spec, l.color.value_or(""), l.material_code.value_or(""), !a.empty()),
                qty_t,
                !qty_t.empty() && qty_t[0] == '+' ? "Positive" : (!qty_t.empty() && qty_t[0] == '-' ? "Negative" : "Neutral")
            });
        }
    }

    void refresh_right_pane() {
        set_btn_variant(btn_rm_detail, right_mode == "Detail" ? BtnVariant::ChoiceActive : BtnVariant::Choice);
        set_btn_variant(btn_rm_summary, right_mode == "Summary" ? BtnVariant::ChoiceActive : BtnVariant::Choice);
        set_btn_variant(btn_rm_township, right_mode == "Township" ? BtnVariant::ChoiceActive : BtnVariant::Choice);
        if (right_mode == "Detail") right_state.row_count = static_cast<int>(detail_lines.size());
        else if (right_mode == "Summary") right_state.row_count = static_cast<int>(summary_items.size());
        else right_state.row_count = static_cast<int>(township_rows.size());
        vgrid_refresh(right_grid, true);
        update_tab_visibility();
    }

    void update_preset_buttons() {
        set_btn_variant(btn_p_today, selected_preset == DatePreset::Today ? BtnVariant::ChoiceActive : BtnVariant::Choice);
        set_btn_variant(btn_p_yest, selected_preset == DatePreset::Yesterday ? BtnVariant::ChoiceActive : BtnVariant::Choice);
        set_btn_variant(btn_p_7d, selected_preset == DatePreset::Last7Days ? BtnVariant::ChoiceActive : BtnVariant::Choice);
        set_btn_variant(btn_p_30d, selected_preset == DatePreset::Last30Days ? BtnVariant::ChoiceActive : BtnVariant::Choice);
    }

    void update_channel_buttons() {
        set_btn_variant(btn_ch_all, channel_key == "All" ? BtnVariant::ChoiceActive : BtnVariant::Choice);
        set_btn_variant(btn_ch_buy, channel_key == "Purchase" ? BtnVariant::ChoiceActive : BtnVariant::Choice);
        set_btn_variant(btn_ch_ret, channel_key == "Retail" ? BtnVariant::ChoiceActive : BtnVariant::Choice);
        set_btn_variant(btn_ch_wh, channel_key == "Wholesale" ? BtnVariant::ChoiceActive : BtnVariant::Choice);
    }
};

MainWindow::MainWindow(std::unique_ptr<StockService> service)
    : service_(std::move(service)), impl_(std::make_unique<Impl>()) {
    impl_->self = this;
}

MainWindow::~MainWindow() {
    if (sort_listener_id_) UiSettings::remove_sort_listener(sort_listener_id_);
}

bool MainWindow::create(HINSTANCE hinst, int show_cmd) {
    register_custom_controls(hinst);
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = MainWindow::WndProc;
        wc.hInstance = hinst;
        wc.lpszClassName = L"LsmMainWindow";
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        reg = true;
    }

    auto& t = app_theme();
    hwnd_ = CreateWindowExW(0, L"LsmMainWindow", L"本地库存管理", WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, t.sx(1180), t.sx(700), nullptr, nullptr, hinst, this);
    if (!hwnd_) return false;
    t.init_for_dpi(window_dpi(hwnd_));
    center_window_on(hwnd_, nullptr);

    auto& im = *impl_;
    im.older_presets = build_older_presets(local_today().year);

    // Tab bar
    im.btn_tab0 = create_flat_btn(hwnd_, 10, "库存与卖出", BtnVariant::TabActive, hinst);
    im.btn_tab1 = create_flat_btn(hwnd_, 11, "查单据", BtnVariant::TabInactive, hinst);

    // Tab 0 controls
    im.ed_search = create_edit(hwnd_, 101, "", hinst, "搜俗名、型号、颜色、编码或位置，比如 路行M3、红色、后院");
    im.btn_clear_search = create_flat_btn(hwnd_, 102, "清空", BtnVariant::Ghost, hinst);
    im.chk_low = create_checkbox(hwnd_, 103, "只看快没货(≤5)", false, hinst);
    im.btn_sell = create_flat_btn(hwnd_, 104, "卖出减 1", BtnVariant::Primary, hinst);
    im.btn_undo = create_flat_btn(hwnd_, 105, "撤销上一笔", BtnVariant::Secondary, hinst);

    im.btn_photo_buy = create_flat_btn(hwnd_, 201, "拍照进货", BtnVariant::Success, hinst);
    im.btn_wholesale = create_flat_btn(hwnd_, 202, "乡镇批发", BtnVariant::Wholesale, hinst);
    im.btn_retail_sale = create_flat_btn(hwnd_, 203, "零售出货", BtnVariant::Secondary, hinst);
    im.btn_buy = create_flat_btn(hwnd_, 204, "填单进货", BtnVariant::Ghost, hinst);
    im.btn_transfer = create_flat_btn(hwnd_, 205, "调拨", BtnVariant::Ghost, hinst);
    im.btn_adjust = create_flat_btn(hwnd_, 206, "盘点", BtnVariant::Ghost, hinst);
    im.btn_new_menu = create_flat_btn(hwnd_, 207, "新建货品 ▾", BtnVariant::Secondary, hinst);
    im.btn_void = create_flat_btn(hwnd_, 208, "作废单据", BtnVariant::SoftDanger, hinst);
    im.btn_settings = create_flat_btn(hwnd_, 209, "更多设置", BtnVariant::Ghost, hinst);

    im.prod_state.columns = {
        {"照片", 112, false, DT_CENTER},
        {"类型", 58, false, DT_CENTER},
        {"货品（俗名 / 原厂）", 34, true, DT_LEFT},
        {"颜色", 10, true, DT_LEFT},
        {"编码", 9, true, DT_LEFT},
        {"仓库", 58, false, DT_RIGHT},
        {"店面", 58, false, DT_RIGHT},
        {"一共", 58, false, DT_RIGHT},
        {"提醒", 74, false, DT_CENTER},
        {"缺件", 56, false, DT_CENTER},
        {"放在哪", 10, true, DT_LEFT},
        {"备注", 11, true, DT_LEFT}
    };
    im.prod_state.row_height = 76;
    im.prod_state.allow_sort = UiSettings::load(service_->data_directory()).allow_column_sort;
    im.prod_state.row_bg = [this](int r, bool sel) -> COLORREF {
        if (sel) return Colors::SelectedSurface;
        if (r >= 0 && static_cast<size_t>(r) < impl_->products.size()) {
            const auto& p = impl_->products[static_cast<size_t>(r)];
            if (p.warehouse < 0 || p.store < 0) return Colors::DangerSurface;
            if (p.is_low_stock()) return Colors::WarningSurface;
        }
        return (r % 2) ? Colors::ZebraSurface : Colors::Surface;
    };
    im.prod_state.draw_cell = [this](HDC hdc, int r, int c, const RECT& cell, bool, bool) {
        if (r < 0 || static_cast<size_t>(r) >= impl_->products.size()) return;
        const auto& p = impl_->products[static_cast<size_t>(r)];
        auto& th = app_theme();
        RECT pad{cell.left + th.sx(6), cell.top, cell.right - th.sx(6), cell.bottom};
        if (c == 0) {
            RECT box{cell.left + th.sx(6), cell.top + th.sx(5), cell.right - th.sx(6), cell.bottom - th.sx(5)};
            auto disp = ProductPhotoLoader::load(*service_, p.photo_path, ProductPhotoLoader::ListThumbnailWidth);
            COLORREF bg = disp.status == ProductPhotoStatus::Missing ? Colors::WarningSurface : (disp.status == ProductPhotoStatus::Corrupted ? Colors::DangerSurface : Colors::SubtleSurface);
            COLORREF bd = disp.status == ProductPhotoStatus::Missing ? Colors::WarningInk : (disp.status == ProductPhotoStatus::Corrupted ? Colors::DangerInk : Colors::LineSoft);
            fill_round_rect(hdc, box, th.sx(6), bg, bd, 1);
            if (disp.has_image()) draw_image_fit(hdc, *disp.image, {box.left + 2, box.top + 2, box.right - 2, box.bottom - 2}, th.sx(4));
            else draw_text_utf8(hdc, disp.short_label, box, Colors::Muted, th.font_small, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else if (c == 1) draw_text_utf8(hdc, p.type_text(), pad, Colors::Ink, th.font_body, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        else if (c == 2) {
            std::string fs = p.factory_summary();
            if (fs.empty()) draw_text_utf8(hdc, p.short_title(), pad, Colors::Ink, th.font_body_bold);
            else {
                draw_text_utf8(hdc, p.short_title(), {pad.left, pad.top + th.sx(10), pad.right, pad.top + th.sx(36)}, Colors::Ink, th.font_body_bold);
                draw_text_utf8(hdc, fs, {pad.left, pad.top + th.sx(38), pad.right, pad.bottom - th.sx(8)}, Colors::Muted, th.font_small);
            }
        } else if (c == 3) {
            std::string col = p.color.value_or("");
            draw_text_utf8(hdc, col.empty() ? "—" : col, pad, col.empty() ? Colors::Muted : Colors::Ink, th.font_body);
        } else if (c == 4) draw_text_utf8(hdc, p.material_code.value_or(""), pad, Colors::Muted, th.font_small);
        else if (c == 5 || c == 6 || c == 7) {
            int64_t val = (c == 5) ? p.warehouse : (c == 6 ? p.store : p.total());
            COLORREF col = (p.warehouse < 0 || p.store < 0) ? Colors::DangerInk : (p.is_low_stock() ? Colors::WarningInk : Colors::Ink);
            draw_text_utf8(hdc, std::to_string(val), pad, col, th.font_num, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        } else if (c == 8) {
            if (p.warehouse < 0 || p.store < 0) draw_text_utf8(hdc, "账错了", pad, Colors::DangerInk, th.font_body_bold, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            else if (p.is_low_stock()) draw_text_utf8(hdc, "快没了", pad, Colors::WarningInk, th.font_body_bold, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            else draw_text_utf8(hdc, "—", pad, Colors::Muted, th.font_body_bold, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else if (c == 9) {
            draw_text_utf8(hdc, p.missing_count > 0 ? ("缺 " + std::to_string(p.missing_count)) : "0", pad,
                p.missing_count > 0 ? Colors::WarningInk : Colors::Ink, p.missing_count > 0 ? th.font_body_bold : th.font_body, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else if (c == 10) {
            draw_text_utf8(hdc, p.location.empty() ? "—" : p.location, pad, p.location.empty() ? Colors::Muted : Colors::Ink, th.font_small);
        } else if (c == 11) {
            draw_text_utf8(hdc, p.note, pad, Colors::Muted, th.font_small, DT_LEFT | DT_VCENTER | DT_WORDBREAK);
        }
    };
    im.prod_state.on_select = [this](int) { impl_->update_selected_summary(); };
    im.prod_state.on_cell_click = [this](int r, int c) {
        if (c == 0 && r >= 0 && static_cast<size_t>(r) < impl_->products.size()) impl_->open_photo_or_pick(impl_->products[static_cast<size_t>(r)]);
    };
    im.prod_state.on_cell_dblclick = [this](int r, int) {
        if (r >= 0 && static_cast<size_t>(r) < impl_->products.size()) {
            if (Dialogs::product_detail(hwnd_, *service_, impl_->products[static_cast<size_t>(r)])) impl_->refresh_products();
        }
    };
    im.prod_state.on_sort = [this](int col, bool asc) {
        auto& ps = impl_->products;
        std::sort(ps.begin(), ps.end(), [&](const Product& a, const Product& b) {
            int cmp = 0;
            switch (col) {
                case 1: cmp = a.type_text().compare(b.type_text()); break;
                case 2: cmp = a.short_title().compare(b.short_title()); break;
                case 3: cmp = a.color.value_or("").compare(b.color.value_or("")); break;
                case 4: cmp = a.material_code.value_or("").compare(b.material_code.value_or("")); break;
                case 5: cmp = (a.warehouse < b.warehouse) ? -1 : (a.warehouse > b.warehouse ? 1 : 0); break;
                case 6: cmp = (a.store < b.store) ? -1 : (a.store > b.store ? 1 : 0); break;
                case 7: case 8: cmp = (a.total() < b.total()) ? -1 : (a.total() > b.total() ? 1 : 0); break;
                case 9: cmp = (a.missing_count < b.missing_count) ? -1 : (a.missing_count > b.missing_count ? 1 : 0); break;
                case 10: cmp = a.location.compare(b.location); break;
                default: cmp = a.note.compare(b.note); break;
            }
            return asc ? (cmp < 0) : (cmp > 0);
        });
        vgrid_refresh(impl_->prod_grid);
    };
    im.prod_grid = create_virtual_grid(hwnd_, 300, &im.prod_state, hinst);

    im.btn_edit_detail = create_flat_btn(hwnd_, 401, "改详情", BtnVariant::Secondary, hinst);
    im.btn_missing = create_flat_btn(hwnd_, 402, "缺件标记", BtnVariant::Secondary, hinst);
    im.btn_pick_photo = create_flat_btn(hwnd_, 403, "添加照片", BtnVariant::Secondary, hinst);
    im.btn_view_photo = create_flat_btn(hwnd_, 404, "查看大图", BtnVariant::Ghost, hinst);

    im.btn_empty_photo = create_flat_btn(hwnd_, 451, "拍照进货", BtnVariant::Success, hinst);
    im.btn_empty_buy = create_flat_btn(hwnd_, 452, "自己填单进货", BtnVariant::Primary, hinst);
    im.btn_empty_new = create_flat_btn(hwnd_, 453, "先建货品", BtnVariant::Secondary, hinst);
    im.btn_empty_sample = create_flat_btn(hwnd_, 454, "放入示例假货练手", BtnVariant::Secondary, hinst);

    // Tab 1 controls
    im.btn_p_today = create_flat_btn(hwnd_, 501, "今天", BtnVariant::ChoiceActive, hinst);
    im.btn_p_yest = create_flat_btn(hwnd_, 502, "昨天", BtnVariant::Choice, hinst);
    im.btn_p_7d = create_flat_btn(hwnd_, 503, "近7天", BtnVariant::Choice, hinst);
    im.btn_p_30d = create_flat_btn(hwnd_, 504, "近30天", BtnVariant::Choice, hinst);
    im.cb_older = create_combo(hwnd_, 505, hinst);
    SendMessageW(im.cb_older, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"更早的…"));
    for (const auto& op : im.older_presets) {
        SendMessageW(im.cb_older, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(utf8_to_wide(op.label).c_str()));
    }
    SendMessageW(im.cb_older, CB_SETCURSEL, 0, 0);
    im.chk_inc_adj = create_checkbox(hwnd_, 506, "含调拨和盘点", false, hinst);
    im.dp_start = CreateWindowExW(0, DATETIMEPICK_CLASSW, L"", WS_CHILD | DTS_SHORTDATEFORMAT, 0, 0, 140, 34, hwnd_, reinterpret_cast<HMENU>(507), hinst, nullptr);
    im.dp_end = CreateWindowExW(0, DATETIMEPICK_CLASSW, L"", WS_CHILD | DTS_SHORTDATEFORMAT, 0, 0, 140, 34, hwnd_, reinterpret_cast<HMENU>(508), hinst, nullptr);
    SendMessageW(im.dp_start, WM_SETFONT, reinterpret_cast<WPARAM>(t.font_body), TRUE);
    SendMessageW(im.dp_end, WM_SETFONT, reinterpret_cast<WPARAM>(t.font_body), TRUE);
    auto set_dp = [](HWND dp, DateOnly d) { SYSTEMTIME st{}; st.wYear = static_cast<WORD>(d.year); st.wMonth = static_cast<WORD>(d.month); st.wDay = static_cast<WORD>(d.day); SendMessageW(dp, DTM_SETSYSTEMTIME, GDT_VALID, reinterpret_cast<LPARAM>(&st)); };
    set_dp(im.dp_start, local_today().add_days(-59));
    set_dp(im.dp_end, local_today());

    im.btn_ch_all = create_flat_btn(hwnd_, 511, "全部", BtnVariant::ChoiceActive, hinst);
    im.btn_ch_buy = create_flat_btn(hwnd_, 512, "进货", BtnVariant::Choice, hinst);
    im.btn_ch_ret = create_flat_btn(hwnd_, 513, "零售", BtnVariant::Choice, hinst);
    im.btn_ch_wh = create_flat_btn(hwnd_, 514, "批发", BtnVariant::Choice, hinst);
    im.cb_township = create_combo(hwnd_, 515, hinst);
    im.btn_clear_tw = create_flat_btn(hwnd_, 516, "清除", BtnVariant::Ghost, hinst);

    im.ed_qsearch = create_edit(hwnd_, 521, "", hinst, "搜俗名、型号、颜色、编码、乡镇或门店名");
    im.btn_qclear = create_flat_btn(hwnd_, 522, "清空", BtnVariant::Ghost, hinst);
    im.btn_qrefresh = create_flat_btn(hwnd_, 523, "刷新查询", BtnVariant::Primary, hinst);
    im.btn_qvoid = create_flat_btn(hwnd_, 524, "作废选中单据", BtnVariant::SoftDanger, hinst);

    im.doc_state.columns = {
        {"时间", 104, false, DT_LEFT},
        {"进出", 68, false, DT_CENTER},
        {"货品摘要与预览", 3, true, DT_LEFT},
        {"数量", 74, false, DT_RIGHT}
    };
    im.doc_state.row_height = 68;
    im.doc_state.draw_cell = [this](HDC hdc, int r, int c, const RECT& cell, bool, bool) {
        if (r < 0 || static_cast<size_t>(r) >= impl_->doc_items.size()) return;
        const auto& d = impl_->doc_items[static_cast<size_t>(r)];
        auto& th = app_theme();
        RECT pad{cell.left + th.sx(6), cell.top, cell.right - th.sx(6), cell.bottom};
        if (c == 0) draw_text_utf8(hdc, d.time_text, pad, Colors::Muted, th.font_small);
        else if (c == 1) {
            COLORREF bg, fg; draw_tag_colors(d.tag_kind, bg, fg);
            draw_pill(hdc, {cell.left + th.sx(6), cell.top + th.sx(20), cell.right - th.sx(6), cell.bottom - th.sx(20)}, d.tag_text, bg, fg, th.font_badge);
        } else if (c == 2) {
            draw_text_utf8(hdc, d.product_text, {pad.left, pad.top + th.sx(6), pad.right, pad.top + th.sx(28)}, d.is_voided ? Colors::Muted : Colors::Ink, th.font_body_bold);
            draw_text_utf8(hdc, d.preview_text, {pad.left, pad.top + th.sx(28), pad.right, pad.top + th.sx(46)}, Colors::Muted, th.font_small);
            draw_text_utf8(hdc, d.sub_text, {pad.left, pad.top + th.sx(46), pad.right, pad.bottom - th.sx(2)}, Colors::Muted, th.font_small);
        } else {
            COLORREF col = d.qty_sign == "Positive" ? Colors::SuccessInk : (d.qty_sign == "Negative" ? Colors::SaleBlueInk : Colors::Ink);
            draw_text_utf8(hdc, d.qty_text, pad, col, th.font_num, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        }
    };
    im.doc_state.on_select = [this](int r) {
        impl_->selected_doc_idx = r;
        impl_->rebuild_detail_lines();
        if (r >= 0 && impl_->right_mode != "Township") impl_->right_mode = "Detail";
        impl_->refresh_right_pane();
        bool can_v = (r >= 0 && static_cast<size_t>(r) < impl_->doc_items.size() &&
                      DocumentDisplay::can_void(impl_->doc_items[static_cast<size_t>(r)].record.kind, impl_->doc_items[static_cast<size_t>(r)].record.status));
        EnableWindow(impl_->btn_qvoid, can_v);
    };
    im.doc_grid = create_virtual_grid(hwnd_, 530, &im.doc_state, hinst);

    im.btn_rm_detail = create_flat_btn(hwnd_, 541, "这张单明细", BtnVariant::Choice, hinst);
    im.btn_rm_summary = create_flat_btn(hwnd_, 542, "期间分类汇总", BtnVariant::ChoiceActive, hinst);
    im.btn_rm_township = create_flat_btn(hwnd_, 543, "按乡镇汇总", BtnVariant::Choice, hinst);
    im.btn_doc_wechat = create_flat_btn(hwnd_, 544, "复制发货清单", BtnVariant::Wholesale, hinst);
    im.btn_doc_photo = create_flat_btn(hwnd_, 545, "查看原单照片", BtnVariant::Secondary, hinst);

    im.right_state.columns = {{"项目", 3, true, DT_LEFT}, {"数量 / 统计", 120, false, DT_RIGHT}};
    im.right_state.row_height = 54;
    im.right_state.draw_cell = [this](HDC hdc, int r, int c, const RECT& cell, bool, bool) {
        auto& th = app_theme();
        RECT pad{cell.left + th.sx(8), cell.top, cell.right - th.sx(8), cell.bottom};
        if (impl_->right_mode == "Detail") {
            if (r < 0 || static_cast<size_t>(r) >= impl_->detail_lines.size()) return;
            const auto& dl = impl_->detail_lines[static_cast<size_t>(r)];
            if (c == 0) {
                draw_text_utf8(hdc, "[" + dl.type_text + "] " + dl.title, {pad.left, pad.top + th.sx(6), pad.right, pad.top + th.sx(28)}, Colors::Ink, th.font_body_bold);
                draw_text_utf8(hdc, dl.detail, {pad.left, pad.top + th.sx(28), pad.right, pad.bottom - th.sx(4)}, Colors::Muted, th.font_small);
            } else {
                COLORREF col = dl.qty_sign == "Positive" ? Colors::SuccessInk : (dl.qty_sign == "Negative" ? Colors::SaleBlueInk : Colors::Ink);
                draw_text_utf8(hdc, dl.qty_text, pad, col, th.font_num, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
            }
        } else if (impl_->right_mode == "Summary") {
            if (r < 0 || static_cast<size_t>(r) >= impl_->summary_items.size()) return;
            const auto& si = impl_->summary_items[static_cast<size_t>(r)];
            if (c == 0) {
                draw_text_utf8(hdc, "[" + si.tag_text + "] " + si.name, {pad.left, pad.top + th.sx(6), pad.right, pad.top + th.sx(28)}, Colors::Ink, th.font_body_bold);
                draw_text_utf8(hdc, si.detail + (si.color_text != "—" ? (" · " + si.color_text) : ""), {pad.left, pad.top + th.sx(28), pad.right, pad.bottom - th.sx(4)}, Colors::Muted, th.font_small);
            } else {
                COLORREF col = si.qty_sign == "Positive" ? Colors::SuccessInk : Colors::SaleBlueInk;
                draw_text_utf8(hdc, si.qty_text, pad, col, th.font_num, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
            }
        } else {
            if (r < 0 || static_cast<size_t>(r) >= impl_->township_rows.size()) return;
            const auto& tr = impl_->township_rows[static_cast<size_t>(r)];
            if (c == 0) {
                draw_text_utf8(hdc, tr.title, {pad.left, pad.top + th.sx(6), pad.right, pad.top + th.sx(28)},
                    tr.is_township ? Colors::WholesaleInk : Colors::Ink, tr.is_township ? th.font_ui_bold : th.font_body_bold);
                draw_text_utf8(hdc, tr.summary, {pad.left, pad.top + th.sx(28), pad.right, pad.bottom - th.sx(4)}, Colors::Muted, th.font_small);
            } else {
                draw_text_utf8(hdc, tr.meta, pad, tr.is_township ? Colors::Accent : Colors::Muted, th.font_small, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
            }
        }
    };
    im.right_state.on_cell_dblclick = [this](int r, int) {
        if (impl_->right_mode == "Township" && r >= 0 && static_cast<size_t>(r) < impl_->township_rows.size()) {
            const auto& tr = impl_->township_rows[static_cast<size_t>(r)];
            if (tr.is_township && !tr.township.empty()) {
                impl_->channel_key = "Wholesale";
                impl_->township_filter = tr.township;
                impl_->run_query();
            }
        }
    };
    im.right_grid = create_virtual_grid(hwnd_, 550, &im.right_state, hinst);

    sort_listener_id_ = UiSettings::add_sort_listener([this](bool allow) {
        if (hwnd_ && IsWindow(hwnd_)) {
            impl_->prod_state.allow_sort = allow;
            if (!allow) impl_->prod_state.sort_col = -1;
            InvalidateRect(impl_->prod_grid, nullptr, FALSE);
        }
    });

    im.refresh_products();
    im.show_tab(0);
    RECT cr{}; GetClientRect(hwnd_, &cr);
    SendMessageW(hwnd_, WM_SIZE, 0, MAKELPARAM(cr.right, cr.bottom));

    ShowWindow(hwnd_, show_cmd);
    UpdateWindow(hwnd_);

    // Defer startup integrity check, retention maintenance, and daily auto-backup until after first paint
    PostMessageW(hwnd_, WM_APP + 2, 0, 0);

    return true;
}

LRESULT CALLBACK MainWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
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
        case WM_APP + 2: {
            if (!self) return 0;
            if (!self->impl_->com_initialized) {
                CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                self->impl_->com_initialized = true;
            }
            try {
                self->service_->maintain();
                auto data_dir = self->service_->data_directory();
                std::thread([data_dir]() {
                    try {
                        StockService bg(data_dir);
                        bg.auto_backup_if_due(14);
                    } catch (...) {}
                }).detach();
            } catch (const BusinessException& ex) {
                show_warn(hwnd, ex.what(), "打不开库存");
                DestroyWindow(hwnd);
            } catch (const std::exception&) {
                show_warn(hwnd, "打不开库存数据，请关掉其他占用窗口后再试；如果还是打不开，请联系儿子查看。", "打不开库存");
                DestroyWindow(hwnd);
            }
            return 0;
        }
        case WM_TIMER:
            if (wp == kUndoTimerId && self) {
                KillTimer(hwnd, kUndoTimerId);
                self->impl_->undo_banner_visible = false;
                RECT cr{}; GetClientRect(hwnd, &cr);
                SendMessageW(hwnd, WM_SIZE, 0, MAKELPARAM(cr.right, cr.bottom));
            }
            return 0;
        case WM_LBUTTONDOWN: {
            if (self && self->impl_->active_tab == 0) {
                POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                if (PtInRect(&self->impl_->selected_photo_rect, pt)) {
                    if (const auto* p = self->impl_->selected_product()) self->impl_->open_photo_or_pick(*p);
                }
            }
            return 0;
        }
        case WM_NOTIFY: {
            auto* nm = reinterpret_cast<NMHDR*>(lp);
            if (self && (nm->idFrom == 507 || nm->idFrom == 508) && nm->code == DTN_DATETIMECHANGE) {
                if (self->impl_->selected_preset == DatePreset::Custom) self->impl_->run_query();
            }
            return 0;
        }
        case WM_SIZE: {
            if (!self || !self->impl_) return 0;
            auto& im = *self->impl_;
            auto& t = app_theme();
            int cw = LOWORD(lp), ch = HIWORD(lp);

            MoveWindow(im.btn_tab0, 0, 0, t.sx(136), t.sx(44), TRUE);
            MoveWindow(im.btn_tab1, t.sx(136), 0, t.sx(112), t.sx(44), TRUE);

            // Tab 0 layout
            int pad = t.sx(14);
            int inner_w = cw - pad * 2;
            MoveWindow(im.ed_search, pad + t.sx(82), t.sx(66), inner_w - t.sx(564), t.sx(40), TRUE);
            MoveWindow(im.btn_clear_search, pad + t.sx(82) + inner_w - t.sx(564) - t.sx(64), t.sx(68), t.sx(60), t.sx(36), TRUE);
            MoveWindow(im.chk_low, cw - pad - t.sx(464), t.sx(72), t.sx(150), t.sx(28), TRUE);
            MoveWindow(im.btn_sell, cw - pad - t.sx(304), t.sx(66), t.sx(140), t.sx(40), TRUE);
            MoveWindow(im.btn_undo, cw - pad - t.sx(156), t.sx(66), t.sx(144), t.sx(40), TRUE);

            int bar_y = t.sx(154);
            int bx = pad + t.sx(12);
            MoveWindow(im.btn_photo_buy, bx, bar_y, t.sx(108), t.sx(38), TRUE); bx += t.sx(116);
            MoveWindow(im.btn_wholesale, bx, bar_y, t.sx(108), t.sx(38), TRUE); bx += t.sx(116);
            MoveWindow(im.btn_retail_sale, bx, bar_y, t.sx(104), t.sx(38), TRUE); bx += t.sx(120);
            MoveWindow(im.btn_buy, bx, bar_y, t.sx(96), t.sx(38), TRUE); bx += t.sx(102);
            MoveWindow(im.btn_transfer, bx, bar_y, t.sx(68), t.sx(38), TRUE); bx += t.sx(74);
            MoveWindow(im.btn_adjust, bx, bar_y, t.sx(68), t.sx(38), TRUE); bx += t.sx(84);
            MoveWindow(im.btn_new_menu, bx, bar_y, t.sx(118), t.sx(38), TRUE);
            MoveWindow(im.btn_settings, cw - pad - t.sx(104), bar_y, t.sx(94), t.sx(38), TRUE);
            MoveWindow(im.btn_void, cw - pad - t.sx(208), bar_y, t.sx(96), t.sx(38), TRUE);

            int grid_top = t.sx(im.undo_banner_visible ? 250 : 210);
            int bot_h = t.sx(114);
            MoveWindow(im.prod_grid, pad, grid_top, inner_w, std::max(80, ch - grid_top - bot_h - pad), TRUE);

            int ex = cw / 2 - t.sx(240), ey = grid_top + t.sx(90);
            MoveWindow(im.btn_empty_photo, ex, ey, t.sx(150), t.sx(48), TRUE);
            MoveWindow(im.btn_empty_buy, ex + t.sx(165), ey, t.sx(150), t.sx(48), TRUE);
            MoveWindow(im.btn_empty_new, ex + t.sx(330), ey, t.sx(150), t.sx(48), TRUE);
            MoveWindow(im.btn_empty_sample, ex + t.sx(145), ey + t.sx(66), t.sx(190), t.sx(40), TRUE);

            int by = ch - bot_h - pad / 2;
            im.selected_photo_rect = {pad + t.sx(12), by + t.sx(10), pad + t.sx(152), by + bot_h - t.sx(10)};
            MoveWindow(im.btn_edit_detail, cw - pad - t.sx(384), by + t.sx(12), t.sx(86), t.sx(36), TRUE);
            MoveWindow(im.btn_missing, cw - pad - t.sx(290), by + t.sx(12), t.sx(92), t.sx(36), TRUE);
            MoveWindow(im.btn_pick_photo, cw - pad - t.sx(190), by + t.sx(12), t.sx(100), t.sx(36), TRUE);
            MoveWindow(im.btn_view_photo, cw - pad - t.sx(84), by + t.sx(12), t.sx(74), t.sx(36), TRUE);

            // Tab 1 layout
            int ty = t.sx(64);
            MoveWindow(im.btn_p_today, pad + t.sx(92), ty, t.sx(72), t.sx(36), TRUE);
            MoveWindow(im.btn_p_yest, pad + t.sx(172), ty, t.sx(72), t.sx(36), TRUE);
            MoveWindow(im.btn_p_7d, pad + t.sx(252), ty, t.sx(82), t.sx(36), TRUE);
            MoveWindow(im.btn_p_30d, pad + t.sx(342), ty, t.sx(86), t.sx(36), TRUE);
            MoveWindow(im.cb_older, pad + t.sx(438), ty + t.sx(2), t.sx(160), t.sx(240), TRUE);
            MoveWindow(im.chk_inc_adj, cw - pad - t.sx(144), ty + t.sx(6), t.sx(132), t.sx(26), TRUE);
            MoveWindow(im.dp_start, pad + t.sx(92), ty + t.sx(42), t.sx(150), t.sx(32), TRUE);
            MoveWindow(im.dp_end, pad + t.sx(274), ty + t.sx(42), t.sx(150), t.sx(32), TRUE);

            int cy = t.sx(im.selected_preset == DatePreset::Custom ? 148 : 110);
            MoveWindow(im.btn_ch_all, pad + t.sx(92), cy, t.sx(72), t.sx(36), TRUE);
            MoveWindow(im.btn_ch_buy, pad + t.sx(172), cy, t.sx(72), t.sx(36), TRUE);
            MoveWindow(im.btn_ch_ret, pad + t.sx(252), cy, t.sx(72), t.sx(36), TRUE);
            MoveWindow(im.btn_ch_wh, pad + t.sx(332), cy, t.sx(72), t.sx(36), TRUE);
            MoveWindow(im.cb_township, pad + t.sx(420), cy + t.sx(2), t.sx(190), t.sx(240), TRUE);
            MoveWindow(im.btn_clear_tw, pad + t.sx(618), cy, t.sx(64), t.sx(36), TRUE);

            int sy = cy + t.sx(46);
            MoveWindow(im.ed_qsearch, pad + t.sx(12), sy, inner_w - t.sx(290), t.sx(38), TRUE);
            MoveWindow(im.btn_qclear, pad + t.sx(12) + inner_w - t.sx(290) - t.sx(62), sy + t.sx(2), t.sx(58), t.sx(34), TRUE);
            MoveWindow(im.btn_qrefresh, cw - pad - t.sx(264), sy, t.sx(112), t.sx(38), TRUE);
            MoveWindow(im.btn_qvoid, cw - pad - t.sx(144), sy, t.sx(132), t.sx(38), TRUE);

            int qgrid_top = sy + t.sx(54);
            int split = cw * 58 / 100;
            MoveWindow(im.doc_grid, pad, qgrid_top, split - pad - t.sx(6), ch - qgrid_top - t.sx(42), TRUE);
            int rx = split + t.sx(6), rw = cw - pad - rx;
            MoveWindow(im.btn_rm_detail, rx, qgrid_top, t.sx(112), t.sx(36), TRUE);
            MoveWindow(im.btn_rm_summary, rx + t.sx(118), qgrid_top, t.sx(124), t.sx(36), TRUE);
            MoveWindow(im.btn_rm_township, rx + t.sx(248), qgrid_top, t.sx(112), t.sx(36), TRUE);
            MoveWindow(im.btn_doc_wechat, rx, qgrid_top + t.sx(42), t.sx(128), t.sx(34), TRUE);
            MoveWindow(im.btn_doc_photo, rx + t.sx(136), qgrid_top + t.sx(42), t.sx(128), t.sx(34), TRUE);
            int rg_y = qgrid_top + t.sx(im.right_mode == "Detail" ? 82 : 44);
            MoveWindow(im.right_grid, rx, rg_y, rw, ch - rg_y - t.sx(42), TRUE);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps; DoubleBuffer db(hwnd, ps);
            auto& t = app_theme();
            FillRect(db.hdc, &db.rc, t.br_page);
            if (!self || !self->impl_) return 0;
            auto& im = *self->impl_;
            int cw = db.rc.right, ch = db.rc.bottom;
            int pad = t.sx(14);
            // Tab bar divider
            HPEN pen = CreatePen(PS_SOLID, 1, Colors::Line);
            HGDIOBJ op = SelectObject(db.hdc, pen);
            MoveToEx(db.hdc, 0, t.sx(44), nullptr); LineTo(db.hdc, cw, t.sx(44));
            SelectObject(db.hdc, op); DeleteObject(pen);

            if (im.active_tab == 0) {
                fill_round_rect(db.hdc, {pad, t.sx(56), cw - pad, t.sx(138)}, t.sx(10), Colors::Surface, Colors::Line, 1);
                draw_text_utf8(db.hdc, "搜货品：", {pad + t.sx(12), t.sx(66), pad + t.sx(82), t.sx(106)}, Colors::Ink, t.font_body_bold);
                draw_text_utf8(db.hdc, im.current_selected_text, {pad + t.sx(12), t.sx(110), cw - pad - t.sx(12), t.sx(134)}, Colors::Accent, t.font_body_bold);
                fill_round_rect(db.hdc, {pad, t.sx(146), cw - pad, t.sx(200)}, t.sx(10), Colors::Surface, Colors::Line, 1);
                if (im.undo_banner_visible) {
                    fill_round_rect(db.hdc, {pad, t.sx(206), cw - pad, t.sx(242)}, t.sx(8), Colors::SuccessSurface, Colors::Success, 1);
                    draw_text_utf8(db.hdc, im.undo_banner_text, {pad + t.sx(14), t.sx(206), cw - pad - t.sx(14), t.sx(242)}, Colors::SuccessInk, t.font_body_bold);
                }
                if (im.is_empty_library) {
                    RECT ec{pad, t.sx(210), cw - pad, ch - t.sx(130)};
                    fill_round_rect(db.hdc, ec, t.sx(10), Colors::Surface, Colors::Line, 1);
                    draw_text_utf8(db.hdc, "欢迎使用本地库存管理 — 先选一种方式开始记账：", {ec.left, ec.top + t.sx(38), ec.right, ec.top + t.sx(76)}, Colors::Ink, t.font_title, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                }
                int bot_h = t.sx(114), by = ch - bot_h - pad / 2;
                fill_round_rect(db.hdc, {pad, by, cw - pad, by + bot_h}, t.sx(10), Colors::SubtleSurface, Colors::Line, 1);
                fill_round_rect(db.hdc, im.selected_photo_rect, t.sx(6), Colors::Surface, Colors::Line, 1);
                if (im.selected_photo.has_image()) {
                    draw_image_fit(db.hdc, *im.selected_photo.image, {im.selected_photo_rect.left + 2, im.selected_photo_rect.top + 2, im.selected_photo_rect.right - 2, im.selected_photo_rect.bottom - 2}, t.sx(4));
                } else {
                    draw_text_utf8(db.hdc, im.selected_photo.short_label, im.selected_photo_rect, Colors::Muted, t.font_small, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                }
                int tx = im.selected_photo_rect.right + t.sx(14);
                int tr = cw - pad - t.sx(400);
                draw_text_utf8(db.hdc, im.selected_summary_text, {tx, by + t.sx(12), tr, by + t.sx(36)}, Colors::Ink, t.font_body_bold);
                if (!im.selected_recent_text.empty()) draw_text_utf8(db.hdc, im.selected_recent_text, {tx, by + t.sx(38), cw - pad - t.sx(14), by + t.sx(60)}, Colors::Muted, t.font_small);
                if (!im.selected_photo_hint.empty()) draw_text_utf8(db.hdc, im.selected_photo_hint, {tx, by + t.sx(60), cw - pad - t.sx(14), by + t.sx(80)}, Colors::WarningInk, t.font_small);
                draw_text_utf8(db.hdc, im.status_text, {tx, by + t.sx(82), cw - pad - t.sx(14), by + bot_h - t.sx(8)}, Colors::Accent, t.font_body_bold);
            } else {
                int cy = t.sx(im.selected_preset == DatePreset::Custom ? 148 : 110);
                int sy = cy + t.sx(46);
                fill_round_rect(db.hdc, {pad, t.sx(54), cw - pad, sy + t.sx(46)}, t.sx(10), Colors::Surface, Colors::Line, 1);
                draw_text_utf8(db.hdc, "时间范围：", {pad + t.sx(12), t.sx(64), pad + t.sx(92), t.sx(100)}, Colors::Ink, t.font_body_bold);
                draw_text_utf8(db.hdc, "单据类型：", {pad + t.sx(12), cy, pad + t.sx(92), cy + t.sx(36)}, Colors::Ink, t.font_body_bold);
                if (!im.query_date_range_text.empty()) {
                    draw_pill(db.hdc, {pad + t.sx(608), t.sx(66), pad + t.sx(866), t.sx(96)}, im.query_date_range_text, Colors::HoverSurface, Colors::Accent, t.font_small);
                }
                draw_text_utf8(db.hdc, im.query_status_text, {pad + t.sx(6), ch - t.sx(32), cw - pad, ch - t.sx(8)}, Colors::Accent, t.font_body_bold);
            }
            return 0;
        }
        case WM_COMMAND: {
            if (!self || !self->impl_) return 0;
            auto& im = *self->impl_;
            int id = LOWORD(wp), code = HIWORD(wp);
            if (id == 10) im.show_tab(0);
            else if (id == 11) im.show_tab(1);
            else if (id == 101 && code == EN_CHANGE) im.refresh_products();
            else if (id == 102) { set_window_text_utf8(im.ed_search, ""); }
            else if (id == 103) im.refresh_products();
            else if (id == 104) im.sell_one();
            else if (id == 105) im.undo_last();
            else if (id == 201 || id == 451) {
                if (im.photo_win) im.photo_win->show_and_activate();
                else {
                    im.photo_win = std::make_unique<PhotoPurchaseWindow>(*self->service_, [self](bool committed) {
                        self->impl_->photo_win.reset();
                        if (committed) { self->impl_->refresh_products(); if (self->impl_->active_tab == 1) self->impl_->run_query(); }
                    });
                    im.photo_win->show_and_activate();
                }
            } else if (id == 202) {
                if (im.wholesale_win) im.wholesale_win->show_and_activate();
                else {
                    im.wholesale_win = std::make_unique<WholesaleOrderWindow>(*self->service_, im.selected_product(), [self](bool committed) {
                        self->impl_->wholesale_win.reset();
                        if (committed) { self->impl_->refresh_products(); if (self->impl_->active_tab == 1) self->impl_->run_query(); }
                    });
                    im.wholesale_win->show_and_activate();
                }
            } else if (id == 203) {
                if (const auto* p = im.selected_product()) {
                    std::string warn;
                    if (Dialogs::sale(hwnd, *self->service_, *p, &warn)) {
                        im.refresh_products();
                        if (!warn.empty()) im.status_text = warn;
                    }
                } else show_info(hwnd, "还没选货，先在表格里点一行货品。");
            } else if (id == 204) {
                if (const auto* p = im.selected_product()) { if (Dialogs::purchase(hwnd, *self->service_, *p)) im.refresh_products(); }
                else show_info(hwnd, "还没选货，先在表格里点一行货品。");
            } else if (id == 205) {
                if (const auto* p = im.selected_product()) { if (Dialogs::transfer(hwnd, *self->service_, *p)) im.refresh_products(); }
                else show_info(hwnd, "还没选货，先在表格里点一行货品。");
            } else if (id == 206) {
                if (const auto* p = im.selected_product()) { if (Dialogs::adjust(hwnd, *self->service_, *p)) im.refresh_products(); }
                else show_info(hwnd, "还没选货，先在表格里点一行货品。");
            } else if (id == 207) {
                HMENU menu = CreatePopupMenu();
                AppendMenuW(menu, MF_STRING, 461, L"新建货品（成车 / 电池 / 充电器 / 正式配件）");
                AppendMenuW(menu, MF_STRING, 462, L"零散配件建档（只填名字与适配车型）");
                RECT br{}; GetWindowRect(im.btn_new_menu, &br);
                TrackPopupMenu(menu, TPM_LEFTALIGN | TPM_TOPALIGN, br.left, br.bottom, 0, hwnd, nullptr);
                DestroyMenu(menu);
            } else if (id == 461) { if (Dialogs::new_product(hwnd, *self->service_)) im.refresh_products(); }
            else if (id == 462) { if (Dialogs::new_accessory(hwnd, *self->service_)) im.refresh_products(); }
            else if (id == 452) { if (Dialogs::new_product(hwnd, *self->service_, "自己填单进货", "1")) im.refresh_products(); }
            else if (id == 453) { if (Dialogs::new_product(hwnd, *self->service_, "先建货品（只录名字规格）", "0")) im.refresh_products(); }
            else if (id == 454) { self->service_->seed_sample_data(); im.refresh_products(); }
            else if (id == 208) { if (Dialogs::void_recent(hwnd, *self->service_)) { im.refresh_products(); if (im.active_tab == 1) im.run_query(); } }
            else if (id == 209) {
                if (im.settings_win) im.settings_win->show_and_activate();
                else {
                    im.settings_win = std::make_unique<SettingsWindow>(*self->service_, [self](bool changed) {
                        self->impl_->settings_win.reset();
                        if (changed) { ProductPhotoLoader::clear_cache(); self->impl_->refresh_products(); if (self->impl_->active_tab == 1) self->impl_->run_query(); }
                    });
                    im.settings_win->show_and_activate();
                }
            } else if (id == 401) { if (const auto* p = im.selected_product()) if (Dialogs::product_detail(hwnd, *self->service_, *p)) im.refresh_products(); }
            else if (id == 402) { if (const auto* p = im.selected_product()) if (Dialogs::missing_mark(hwnd, *self->service_, *p)) im.refresh_products(); }
            else if (id == 403) { if (const auto* p = im.selected_product()) if (Dialogs::pick_and_save_product_photo(hwnd, *self->service_, *p)) im.refresh_products(); }
            else if (id == 404) { if (const auto* p = im.selected_product()) im.open_photo_or_pick(*p); }
            else if (id >= 501 && id <= 504) {
                SendMessageW(im.cb_older, CB_SETCURSEL, 0, 0);
                im.selected_preset = (id == 501) ? DatePreset::Today : (id == 502 ? DatePreset::Yesterday : (id == 503 ? DatePreset::Last7Days : DatePreset::Last30Days));
                RECT cr{}; GetClientRect(hwnd, &cr); SendMessageW(hwnd, WM_SIZE, 0, MAKELPARAM(cr.right, cr.bottom));
                im.run_query();
            } else if (id == 505 && code == CBN_SELCHANGE) {
                int sel = static_cast<int>(SendMessageW(im.cb_older, CB_GETCURSEL, 0, 0));
                if (sel > 0 && static_cast<size_t>(sel - 1) < im.older_presets.size()) {
                    im.selected_preset = im.older_presets[static_cast<size_t>(sel - 1)].preset;
                    RECT cr{}; GetClientRect(hwnd, &cr); SendMessageW(hwnd, WM_SIZE, 0, MAKELPARAM(cr.right, cr.bottom));
                    im.run_query();
                }
            } else if (id == 506) im.run_query();
            else if (id >= 511 && id <= 514) {
                im.channel_key = (id == 511) ? "All" : (id == 512 ? "Purchase" : (id == 513 ? "Retail" : "Wholesale"));
                if (im.channel_key != "Wholesale") im.township_filter = "全部乡镇";
                im.run_query();
            } else if (id == 515 && code == CBN_SELCHANGE && !im.updating_combos) {
                int sel = static_cast<int>(SendMessageW(im.cb_township, CB_GETCURSEL, 0, 0));
                if (sel >= 0 && static_cast<size_t>(sel) < im.township_options.size()) {
                    im.township_filter = im.township_options[static_cast<size_t>(sel)];
                    im.run_query();
                }
            } else if (id == 516) { im.township_filter = "全部乡镇"; im.run_query(); }
            else if (id == 521 && code == EN_CHANGE) im.run_query();
            else if (id == 522) set_window_text_utf8(im.ed_qsearch, "");
            else if (id == 523) im.run_query();
            else if (id == 524 && im.selected_doc_idx >= 0 && static_cast<size_t>(im.selected_doc_idx) < im.doc_items.size()) {
                if (Dialogs::void_document(hwnd, *self->service_, im.doc_items[static_cast<size_t>(im.selected_doc_idx)].record)) {
                    im.refresh_products(); im.run_query();
                }
            } else if (id == 541) { im.right_mode = "Detail"; im.refresh_right_pane(); RECT cr{}; GetClientRect(hwnd, &cr); SendMessageW(hwnd, WM_SIZE, 0, MAKELPARAM(cr.right, cr.bottom)); }
            else if (id == 542) { im.right_mode = "Summary"; im.refresh_right_pane(); RECT cr{}; GetClientRect(hwnd, &cr); SendMessageW(hwnd, WM_SIZE, 0, MAKELPARAM(cr.right, cr.bottom)); }
            else if (id == 543) { im.right_mode = "Township"; im.refresh_right_pane(); RECT cr{}; GetClientRect(hwnd, &cr); SendMessageW(hwnd, WM_SIZE, 0, MAKELPARAM(cr.right, cr.bottom)); }
            else if (id == 544 && im.selected_doc_idx >= 0 && static_cast<size_t>(im.selected_doc_idx) < im.doc_items.size()) {
                std::string txt = DocumentDisplay::format_wholesale_wechat_text(im.doc_items[static_cast<size_t>(im.selected_doc_idx)].record, [&](int64_t pid) {
                    auto it = im.alias_cache.find(pid); return it != im.alias_cache.end() ? it->second : std::string{};
                });
                copy_to_clipboard_utf8(hwnd, txt);
                im.query_status_text = "已复制这张批发单的微信发货清单，去微信粘贴发送就行。";
                InvalidateRect(hwnd, nullptr, FALSE);
            } else if (id == 545 && im.selected_doc_idx >= 0 && static_cast<size_t>(im.selected_doc_idx) < im.doc_items.size()) {
                Dialogs::show_attachment_viewer(hwnd, *self->service_, im.doc_items[static_cast<size_t>(im.selected_doc_idx)].record);
            }
            return 0;
        }
        case WM_DESTROY: {
            if (self) {
                if (self->impl_->photo_win) self->impl_->photo_win->close();
                if (self->impl_->settings_win) self->impl_->settings_win->close();
                if (self->impl_->wholesale_win) self->impl_->wholesale_win->close();
            }
            if (self && self->impl_->com_initialized) {
                self->impl_->com_initialized = false;
                CoUninitialize();
            }
            PostQuitMessage(0);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace lsm::ui
