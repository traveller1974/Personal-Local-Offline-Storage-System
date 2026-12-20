#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#ifndef CLR_NONE
#define CLR_NONE 0xFFFFFFFFL
#endif

#include "platform/image_prep.h"
#include <string>
#include <string_view>

namespace lsm::ui {

namespace Colors {
    inline constexpr COLORREF PageBg          = RGB(0xF1, 0xF5, 0xF9);
    inline constexpr COLORREF Surface         = RGB(0xFF, 0xFF, 0xFF);
    inline constexpr COLORREF SubtleSurface   = RGB(0xF8, 0xFA, 0xFC);
    inline constexpr COLORREF ZebraSurface    = RGB(0xF4, 0xF7, 0xFB);
    inline constexpr COLORREF Ink             = RGB(0x1A, 0x22, 0x33);
    inline constexpr COLORREF Muted           = RGB(0x52, 0x60, 0x75);
    inline constexpr COLORREF Line            = RGB(0xD2, 0xDC, 0xE8);
    inline constexpr COLORREF LineSoft        = RGB(0xE6, 0xEC, 0xF3);
    inline constexpr COLORREF Accent          = RGB(0x2B, 0x59, 0xC3);
    inline constexpr COLORREF AccentHover     = RGB(0x1E, 0x46, 0xA3);
    inline constexpr COLORREF SelectedSurface = RGB(0xC9, 0xDD, 0xF8);
    inline constexpr COLORREF SelectedDoc     = RGB(0xDC, 0xEB, 0xFD);
    inline constexpr COLORREF HoverSurface    = RGB(0xED, 0xF3, 0xFC);
    inline constexpr COLORREF HoverBorder     = RGB(0xD6, 0xE4, 0xFA);
    inline constexpr COLORREF Success         = RGB(0x1C, 0x7C, 0x54);
    inline constexpr COLORREF SuccessHover    = RGB(0x15, 0x63, 0x42);
    inline constexpr COLORREF SuccessSurface  = RGB(0xEA, 0xF7, 0xF0);
    inline constexpr COLORREF SuccessInk      = RGB(0x14, 0x53, 0x2D);
    inline constexpr COLORREF Warning         = RGB(0x9A, 0x5B, 0x00);
    inline constexpr COLORREF WarningInk      = RGB(0xB4, 0x53, 0x09);
    inline constexpr COLORREF WarningSurface  = RGB(0xFF, 0xF4, 0xDE);
    inline constexpr COLORREF DangerInk       = RGB(0xB4, 0x23, 0x18);
    inline constexpr COLORREF DangerHover     = RGB(0x8F, 0x1D, 0x13);
    inline constexpr COLORREF DangerSurface   = RGB(0xFE, 0xEC, 0xEB);
    inline constexpr COLORREF SoftDangerBg    = RGB(0xFF, 0xF8, 0xF8);
    inline constexpr COLORREF SoftDangerBorder= RGB(0xF2, 0xC6, 0xC2);
    inline constexpr COLORREF WholesaleBg     = RGB(0xF5, 0xF0, 0xFF);
    inline constexpr COLORREF WholesaleHover  = RGB(0xEB, 0xE2, 0xFF);
    inline constexpr COLORREF WholesaleBorder = RGB(0xD8, 0xCC, 0xF8);
    inline constexpr COLORREF WholesaleInk    = RGB(0x5B, 0x21, 0xB6);
    inline constexpr COLORREF SaleBlueBg      = RGB(0xEB, 0xF5, 0xFF);
    inline constexpr COLORREF SaleBlueInk     = RGB(0x1D, 0x4E, 0xD8);
    inline constexpr COLORREF TransferBg      = RGB(0xF3, 0xE8, 0xFF);
    inline constexpr COLORREF TransferInk     = RGB(0x6B, 0x21, 0xA8);
    inline constexpr COLORREF OtherBg         = RGB(0xE2, 0xE8, 0xF0);
    inline constexpr COLORREF OtherInk        = RGB(0x47, 0x55, 0x69);
    inline constexpr COLORREF White           = RGB(0xFF, 0xFF, 0xFF);
} // namespace Colors

enum class BtnVariant {
    Secondary,
    Primary,
    Success,
    Wholesale,
    Ghost,
    SoftDanger,
    Danger,
    Choice,
    ChoiceActive,
    TabActive,
    TabInactive
};

struct Theme {
    int dpi = 96;
    HFONT font_small = nullptr;       // 13.5px
    HFONT font_body = nullptr;        // 15.5px
    HFONT font_body_bold = nullptr;   // 15.5px bold
    HFONT font_ui = nullptr;          // 17px
    HFONT font_ui_bold = nullptr;     // 17px bold
    HFONT font_num = nullptr;         // 19px bold
    HFONT font_title = nullptr;       // 21px bold
    HFONT font_badge = nullptr;       // 13px bold
    HBRUSH br_page = nullptr;
    HBRUSH br_surface = nullptr;
    HBRUSH br_subtle = nullptr;

    int sx(int px) const noexcept { return MulDiv(px, dpi, 96); }
    void init_for_dpi(int new_dpi);
    void destroy();
    ~Theme() { destroy(); }
};

Theme& app_theme();
void init_gdiplus_once();
void shutdown_gdiplus();
int window_dpi(HWND hwnd) noexcept;

// Drawing helpers (zero GPU overhead: GDI + GDI+ smooth rounded shapes)
void fill_round_rect(HDC hdc, const RECT& r, int radius, COLORREF fill, COLORREF border, int border_px = 1);
void draw_text_utf8(HDC hdc, std::string_view text, const RECT& r, COLORREF color, HFONT font, UINT fmt = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
void draw_pill(HDC hdc, const RECT& r, std::string_view text, COLORREF bg, COLORREF fg, HFONT font);
void draw_image_fit(HDC hdc, const ImageBuffer& img, const RECT& box, int radius = 6);
void draw_tag_colors(std::string_view tag_kind, COLORREF& bg, COLORREF& fg);

// Window chrome helper (hides minimize button while keeping resize & maximize)
void hide_minimize_button(HWND hwnd);
void center_window_on(HWND hwnd, HWND owner);

// File dialogs (Win32 native, zero extra DLLs)
std::wstring open_file_dialog(HWND owner, const wchar_t* filter, const wchar_t* title = L"选择文件");
std::wstring save_file_dialog(HWND owner, const wchar_t* filter, const wchar_t* default_name, const wchar_t* def_ext, const wchar_t* title = L"保存文件");
void show_info(HWND owner, std::string_view msg, std::string_view title = "本地库存管理");
void show_warn(HWND owner, std::string_view msg, std::string_view title = "提醒");
void copy_to_clipboard_utf8(HWND owner, std::string_view text);

std::string get_window_text_utf8(HWND hwnd);
void set_window_text_utf8(HWND hwnd, std::string_view s);

struct DoubleBuffer {
    HDC hdc_win = nullptr;
    HDC hdc = nullptr;
    HBITMAP bmp = nullptr;
    HBITMAP old_bmp = nullptr;
    RECT rc{};
    DoubleBuffer(HWND hwnd, PAINTSTRUCT& ps);
    ~DoubleBuffer();
};

} // namespace lsm::ui
