#pragma once

#include "ui/theme.h"
#include <functional>
#include <string>
#include <vector>

namespace lsm::ui {

// Reusable owner-draw rounded flat button (zero WPF overhead)
HWND create_flat_btn(HWND parent, int id, std::string_view text, BtnVariant variant, HINSTANCE hinst,
                     int x = 0, int y = 0, int w = 100, int h = 42);
void set_btn_variant(HWND btn, BtnVariant variant);
void set_btn_text(HWND btn, std::string_view text);
void register_custom_controls(HINSTANCE hinst);

// Reusable double-buffered virtual grid control
struct GridColumn {
    std::string header;
    int width = 100;       // fixed px (at 96 dpi) or weight if flex=true
    bool flex = false;
    UINT align = DT_LEFT;
};

struct VirtualGridState {
    std::vector<GridColumn> columns;
    int row_count = 0;
    int row_height = 54;       // at 96 dpi
    int header_height = 42;    // at 96 dpi
    int selected_row = -1;
    int hover_row = -1;
    int sort_col = -1;
    bool sort_asc = true;
    bool allow_sort = false;
    int scroll_y = 0;

    std::function<void(HDC, int row, int col, const RECT& cell, bool selected, bool hover)> draw_cell;
    std::function<COLORREF(int row, bool selected)> row_bg;
    std::function<void(int row)> on_select;
    std::function<void(int row, int col)> on_cell_click;
    std::function<void(int row, int col)> on_cell_dblclick;
    std::function<void(int col, bool asc)> on_sort;
};

HWND create_virtual_grid(HWND parent, int id, VirtualGridState* state, HINSTANCE hinst);
void vgrid_refresh(HWND grid, bool reset_scroll = false);
void vgrid_ensure_visible(HWND grid, int row);
int vgrid_get_col_rect(HWND grid, int col, RECT& out_hdr_rect);
void vgrid_get_cell_rect(HWND grid, int row, int col, RECT& out_rc);

// Helper to create standard Win32 child controls with theme font
HWND create_label(HWND parent, int id, std::string_view text, HFONT font, HINSTANCE hinst,
                  int x = 0, int y = 0, int w = 100, int h = 24, DWORD extra = 0);
HWND create_edit(HWND parent, int id, std::string_view text, HINSTANCE hinst,
                 std::string_view placeholder = "", bool password = false, bool multiline = false,
                 int x = 0, int y = 0, int w = 160, int h = 38);
HWND create_checkbox(HWND parent, int id, std::string_view text, bool checked, HINSTANCE hinst,
                     int x = 0, int y = 0, int w = 160, int h = 28);
HWND create_combo(HWND parent, int id, HINSTANCE hinst, int x = 0, int y = 0, int w = 160, int h = 38);

} // namespace lsm::ui
