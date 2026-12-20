#pragma once

#include "core/recognition_core.h"
#include "core/stock_service.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <memory>
#include <string>
#include <vector>

namespace lsm {

// Immutable 32-bit BGRA bitmap (top-down, compatible with GDI CreateDIBSection / AlphaBlend / GDI+ Bitmap)
struct ImageBuffer {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> pixels; // 4 * width * height BGRA premultiplied or straight

    bool empty() const noexcept { return width <= 0 || height <= 0 || pixels.empty(); }
    int stride() const noexcept { return width * 4; }
    // Create a GDI 32bpp DIB HBITMAP copy (caller DeleteObject)
    HBITMAP to_hbitmap() const;
};

struct PreparedUpload {
    std::wstring path;
    std::vector<uint8_t> bytes;
    std::shared_ptr<ImageBuffer> image;
    RecognitionPolicy::ImageDecision decision;
};

namespace ImagePrep {
    std::shared_ptr<ImageBuffer> load_from_file(const std::wstring& path, int decode_pixel_width = 0);
    std::shared_ptr<ImageBuffer> load_from_bytes(const std::vector<uint8_t>& bytes, int decode_pixel_width = 0);
    void save_jpeg(const ImageBuffer& img, const std::wstring& path, int quality = RecognitionPolicy::JpegQuality);
    void save_png(const ImageBuffer& img, const std::wstring& path);
    std::shared_ptr<ImageBuffer> resize(const ImageBuffer& src, int dst_w, int dst_h);
    std::shared_ptr<ImageBuffer> rotate_90(const ImageBuffer& src);
    std::shared_ptr<ImageBuffer> rotate_180(const ImageBuffer& src);
    std::shared_ptr<ImageBuffer> rotate_270(const ImageBuffer& src);
    std::shared_ptr<ImageBuffer> crop_box(const ImageBuffer& src, double nx, double ny, double nw, double nh);
    std::shared_ptr<ImageBuffer> warp_quad(const ImageBuffer& src, const std::vector<OcrPoint>& norm_corners);
    PreparedUpload prepare_for_upload(const ImageBuffer& src, const std::wstring& work_dir);
    std::vector<std::wstring> segments(const ImageBuffer& src, const std::wstring& work_dir);
} // namespace ImagePrep

struct ProductPhotoDisplay {
    ProductPhotoStatus status = ProductPhotoStatus::None;
    std::shared_ptr<ImageBuffer> image;
    std::string short_label;
    std::string detail_message;

    bool has_image() const noexcept { return status == ProductPhotoStatus::Ready && image && !image->empty(); }
    bool is_problem() const noexcept {
        return status == ProductPhotoStatus::Missing ||
               status == ProductPhotoStatus::InvalidPath ||
               status == ProductPhotoStatus::Corrupted;
    }
    static ProductPhotoDisplay empty();
};

namespace ProductPhotoLoader {
    inline constexpr int ListThumbnailWidth = 240;
    inline constexpr int PreviewWidth = 440;
    inline constexpr int ViewerWidth = 1400;

    ProductPhotoDisplay load(const StockService& service, const std::optional<std::string>& relative_photo_path,
                             int decode_width = ListThumbnailWidth);
    ProductPhotoDisplay load_local_preview(const std::wstring& full_path, int decode_width = PreviewWidth);
    void clear_cache();
} // namespace ProductPhotoLoader

} // namespace lsm
