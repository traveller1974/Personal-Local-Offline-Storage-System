#include "ui/controls.h"
#include "core/utf8_util.h"

#include <commctrl.h>
#include <windowsx.h>
#include <algorithm>

namespace lsm::ui {

namespace {

constexpr const wchar_t* kBtnClass = L"LsmFlatBtn";
constexpr const wchar_t* kGridClass = L"LsmVirtualGrid";
bool g_registered = false;

struct BtnData {
    BtnVariant variant = BtnVariant::Secondary;
    bool hover = false;
    bool pressed = false;
    std::string text;
};

LRESULT CALLBACK FlatBtnProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* d = reinterpret_cast<BtnData*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_NCCREATE: {
            d = new BtnData();
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(d));
            return TRUE;
        }
        case WM_NCDESTROY:
            delete d;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            return 0;
        case WM_SETTEXT:
            if (d) d->text = wide_to_utf8(reinterpret_cast<const wchar_t*>(lp));
            InvalidateRect(hwnd, nullptr, FALSE);
            return TRUE;
        case WM_GETTEXTLENGTH:
            return d ? static_cast<LRESULT>(utf8_to_wide(d->text).size()) : 0;
        case WM_GETTEXT: {
            if (!d || !lp) return 0;
            std::wstring w = utf8_to_wide(d->text);
            size_t cap = static_cast<size_t>(wp);
            if (cap == 0) return 0;
            size_t copy = std::min(w.size(), cap - 1);
            std::memcpy(reinterpret_cast<wchar_t*>(lp), w.data(), copy * sizeof(wchar_t));
            reinterpret_cast<wchar_t*>(lp)[copy] = L'\0';
            return static_cast<LRESULT>(copy);
        }
        case WM_SETCURSOR:
            SetCursor(LoadCursorW(nullptr, IsWindowEnabled(hwnd) ? IDC_HAND : IDC_ARROW));
            return TRUE;
        case WM_MOUSEMOVE:
            if (d && !d->hover) {
                d->hover = true;
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_MOUSELEAVE:
            if (d) { d->hover = false; d->pressed = false; InvalidateRect(hwnd, nullptr, FALSE); }
            return 0;
        case WM_LBUTTONDOWN:
            if (d && IsWindowEnabled(hwnd)) {
                d->pressed = true;
                SetCapture(hwnd);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_LBUTTONUP:
            if (d && d->pressed) {
                d->pressed = false;
                ReleaseCapture();
                InvalidateRect(hwnd, nullptr, FALSE);
                RECT rc{}; GetClientRect(hwnd, &rc);
                POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                if (PtInRect(&rc, pt) && IsWindowEnabled(hwnd)) {
                    SendMessageW(GetParent(hwnd), WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(hwnd), BN_CLICKED), reinterpret_cast<LPARAM>(hwnd));
                }
            }
            return 0;
        case WM_ENABLE:
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            DoubleBuffer db(hwnd, ps);
            auto& t = app_theme();
            // Fill with parent background color for clean rounded corners
            COLORREF parent_bg = Colors::Surface;
            HWND par = GetParent(hwnd);
            if (par) {
                HBRUSH pb = reinterpret_cast<HBRUSH>(SendMessageW(par, WM_CTLCOLORSTATIC, reinterpret_cast<WPARAM>(db.hdc), reinterpret_cast<LPARAM>(hwnd)));
                if (pb) FillRect(db.hdc, &db.rc, pb);
                else { HBRUSH fb = CreateSolidBrush(Colors::PageBg); FillRect(db.hdc, &db.rc, fb); DeleteObject(fb); }
            }
            (void)parent_bg;
            if (!d) return 0;

            bool en = IsWindowEnabled(hwnd) != FALSE;
            COLORREF bg = Colors::Surface, fg = Colors::Ink, brd = Colors::Line;
            HFONT font = t.font_body;
            int radius = t.sx(8);

            switch (d->variant) {
                case BtnVariant::Primary:
                    bg = d->hover ? Colors::AccentHover : Colors::Accent;
                    fg = Colors::White; brd = bg; font = t.font_body_bold; break;
                case BtnVariant::Success:
                    bg = d->hover ? Colors::SuccessHover : Colors::Success;
                    fg = Colors::White; brd = bg; font = t.font_body_bold; break;
                case BtnVariant::Wholesale:
                    bg = d->pressed ? RGB(0xDD, 0xD0, 0xFF) : (d->hover ? Colors::WholesaleHover : Colors::WholesaleBg);
                    fg = Colors::WholesaleInk; brd = d->hover ? RGB(0x7C, 0x3A, 0xED) : Colors::WholesaleBorder; font = t.font_body_bold; break;
                case BtnVariant::Ghost:
                    bg = d->pressed ? Colors::SelectedSurface : (d->hover ? Colors::HoverSurface : CLR_NONE);
                    fg = Colors::Ink; brd = d->hover ? Colors::HoverBorder : CLR_NONE; break;
                case BtnVariant::SoftDanger:
                    bg = d->pressed ? Colors::DangerSurface : (d->hover ? Colors::DangerSurface : Colors::SoftDangerBg);
                    fg = Colors::DangerInk; brd = d->hover ? Colors::DangerInk : Colors::SoftDangerBorder; font = t.font_body_bold; break;
                case BtnVariant::Danger:
                    bg = d->hover ? Colors::DangerHover : Colors::DangerInk;
                    fg = Colors::White; brd = bg; font = t.font_body_bold; break;
                case BtnVariant::Choice:
                    bg = d->pressed ? Colors::SelectedSurface : (d->hover ? Colors::HoverSurface : Colors::Surface);
                    fg = Colors::Ink; brd = d->hover ? Colors::Accent : Colors::Line; break;
                case BtnVariant::ChoiceActive:
                    bg = d->hover ? Colors::AccentHover : Colors::Accent;
                    fg = Colors::White; brd = bg; font = t.font_body_bold; break;
                case BtnVariant::TabActive:
                    bg = Colors::Surface; fg = Colors::Accent; brd = CLR_NONE; font = t.font_ui_bold; radius = 0; break;
                case BtnVariant::TabInactive:
                    bg = d->hover ? Colors::HoverSurface : Colors::PageBg; fg = Colors::Muted; brd = CLR_NONE; font = t.font_ui_bold; radius = 0; break;
                default: // Secondary
                    bg = d->pressed ? Colors::SelectedSurface : (d->hover ? Colors::HoverSurface : Colors::Surface);
                    fg = Colors::Ink; brd = d->hover ? Colors::Accent : Colors::Line; break;
            }
            if (!en) {
                bg = Colors::SubtleSurface;
                fg = RGB(0x94, 0xA3, 0xB8);
                brd = Colors::LineSoft;
            }
            fill_round_rect(db.hdc, db.rc, radius, bg, brd, 1);
            if (d->variant == BtnVariant::TabActive) {
                RECT bar{db.rc.left, db.rc.bottom - t.sx(3), db.rc.right, db.rc.bottom};
                HBRUSH ab = CreateSolidBrush(Colors::Accent);
                FillRect(db.hdc, &bar, ab);
                DeleteObject(ab);
            }
            draw_text_utf8(db.hdc, d->text, db.rc, fg, font, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------- VirtualGrid ----------

static std::vector<int> compute_col_widths(const VirtualGridState& st, int total_w, int dpi) {
    std::vector<int> w(st.columns.size(), 0);
    int fixed_sum = 0;
    int flex_sum = 0;
    for (size_t i = 0; i < st.columns.size(); ++i) {
        if (st.columns[i].flex) flex_sum += st.columns[i].width;
        else { w[i] = MulDiv(st.columns[i].width, dpi, 96); fixed_sum += w[i]; }
    }
    int rem = std::max(0, total_w - fixed_sum);
    if (flex_sum > 0) {
        int used = 0;
        int last_flex = -1;
        for (size_t i = 0; i < st.columns.size(); ++i) {
            if (st.columns[i].flex) {
                w[i] = MulDiv(rem, st.columns[i].width, flex_sum);
                used += w[i];
                last_flex = static_cast<int>(i);
            }
        }
        if (last_flex >= 0) w[last_flex] += (rem - used);
    }
    return w;
}

static void update_vgrid_scroll(HWND hwnd, VirtualGridState* st) {
    if (!st) return;
    RECT rc{}; GetClientRect(hwnd, &rc);
    int dpi = window_dpi(hwnd);
    int hh = MulDiv(st->header_height, dpi, 96);
    int rh = MulDiv(st->row_height, dpi, 96);
    int view_h = std::max<int>(0, (rc.bottom - rc.top) - hh);
    int total_h = st->row_count * rh;
    st->scroll_y = std::clamp(st->scroll_y, 0, std::max(0, total_h - view_h));

    SCROLLINFO si{};
    si.cbSize = sizeof(si);
    si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
    si.nMin = 0;
    si.nMax = std::max(0, total_h - 1);
    si.nPage = static_cast<UINT>(std::max(1, view_h));
    si.nPos = st->scroll_y;
    SetScrollInfo(hwnd, SB_VERT, &si, TRUE);
}

static bool hit_test_vgrid(HWND hwnd, VirtualGridState* st, POINT pt, bool& is_header, int& row_out, int& col_out) {
    is_header = false; row_out = -1; col_out = -1;
    if (!st) return false;
    RECT rc{}; GetClientRect(hwnd, &rc);
    int dpi = window_dpi(hwnd);
    int hh = MulDiv(st->header_height, dpi, 96);
    int rh = MulDiv(st->row_height, dpi, 96);
    auto widths = compute_col_widths(*st, rc.right - rc.left, dpi);
    int x = 0;
    for (size_t i = 0; i < widths.size(); ++i) {
        if (pt.x >= x && pt.x < x + widths[i]) { col_out = static_cast<int>(i); break; }
        x += widths[i];
    }
    if (pt.y < hh) { is_header = true; return col_out >= 0; }
    int r = (pt.y - hh + st->scroll_y) / std::max(1, rh);
    if (r >= 0 && r < st->row_count) { row_out = r; return true; }
    return false;
}

LRESULT CALLBACK VirtualGridProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<VirtualGridState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_NCCREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return TRUE;
        }
        case WM_SIZE:
            update_vgrid_scroll(hwnd, st);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_VSCROLL: {
            if (!st) return 0;
            SCROLLINFO si{sizeof(si), SIF_ALL};
            GetScrollInfo(hwnd, SB_VERT, &si);
            int dpi = window_dpi(hwnd);
            int rh = MulDiv(st->row_height, dpi, 96);
            int pos = si.nPos;
            switch (LOWORD(wp)) {
                case SB_LINEUP: pos -= rh; break;
                case SB_LINEDOWN: pos += rh; break;
                case SB_PAGEUP: pos -= static_cast<int>(si.nPage); break;
                case SB_PAGEDOWN: pos += static_cast<int>(si.nPage); break;
                case SB_THUMBTRACK:
                case SB_THUMBPOSITION: pos = si.nTrackPos; break;
                case SB_TOP: pos = 0; break;
                case SB_BOTTOM: pos = si.nMax; break;
            }
            st->scroll_y = pos;
            update_vgrid_scroll(hwnd, st);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_MOUSEWHEEL: {
            if (!st) return 0;
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            int dpi = window_dpi(hwnd);
            int rh = MulDiv(st->row_height, dpi, 96);
            st->scroll_y -= (delta / WHEEL_DELTA) * std::max(rh, 48);
            update_vgrid_scroll(hwnd, st);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (!st) return 0;
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            bool hdr = false; int r = -1, c = -1;
            hit_test_vgrid(hwnd, st, pt, hdr, r, c);
            if (r != st->hover_row) {
                st->hover_row = r;
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            if (st && st->hover_row != -1) { st->hover_row = -1; InvalidateRect(hwnd, nullptr, FALSE); }
            return 0;
        case WM_LBUTTONDOWN: {
            if (!st) return 0;
            SetFocus(hwnd);
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            bool hdr = false; int r = -1, c = -1;
            if (hit_test_vgrid(hwnd, st, pt, hdr, r, c)) {
                if (hdr) {
                    if (st->allow_sort && c >= 0 && st->on_sort) {
                        if (st->sort_col == c) st->sort_asc = !st->sort_asc;
                        else { st->sort_col = c; st->sort_asc = true; }
                        st->on_sort(c, st->sort_asc);
                        InvalidateRect(hwnd, nullptr, FALSE);
                    }
                } else if (r >= 0) {
                    bool sel_changed = (st->selected_row != r);
                    st->selected_row = r;
                    InvalidateRect(hwnd, nullptr, FALSE);
                    if (sel_changed && st->on_select) st->on_select(r);
                    if (c >= 0 && st->on_cell_click) st->on_cell_click(r, c);
                }
            }
            return 0;
        }
        case WM_LBUTTONDBLCLK: {
            if (!st) return 0;
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            bool hdr = false; int r = -1, c = -1;
            if (hit_test_vgrid(hwnd, st, pt, hdr, r, c) && !hdr && r >= 0) {
                st->selected_row = r;
                if (st->on_cell_dblclick) st->on_cell_dblclick(r, c);
            }
            return 0;
        }
        case WM_KEYDOWN: {
            if (!st || st->row_count <= 0) return 0;
            int next = st->selected_row;
            if (wp == VK_DOWN) next = std::min(st->row_count - 1, std::max(0, next + 1));
            else if (wp == VK_UP) next = std::max(0, next - 1);
            else if (wp == VK_HOME) next = 0;
            else if (wp == VK_END) next = st->row_count - 1;
            else return 0;
            if (next != st->selected_row) {
                st->selected_row = next;
                vgrid_ensure_visible(hwnd, next);
                if (st->on_select) st->on_select(next);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            DoubleBuffer db(hwnd, ps);
            auto& t = app_theme();
            HBRUSH bg_br = CreateSolidBrush(Colors::Surface);
            FillRect(db.hdc, &db.rc, bg_br);
            DeleteObject(bg_br);
            if (!st) return 0;

            int dpi = window_dpi(hwnd);
            int total_w = db.rc.right - db.rc.left;
            int total_h = db.rc.bottom - db.rc.top;
            int hh = MulDiv(st->header_height, dpi, 96);
            int rh = MulDiv(st->row_height, dpi, 96);
            auto widths = compute_col_widths(*st, total_w, dpi);

            // Header bar
            RECT hrc{0, 0, total_w, hh};
            HBRUSH hbr = CreateSolidBrush(Colors::SubtleSurface);
            FillRect(db.hdc, &hrc, hbr);
            DeleteObject(hbr);
            HPEN lpen = CreatePen(PS_SOLID, 1, Colors::Line);
            HGDIOBJ old_p = SelectObject(db.hdc, lpen);
            MoveToEx(db.hdc, 0, hh - 1, nullptr); LineTo(db.hdc, total_w, hh - 1);
            SelectObject(db.hdc, old_p);
            DeleteObject(lpen);

            int x = 0;
            for (size_t i = 0; i < st->columns.size(); ++i) {
                RECT crc{x + t.sx(8), 0, x + widths[i] - t.sx(6), hh};
                std::string hdr = st->columns[i].header;
                if (st->allow_sort && st->sort_col == static_cast<int>(i)) {
                    hdr += st->sort_asc ? " ▲" : " ▼";
                }
                draw_text_utf8(db.hdc, hdr, crc, Colors::Muted, t.font_body_bold, st->columns[i].align | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                x += widths[i];
            }

            // Visible rows only (true virtualization: fast even with 100k rows!)
            if (st->row_count > 0 && st->draw_cell) {
                int first_row = std::max(0, st->scroll_y / std::max(1, rh));
                int last_row = std::min(st->row_count - 1, (st->scroll_y + total_h - hh) / std::max(1, rh) + 1);
                HRGN clip = CreateRectRgn(0, hh, total_w, total_h);
                SelectClipRgn(db.hdc, clip);

                HPEN rpen = CreatePen(PS_SOLID, 1, Colors::LineSoft);
                for (int r = first_row; r <= last_row; ++r) {
                    int y = hh + r * rh - st->scroll_y;
                    RECT row_rc{0, y, total_w, y + rh};
                    bool sel = (r == st->selected_row);
                    bool hov = (r == st->hover_row);
                    COLORREF rbg = st->row_bg ? st->row_bg(r, sel)
                        : (sel ? Colors::SelectedSurface : (hov ? Colors::HoverSurface : ((r % 2) ? Colors::ZebraSurface : Colors::Surface)));
                    HBRUSH rbr = CreateSolidBrush(rbg);
                    FillRect(db.hdc, &row_rc, rbr);
                    DeleteObject(rbr);

                    if (sel) {
                        RECT bar{0, y, t.sx(4), y + rh};
                        HBRUSH ab = CreateSolidBrush(Colors::Accent);
                        FillRect(db.hdc, &bar, ab);
                        DeleteObject(ab);
                    }

                    int cx = 0;
                    for (size_t c = 0; c < st->columns.size(); ++c) {
                        RECT cell_rc{cx, y, cx + widths[c], y + rh - 1};
                        st->draw_cell(db.hdc, r, static_cast<int>(c), cell_rc, sel, hov);
                        cx += widths[c];
                    }

                    HGDIOBJ op = SelectObject(db.hdc, rpen);
                    MoveToEx(db.hdc, 0, y + rh - 1, nullptr); LineTo(db.hdc, total_w, y + rh - 1);
                    SelectObject(db.hdc, op);
                }
                DeleteObject(rpen);
                SelectClipRgn(db.hdc, nullptr);
                DeleteObject(clip);
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

void register_custom_controls(HINSTANCE hinst) {
    if (g_registered) return;
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = FlatBtnProc;
    wc.hInstance = hinst;
    wc.lpszClassName = kBtnClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_HAND);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    RegisterClassExW(&wc);

    WNDCLASSEXW gc{sizeof(gc)};
    gc.lpfnWndProc = VirtualGridProc;
    gc.hInstance = hinst;
    gc.lpszClassName = kGridClass;
    gc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    gc.style = CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW;
    RegisterClassExW(&gc);
    g_registered = true;
}

HWND create_flat_btn(HWND parent, int id, std::string_view text, BtnVariant variant, HINSTANCE hinst,
                     int x, int y, int w, int h) {
    register_custom_controls(hinst);
    HWND hwnd = CreateWindowExW(0, kBtnClass, utf8_to_wide(text).c_str(),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP, x, y, w, h, parent,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hinst, nullptr);
    if (auto* d = reinterpret_cast<BtnData*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA))) {
        d->variant = variant;
        d->text = std::string(text);
    }
    return hwnd;
}

void set_btn_variant(HWND btn, BtnVariant variant) {
    if (auto* d = reinterpret_cast<BtnData*>(GetWindowLongPtrW(btn, GWLP_USERDATA))) {
        if (d->variant != variant) {
            d->variant = variant;
            InvalidateRect(btn, nullptr, FALSE);
        }
    }
}

void set_btn_text(HWND btn, std::string_view text) {
    set_window_text_utf8(btn, text);
}

HWND create_virtual_grid(HWND parent, int id, VirtualGridState* state, HINSTANCE hinst) {
    register_custom_controls(hinst);
    return CreateWindowExW(0, kGridClass, L"",
        WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_TABSTOP | WS_CLIPCHILDREN,
        0, 0, 100, 100, parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hinst, state);
}

void vgrid_refresh(HWND grid, bool reset_scroll) {
    if (!grid) return;
    auto* st = reinterpret_cast<VirtualGridState*>(GetWindowLongPtrW(grid, GWLP_USERDATA));
    if (st) {
        if (reset_scroll) st->scroll_y = 0;
        if (st->selected_row >= st->row_count) st->selected_row = st->row_count - 1;
        update_vgrid_scroll(grid, st);
    }
    InvalidateRect(grid, nullptr, FALSE);
}

void vgrid_ensure_visible(HWND grid, int row) {
    if (!grid || row < 0) return;
    auto* st = reinterpret_cast<VirtualGridState*>(GetWindowLongPtrW(grid, GWLP_USERDATA));
    if (!st) return;
    RECT rc{}; GetClientRect(grid, &rc);
    int dpi = window_dpi(grid);
    int hh = MulDiv(st->header_height, dpi, 96);
    int rh = MulDiv(st->row_height, dpi, 96);
    int view_h = std::max<int>(1, (rc.bottom - rc.top) - hh);
    int top = row * rh;
    int bot = top + rh;
    if (top < st->scroll_y) st->scroll_y = top;
    else if (bot > st->scroll_y + view_h) st->scroll_y = bot - view_h;
    update_vgrid_scroll(grid, st);
}

int vgrid_get_col_rect(HWND grid, int col, RECT& out_hdr_rect) {
    out_hdr_rect = {};
    auto* st = reinterpret_cast<VirtualGridState*>(GetWindowLongPtrW(grid, GWLP_USERDATA));
    if (!st || col < 0 || col >= static_cast<int>(st->columns.size())) return 0;
    RECT rc{}; GetClientRect(grid, &rc);
    int dpi = window_dpi(grid);
    auto widths = compute_col_widths(*st, rc.right - rc.left, dpi);
    int x = 0;
    for (int i = 0; i < col; ++i) x += widths[i];
    out_hdr_rect = {x, 0, x + widths[col], MulDiv(st->header_height, dpi, 96)};
    return widths[col];
}

void vgrid_get_cell_rect(HWND grid, int row, int col, RECT& out_rc) {
    out_rc = {};
    auto* st = reinterpret_cast<VirtualGridState*>(GetWindowLongPtrW(grid, GWLP_USERDATA));
    if (!st || row < 0 || col < 0 || col >= static_cast<int>(st->columns.size())) return;
    RECT rc{}; GetClientRect(grid, &rc);
    int dpi = window_dpi(grid);
    int hh = MulDiv(st->header_height, dpi, 96);
    int rh = MulDiv(st->row_height, dpi, 96);
    auto widths = compute_col_widths(*st, rc.right - rc.left, dpi);
    int x = 0;
    for (int i = 0; i < col; ++i) x += widths[i];
    int y = hh + row * rh - st->scroll_y;
    out_rc = {x, y, x + widths[col], y + rh - 1};
}

HWND create_label(HWND parent, int id, std::string_view text, HFONT font, HINSTANCE hinst,
                  int x, int y, int w, int h, DWORD extra) {
    HWND hwnd = CreateWindowExW(0, L"STATIC", utf8_to_wide(text).c_str(),
        WS_CHILD | WS_VISIBLE | SS_LEFT | extra, x, y, w, h, parent,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hinst, nullptr);
    SendMessageW(hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    return hwnd;
}

HWND create_edit(HWND parent, int id, std::string_view text, HINSTANCE hinst,
                 std::string_view placeholder, bool password, bool multiline,
                 int x, int y, int w, int h) {
    DWORD style = WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL;
    if (password) style |= ES_PASSWORD;
    if (multiline) style = WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL;
    HWND hwnd = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", utf8_to_wide(text).c_str(),
        style, x, y, w, h, parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hinst, nullptr);
    SendMessageW(hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(app_theme().font_ui), TRUE);
    if (!placeholder.empty()) {
        std::wstring wp = utf8_to_wide(placeholder);
        SendMessageW(hwnd, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(wp.c_str()));
    }
    return hwnd;
}

HWND create_checkbox(HWND parent, int id, std::string_view text, bool checked, HINSTANCE hinst,
                     int x, int y, int w, int h) {
    HWND hwnd = CreateWindowExW(0, L"BUTTON", utf8_to_wide(text).c_str(),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, x, y, w, h, parent,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hinst, nullptr);
    SendMessageW(hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(app_theme().font_body), TRUE);
    SendMessageW(hwnd, BM_SETCHECK, checked ? BST_CHECKED : BST_UNCHECKED, 0);
    return hwnd;
}

HWND create_combo(HWND parent, int id, HINSTANCE hinst, int x, int y, int w, int h) {
    HWND hwnd = CreateWindowExW(0, L"COMBOBOX", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, x, y, w, h, parent,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hinst, nullptr);
    SendMessageW(hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(app_theme().font_body), TRUE);
    return hwnd;
}

} // namespace lsm::ui
