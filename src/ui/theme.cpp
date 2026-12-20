#include "ui/theme.h"
#include "core/utf8_util.h"

#include <commdlg.h>
#include <objidl.h>
#include <gdiplus.h>
#include <algorithm>

namespace lsm::ui {

namespace {
ULONG_PTR g_gdip_token = 0;
Theme g_theme;

HFONT make_font(int px, int dpi, bool bold) {
    int h = -MulDiv(px, dpi, 96);
    return CreateFontW(h, 0, 0, 0, bold ? FW_SEMIBOLD : FW_NORMAL,
        FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
}
} // namespace

void init_gdiplus_once() {
    if (g_gdip_token != 0) return;
    Gdiplus::GdiplusStartupInput input;
    Gdiplus::GdiplusStartup(&g_gdip_token, &input, nullptr);
}

void shutdown_gdiplus() {
    if (g_gdip_token != 0) {
        Gdiplus::GdiplusShutdown(g_gdip_token);
        g_gdip_token = 0;
    }
}

int window_dpi(HWND hwnd) noexcept {
    if (hwnd) {
        UINT d = GetDpiForWindow(hwnd);
        if (d > 0) return static_cast<int>(d);
    }
    HDC dc = GetDC(nullptr);
    int d = GetDeviceCaps(dc, LOGPIXELSY);
    ReleaseDC(nullptr, dc);
    return d > 0 ? d : 96;
}

Theme& app_theme() {
    if (!g_theme.font_ui) g_theme.init_for_dpi(window_dpi(nullptr));
    return g_theme;
}

void Theme::init_for_dpi(int new_dpi) {
    if (dpi == new_dpi && font_ui) return;
    destroy();
    dpi = new_dpi;
    font_small     = make_font(13, dpi, false);
    font_badge     = make_font(13, dpi, true);
    font_body      = make_font(15, dpi, false);
    font_body_bold = make_font(15, dpi, true);
    font_ui        = make_font(16, dpi, false);
    font_ui_bold   = make_font(16, dpi, true);
    font_num       = make_font(18, dpi, true);
    font_title     = make_font(20, dpi, true);
    br_page    = CreateSolidBrush(Colors::PageBg);
    br_surface = CreateSolidBrush(Colors::Surface);
    br_subtle  = CreateSolidBrush(Colors::SubtleSurface);
}

void Theme::destroy() {
    auto del = [](HFONT& f) { if (f) { DeleteObject(f); f = nullptr; } };
    del(font_small); del(font_badge); del(font_body); del(font_body_bold);
    del(font_ui); del(font_ui_bold); del(font_num); del(font_title);
    auto delb = [](HBRUSH& b) { if (b) { DeleteObject(b); b = nullptr; } };
    delb(br_page); delb(br_surface); delb(br_subtle);
}

static Gdiplus::Color to_gdip(COLORREF c, BYTE a = 255) {
    return Gdiplus::Color(a, GetRValue(c), GetGValue(c), GetBValue(c));
}

static void add_round_path(Gdiplus::GraphicsPath& path, float x, float y, float w, float h, float r) {
    if (r <= 0.5f) {
        path.AddRectangle(Gdiplus::RectF(x, y, w, h));
        return;
    }
    float d = std::min({r * 2.0f, w, h});
    path.AddArc(x, y, d, d, 180.0f, 90.0f);
    path.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
    path.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
    path.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
}

void fill_round_rect(HDC hdc, const RECT& r, int radius, COLORREF fill, COLORREF border, int border_px) {
    int w = r.right - r.left;
    int h = r.bottom - r.top;
    if (w <= 0 || h <= 0) return;
    if (g_gdip_token != 0 && radius > 0) {
        Gdiplus::Graphics g(hdc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        Gdiplus::GraphicsPath path;
        float inset = border_px > 0 ? border_px * 0.5f : 0.0f;
        add_round_path(path, static_cast<float>(r.left) + inset, static_cast<float>(r.top) + inset,
            static_cast<float>(w) - border_px, static_cast<float>(h) - border_px, static_cast<float>(radius));
        if (fill != CLR_NONE) {
            Gdiplus::SolidBrush br(to_gdip(fill));
            g.FillPath(&br, &path);
        }
        if (border != CLR_NONE && border_px > 0) {
            Gdiplus::Pen pen(to_gdip(border), static_cast<float>(border_px));
            g.DrawPath(&pen, &path);
        }
    } else {
        HBRUSH br = (fill == CLR_NONE) ? static_cast<HBRUSH>(GetStockObject(NULL_BRUSH)) : CreateSolidBrush(fill);
        HPEN pen = (border == CLR_NONE || border_px <= 0) ? static_cast<HPEN>(GetStockObject(NULL_PEN)) : CreatePen(PS_SOLID, border_px, border);
        HGDIOBJ ob = SelectObject(hdc, br);
        HGDIOBJ op = SelectObject(hdc, pen);
        if (radius > 0) RoundRect(hdc, r.left, r.top, r.right, r.bottom, radius * 2, radius * 2);
        else Rectangle(hdc, r.left, r.top, r.right, r.bottom);
        SelectObject(hdc, ob);
        SelectObject(hdc, op);
        if (fill != CLR_NONE) DeleteObject(br);
        if (border != CLR_NONE && border_px > 0) DeleteObject(pen);
    }
}

void draw_text_utf8(HDC hdc, std::string_view text, const RECT& r, COLORREF color, HFONT font, UINT fmt) {
    if (text.empty() || r.right <= r.left || r.bottom <= r.top) return;
    std::wstring w = utf8_to_wide(text);
    HGDIOBJ old_f = SelectObject(hdc, font);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, color);
    RECT copy = r;
    DrawTextW(hdc, w.c_str(), static_cast<int>(w.size()), &copy, fmt | DT_NOPREFIX);
    SelectObject(hdc, old_f);
}

void draw_pill(HDC hdc, const RECT& r, std::string_view text, COLORREF bg, COLORREF fg, HFONT font) {
    fill_round_rect(hdc, r, (r.bottom - r.top) / 2, bg, CLR_NONE, 0);
    draw_text_utf8(hdc, text, r, fg, font, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

void draw_image_fit(HDC hdc, const ImageBuffer& img, const RECT& box, int radius) {
    if (img.empty()) return;
    int bw = box.right - box.left;
    int bh = box.bottom - box.top;
    if (bw <= 0 || bh <= 0) return;

    double sx = static_cast<double>(bw) / img.width;
    double sy = static_cast<double>(bh) / img.height;
    double sc = std::min(sx, sy);
    int dw = std::max(1, static_cast<int>(img.width * sc));
    int dh = std::max(1, static_cast<int>(img.height * sc));
    int dx = box.left + (bw - dw) / 2;
    int dy = box.top + (bh - dh) / 2;

    if (g_gdip_token != 0) {
        Gdiplus::Bitmap bmp(img.width, img.height, img.stride(), PixelFormat32bppPARGB,
            const_cast<BYTE*>(img.pixels.data()));
        Gdiplus::Graphics g(hdc);
        g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBilinear);
        if (radius > 0) {
            g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            Gdiplus::GraphicsPath clip;
            add_round_path(clip, static_cast<float>(box.left), static_cast<float>(box.top),
                static_cast<float>(bw), static_cast<float>(bh), static_cast<float>(radius));
            g.SetClip(&clip);
        }
        g.DrawImage(&bmp, dx, dy, dw, dh);
    } else {
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = img.width;
        bi.bmiHeader.biHeight = -img.height;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        SetStretchBltMode(hdc, HALFTONE);
        StretchDIBits(hdc, dx, dy, dw, dh, 0, 0, img.width, img.height,
            img.pixels.data(), &bi, DIB_RGB_COLORS, SRCCOPY);
    }
}

void draw_tag_colors(std::string_view tag_kind, COLORREF& bg, COLORREF& fg) {
    if (tag_kind == "Purchase" || tag_kind == "Battery") {
        bg = Colors::SuccessSurface; fg = Colors::SuccessInk;
    } else if (tag_kind == "Sale" || tag_kind == "Vehicle") {
        bg = Colors::SaleBlueBg; fg = Colors::SaleBlueInk;
    } else if (tag_kind == "Wholesale") {
        bg = RGB(0xED, 0xE9, 0xFE); fg = Colors::WholesaleInk;
    } else if (tag_kind == "Transfer" || tag_kind == "Accessory") {
        bg = Colors::TransferBg; fg = Colors::TransferInk;
    } else if (tag_kind == "Adjust" || tag_kind == "Charger") {
        bg = Colors::WarningSurface; fg = Colors::Warning;
    } else {
        bg = Colors::OtherBg; fg = Colors::OtherInk;
    }
}

void hide_minimize_button(HWND hwnd) {
    if (!hwnd) return;
    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    SetWindowLongPtrW(hwnd, GWL_STYLE, style & ~static_cast<LONG_PTR>(WS_MINIMIZEBOX));
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
}

void center_window_on(HWND hwnd, HWND owner) {
    RECT wr{};
    GetWindowRect(hwnd, &wr);
    int w = wr.right - wr.left;
    int h = wr.bottom - wr.top;
    RECT ref{};
    if (owner && IsWindow(owner)) {
        GetWindowRect(owner, &ref);
    } else {
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &ref, 0);
    }
    int x = ref.left + ((ref.right - ref.left) - w) / 2;
    int y = ref.top + ((ref.bottom - ref.top) - h) / 2;
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    x = std::clamp(x, static_cast<int>(work.left), std::max<int>(work.left, work.right - w));
    y = std::clamp(y, static_cast<int>(work.top), std::max<int>(work.top, work.bottom - h));
    SetWindowPos(hwnd, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

std::wstring open_file_dialog(HWND owner, const wchar_t* filter, const wchar_t* title) {
    wchar_t buf[1024]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = 1024;
    ofn.lpstrTitle = title;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) return buf;
    return {};
}

std::wstring save_file_dialog(HWND owner, const wchar_t* filter, const wchar_t* default_name, const wchar_t* def_ext, const wchar_t* title) {
    wchar_t buf[1024]{};
    if (default_name) wcsncpy_s(buf, default_name, _TRUNCATE);
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = 1024;
    ofn.lpstrTitle = title;
    ofn.lpstrDefExt = def_ext;
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetSaveFileNameW(&ofn)) return buf;
    return {};
}

void show_info(HWND owner, std::string_view msg, std::string_view title) {
    MessageBoxW(owner, utf8_to_wide(msg).c_str(), utf8_to_wide(title).c_str(), MB_OK | MB_ICONINFORMATION);
}

void show_warn(HWND owner, std::string_view msg, std::string_view title) {
    MessageBoxW(owner, utf8_to_wide(msg).c_str(), utf8_to_wide(title).c_str(), MB_OK | MB_ICONWARNING);
}

void copy_to_clipboard_utf8(HWND owner, std::string_view text) {
    if (!OpenClipboard(owner)) return;
    EmptyClipboard();
    std::wstring w = utf8_to_wide(text);
    size_t bytes = (w.size() + 1) * sizeof(wchar_t);
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (hg) {
        void* p = GlobalLock(hg);
        if (p) {
            std::memcpy(p, w.c_str(), bytes);
            GlobalUnlock(hg);
            SetClipboardData(CF_UNICODETEXT, hg);
        } else {
            GlobalFree(hg);
        }
    }
    CloseClipboard();
}

std::string get_window_text_utf8(HWND hwnd) {
    if (!hwnd) return {};
    int len = GetWindowTextLengthW(hwnd);
    if (len <= 0) return {};
    std::wstring w(static_cast<size_t>(len + 1), L'\0');
    int got = GetWindowTextW(hwnd, w.data(), len + 1);
    w.resize(static_cast<size_t>(std::max(0, got)));
    return wide_to_utf8(w);
}

void set_window_text_utf8(HWND hwnd, std::string_view s) {
    if (!hwnd) return;
    SetWindowTextW(hwnd, utf8_to_wide(s).c_str());
}

DoubleBuffer::DoubleBuffer(HWND hwnd, PAINTSTRUCT& ps) {
    hdc_win = BeginPaint(hwnd, &ps);
    GetClientRect(hwnd, &rc);
    int w = std::max<int>(1, rc.right - rc.left);
    int h = std::max<int>(1, rc.bottom - rc.top);
    hdc = CreateCompatibleDC(hdc_win);
    bmp = CreateCompatibleBitmap(hdc_win, w, h);
    old_bmp = static_cast<HBITMAP>(SelectObject(hdc, bmp));
}

DoubleBuffer::~DoubleBuffer() {
    if (hdc_win && hdc && bmp) {
        BitBlt(hdc_win, 0, 0, rc.right - rc.left, rc.bottom - rc.top, hdc, 0, 0, SRCCOPY);
        SelectObject(hdc, old_bmp);
        DeleteObject(bmp);
        DeleteDC(hdc);
    }
}

} // namespace lsm::ui
