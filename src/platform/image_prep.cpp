#include "platform/image_prep.h"
#include "core/formatter.h"

#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <list>
#include <map>
#include <mutex>

using Microsoft::WRL::ComPtr;

namespace lsm {

namespace {

struct ComScope {
    bool uninit = false;
    ComScope() {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (hr == S_OK || hr == S_FALSE) uninit = true;
    }
    ~ComScope() { if (uninit) CoUninitialize(); }
};

ComPtr<IWICImagingFactory> make_wic_factory() {
    ComPtr<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (FAILED(hr)) throw std::runtime_error("无法初始化图片解码组件。");
    return factory;
}

int read_exif_rotation(IWICBitmapFrameDecode* frame) {
    try {
        ComPtr<IWICMetadataQueryReader> reader;
        if (FAILED(frame->GetMetadataQueryReader(&reader)) || !reader) return 0;
        PROPVARIANT val;
        PropVariantInit(&val);
        if (SUCCEEDED(reader->GetMetadataByName(L"/app1/ifd/{ushort=274}", &val))) {
            int orient = 0;
            if (val.vt == VT_UI2) orient = val.uiVal;
            else if (val.vt == VT_UI4) orient = static_cast<int>(val.ulVal);
            PropVariantClear(&val);
            if (orient == 3) return 180;
            if (orient == 6) return 90;
            if (orient == 8) return 270;
        }
        PropVariantClear(&val);
    } catch (...) {}
    return 0;
}

struct PointD { double x = 0; double y = 0; };
PointD lerp_pt(PointD a, PointD b, double t) {
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
}

} // namespace

HBITMAP ImageBuffer::to_hbitmap() const {
    if (empty()) return nullptr;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = width;
    bi.bmiHeader.biHeight = -height; // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP hbm = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!hbm || !bits) return nullptr;
    std::memcpy(bits, pixels.data(), static_cast<size_t>(width) * height * 4);
    return hbm;
}

namespace ImagePrep {

std::shared_ptr<ImageBuffer> load_from_bytes(const std::vector<uint8_t>& bytes, int decode_pixel_width) {
    if (bytes.empty()) throw std::runtime_error("图片文件为空。");
    ComScope com;
    auto factory = make_wic_factory();
    ComPtr<IWICStream> stream;
    if (FAILED(factory->CreateStream(&stream))) throw std::runtime_error("无法创建图片内存流。");
    if (FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(bytes.data()), static_cast<DWORD>(bytes.size())))) {
        throw std::runtime_error("图片流初始化失败。");
    }
    ComPtr<IWICBitmapDecoder> decoder;
    HRESULT hr = factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder);
    if (FAILED(hr)) throw std::runtime_error("图片格式不支持或已损坏。");
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) throw std::runtime_error("无法读取图片帧。");

    int angle = read_exif_rotation(frame.Get());
    UINT src_w = 0, src_h = 0;
    frame->GetSize(&src_w, &src_h);
    if (src_w == 0 || src_h == 0) throw std::runtime_error("图片尺寸无效。");

    ComPtr<IWICBitmapSource> src = frame;
    if (decode_pixel_width > 0 && static_cast<int>(src_w) > decode_pixel_width) {
        UINT dst_w = static_cast<UINT>(decode_pixel_width);
        UINT dst_h = std::max<UINT>(1, static_cast<UINT>(std::llround(static_cast<double>(src_h) * dst_w / src_w)));
        ComPtr<IWICBitmapScaler> scaler;
        if (SUCCEEDED(factory->CreateBitmapScaler(&scaler)) &&
            SUCCEEDED(scaler->Initialize(src.Get(), dst_w, dst_h, WICBitmapInterpolationModeFant))) {
            src = scaler;
            src_w = dst_w;
            src_h = dst_h;
        }
    }

    ComPtr<IWICFormatConverter> conv;
    if (FAILED(factory->CreateFormatConverter(&conv))) throw std::runtime_error("无法转换图片格式。");
    if (FAILED(conv->Initialize(src.Get(), GUID_WICPixelFormat32bppPBGRA,
        WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeMedianCut))) {
        throw std::runtime_error("图片像素转换失败。");
    }

    auto img = std::make_shared<ImageBuffer>();
    img->width = static_cast<int>(src_w);
    img->height = static_cast<int>(src_h);
    img->pixels.resize(static_cast<size_t>(src_w) * src_h * 4);
    if (FAILED(conv->CopyPixels(nullptr, src_w * 4, static_cast<UINT>(img->pixels.size()), img->pixels.data()))) {
        throw std::runtime_error("读取图片像素失败。");
    }

    if (angle == 90) return rotate_90(*img);
    if (angle == 180) return rotate_180(*img);
    if (angle == 270) return rotate_270(*img);
    return img;
}

std::shared_ptr<ImageBuffer> load_from_file(const std::wstring& path, int decode_pixel_width) {
    auto bytes = read_all_bytes_non_locking(path);
    return load_from_bytes(bytes, decode_pixel_width);
}

static void save_wic_encoded(const ImageBuffer& img, const std::wstring& path, const GUID& container, int jpeg_quality) {
    if (img.empty()) throw std::runtime_error("图片为空，无法保存。");
    ensure_dir_w(path_parent_w(path));
    ComScope com;
    auto factory = make_wic_factory();
    ComPtr<IWICStream> stream;
    if (FAILED(factory->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) {
        throw std::runtime_error("无法创建输出图片文件。");
    }
    ComPtr<IWICBitmapEncoder> encoder;
    if (FAILED(factory->CreateEncoder(container, nullptr, &encoder)) ||
        FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache))) {
        throw std::runtime_error("无法初始化图片编码器。");
    }
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> props;
    if (FAILED(encoder->CreateNewFrame(&frame, &props))) {
        throw std::runtime_error("无法创建图片帧。");
    }
    if (container == GUID_ContainerFormatJpeg && props) {
        PROPBAG2 opt{};
        opt.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
        VARIANT var;
        VariantInit(&var);
        var.vt = VT_R4;
        var.fltVal = std::clamp(jpeg_quality / 100.0f, 0.1f, 1.0f);
        props->Write(1, &opt, &var);
        VariantClear(&var);
    }
    if (FAILED(frame->Initialize(props.Get()))) throw std::runtime_error("图片编码帧初始化失败。");
    frame->SetSize(static_cast<UINT>(img.width), static_cast<UINT>(img.height));
    WICPixelFormatGUID fmt = (container == GUID_ContainerFormatJpeg) ? GUID_WICPixelFormat24bppBGR : GUID_WICPixelFormat32bppBGRA;
    frame->SetPixelFormat(&fmt);

    ComPtr<IWICBitmap> bmp;
    if (FAILED(factory->CreateBitmapFromMemory(static_cast<UINT>(img.width), static_cast<UINT>(img.height),
        GUID_WICPixelFormat32bppPBGRA, static_cast<UINT>(img.stride()),
        static_cast<UINT>(img.pixels.size()), const_cast<BYTE*>(img.pixels.data()), &bmp))) {
        throw std::runtime_error("创建位图失败。");
    }
    if (fmt != GUID_WICPixelFormat32bppPBGRA) {
        ComPtr<IWICFormatConverter> conv;
        if (FAILED(factory->CreateFormatConverter(&conv)) ||
            FAILED(conv->Initialize(bmp.Get(), fmt, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)) ||
            FAILED(frame->WriteSource(conv.Get(), nullptr))) {
            throw std::runtime_error("编码图片转换失败。");
        }
    } else {
        if (FAILED(frame->WriteSource(bmp.Get(), nullptr))) throw std::runtime_error("写入图片数据失败。");
    }
    if (FAILED(frame->Commit()) || FAILED(encoder->Commit())) {
        throw std::runtime_error("提交图片文件失败。");
    }
}

void save_jpeg(const ImageBuffer& img, const std::wstring& path, int quality) {
    save_wic_encoded(img, path, GUID_ContainerFormatJpeg, quality);
}

void save_png(const ImageBuffer& img, const std::wstring& path) {
    save_wic_encoded(img, path, GUID_ContainerFormatPng, 100);
}

std::shared_ptr<ImageBuffer> resize(const ImageBuffer& src, int dst_w, int dst_h) {
    if (src.empty() || dst_w <= 0 || dst_h <= 0) return std::make_shared<ImageBuffer>(src);
    if (src.width == dst_w && src.height == dst_h) return std::make_shared<ImageBuffer>(src);
    ComScope com;
    auto factory = make_wic_factory();
    ComPtr<IWICBitmap> bmp;
    if (FAILED(factory->CreateBitmapFromMemory(static_cast<UINT>(src.width), static_cast<UINT>(src.height),
        GUID_WICPixelFormat32bppPBGRA, static_cast<UINT>(src.stride()),
        static_cast<UINT>(src.pixels.size()), const_cast<BYTE*>(src.pixels.data()), &bmp))) {
        throw std::runtime_error("缩放位图创建失败。");
    }
    ComPtr<IWICBitmapScaler> scaler;
    if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
        FAILED(scaler->Initialize(bmp.Get(), static_cast<UINT>(dst_w), static_cast<UINT>(dst_h), WICBitmapInterpolationModeFant))) {
        throw std::runtime_error("图片缩放失败。");
    }
    auto out = std::make_shared<ImageBuffer>();
    out->width = dst_w;
    out->height = dst_h;
    out->pixels.resize(static_cast<size_t>(dst_w) * dst_h * 4);
    if (FAILED(scaler->CopyPixels(nullptr, static_cast<UINT>(dst_w * 4),
        static_cast<UINT>(out->pixels.size()), out->pixels.data()))) {
        throw std::runtime_error("读取缩放像素失败。");
    }
    return out;
}

std::shared_ptr<ImageBuffer> rotate_90(const ImageBuffer& src) {
    auto out = std::make_shared<ImageBuffer>();
    out->width = src.height;
    out->height = src.width;
    out->pixels.resize(src.pixels.size());
    const uint32_t* s = reinterpret_cast<const uint32_t*>(src.pixels.data());
    uint32_t* d = reinterpret_cast<uint32_t*>(out->pixels.data());
    for (int y = 0; y < src.height; ++y) {
        for (int x = 0; x < src.width; ++x) {
            d[static_cast<size_t>(x) * out->width + (out->width - 1 - y)] = s[static_cast<size_t>(y) * src.width + x];
        }
    }
    return out;
}

std::shared_ptr<ImageBuffer> rotate_180(const ImageBuffer& src) {
    auto out = std::make_shared<ImageBuffer>();
    out->width = src.width;
    out->height = src.height;
    out->pixels.resize(src.pixels.size());
    const uint32_t* s = reinterpret_cast<const uint32_t*>(src.pixels.data());
    uint32_t* d = reinterpret_cast<uint32_t*>(out->pixels.data());
    size_t total = static_cast<size_t>(src.width) * src.height;
    for (size_t i = 0; i < total; ++i) d[total - 1 - i] = s[i];
    return out;
}

std::shared_ptr<ImageBuffer> rotate_270(const ImageBuffer& src) {
    auto out = std::make_shared<ImageBuffer>();
    out->width = src.height;
    out->height = src.width;
    out->pixels.resize(src.pixels.size());
    const uint32_t* s = reinterpret_cast<const uint32_t*>(src.pixels.data());
    uint32_t* d = reinterpret_cast<uint32_t*>(out->pixels.data());
    for (int y = 0; y < src.height; ++y) {
        for (int x = 0; x < src.width; ++x) {
            d[static_cast<size_t>(src.width - 1 - x) * out->width + y] = s[static_cast<size_t>(y) * src.width + x];
        }
    }
    return out;
}

std::shared_ptr<ImageBuffer> crop_box(const ImageBuffer& src, double nx, double ny, double nw, double nh) {
    if (src.empty()) return std::make_shared<ImageBuffer>(src);
    int x = std::clamp(static_cast<int>(nx * src.width), 0, src.width - 1);
    int y = std::clamp(static_cast<int>(ny * src.height), 0, src.height - 1);
    int w = std::clamp(static_cast<int>(nw * src.width), 1, src.width - x);
    int h = std::clamp(static_cast<int>(nh * src.height), 1, src.height - y);
    auto out = std::make_shared<ImageBuffer>();
    out->width = w;
    out->height = h;
    out->pixels.resize(static_cast<size_t>(w) * h * 4);
    for (int r = 0; r < h; ++r) {
        std::memcpy(out->pixels.data() + static_cast<size_t>(r) * w * 4,
                    src.pixels.data() + (static_cast<size_t>(y + r) * src.width + x) * 4,
                    static_cast<size_t>(w) * 4);
    }
    return out;
}

std::shared_ptr<ImageBuffer> warp_quad(const ImageBuffer& src, const std::vector<OcrPoint>& norm_corners) {
    if (norm_corners.size() != 4) {
        throw BusinessException("请依次点表格的四个角：左上、右上、右下、左下。");
    }
    PointD c[4];
    for (int i = 0; i < 4; ++i) c[i] = {norm_corners[i].x * src.width, norm_corners[i].y * src.height};
    auto edge = [](PointD a, PointD b) { return std::hypot(a.x - b.x, a.y - b.y); };
    int w = std::clamp(static_cast<int>((edge(c[0], c[1]) + edge(c[3], c[2])) / 2.0), 1, RecognitionPolicy::MaxLongEdge);
    int h = std::clamp(static_cast<int>((edge(c[0], c[3]) + edge(c[1], c[2])) / 2.0), 1, RecognitionPolicy::MaxLongEdge);
    if (w < 20 || h < 20) throw BusinessException("四个角点得太近了，请重新点表格外围的四个角。");

    auto out = std::make_shared<ImageBuffer>();
    out->width = w;
    out->height = h;
    out->pixels.resize(static_cast<size_t>(w) * h * 4);
    const uint32_t* sp = reinterpret_cast<const uint32_t*>(src.pixels.data());
    uint32_t* dp = reinterpret_cast<uint32_t*>(out->pixels.data());
    for (int y = 0; y < h; ++y) {
        double v = h == 1 ? 0.0 : static_cast<double>(y) / (h - 1);
        for (int x = 0; x < w; ++x) {
            double u = w == 1 ? 0.0 : static_cast<double>(x) / (w - 1);
            PointD top = lerp_pt(c[0], c[1], u);
            PointD bot = lerp_pt(c[3], c[2], u);
            PointD pt = lerp_pt(top, bot, v);
            int sx = std::clamp(static_cast<int>(std::llround(pt.x)), 0, src.width - 1);
            int sy = std::clamp(static_cast<int>(std::llround(pt.y)), 0, src.height - 1);
            dp[static_cast<size_t>(y) * w + x] = sp[static_cast<size_t>(sy) * src.width + sx];
        }
    }
    return out;
}

PreparedUpload prepare_for_upload(const ImageBuffer& src, const std::wstring& work_dir) {
    ensure_dir_w(work_dir);
    auto decision = RecognitionPolicy::decide_image(src.width, src.height, INT64_MAX);
    std::shared_ptr<ImageBuffer> img;
    if (decision.width != src.width || decision.height != src.height) {
        img = resize(src, decision.width, decision.height);
    } else {
        img = std::make_shared<ImageBuffer>(src);
    }
    auto path = path_combine_w(work_dir, utf8_to_wide("upload-" + new_guid_n() + ".jpg"));
    save_jpeg(*img, path, RecognitionPolicy::JpegQuality);
    auto bytes = read_all_bytes_non_locking(path);
    return {std::move(path), std::move(bytes), std::move(img), std::move(decision)};
}

std::vector<std::wstring> segments(const ImageBuffer& src, const std::wstring& work_dir) {
    auto plan = RecognitionPolicy::plan_segments(src.width, src.height);
    if (plan.empty()) return {};
    ensure_dir_w(work_dir);
    std::vector<std::wstring> paths;
    for (size_t i = 0; i < plan.size(); ++i) {
        double ny = static_cast<double>(plan[i].y) / src.height;
        double nh = static_cast<double>(plan[i].height) / src.height;
        auto band = crop_box(src, 0.0, ny, 1.0, nh);
        auto p = path_combine_w(work_dir, utf8_to_wide("segment-" + std::to_string(i) + "-" + new_guid_n() + ".jpg"));
        save_jpeg(*band, p, RecognitionPolicy::JpegQuality);
        paths.push_back(std::move(p));
    }
    return paths;
}

} // namespace ImagePrep

ProductPhotoDisplay ProductPhotoDisplay::empty() {
    return {ProductPhotoStatus::None, nullptr, ProductPhotoInfo::NoneShortLabel, ProductPhotoInfo::NoneDetail};
}

namespace ProductPhotoLoader {

namespace {
struct CacheKey {
    std::wstring full_path;
    int width = 0;
    int64_t ticks = 0;
    int64_t size = 0;
    bool operator<(const CacheKey& o) const {
        if (width != o.width) return width < o.width;
        if (size != o.size) return size < o.size;
        if (ticks != o.ticks) return ticks < o.ticks;
        return full_path < o.full_path;
    }
};
struct Entry {
    CacheKey key;
    std::shared_ptr<ImageBuffer> img;
};
constexpr size_t kMaxCacheEntries = 96; // Lean memory footprint!
std::mutex g_cache_mu;
std::list<Entry> g_lru;
std::map<CacheKey, std::list<Entry>::iterator> g_map;
} // namespace

ProductPhotoDisplay load(const StockService& service, const std::optional<std::string>& relative_photo_path, int decode_width) {
    auto check = service.inspect_photo(relative_photo_path);
    if (!check.is_ready()) {
        return {check.status, nullptr, check.short_label, check.detail_message};
    }
    CacheKey key{check.full_path, decode_width, check.last_write_utc_ticks, check.file_length};
    {
        std::lock_guard<std::mutex> lock(g_cache_mu);
        if (auto it = g_map.find(key); it != g_map.end()) {
            g_lru.splice(g_lru.begin(), g_lru, it->second);
            return {ProductPhotoStatus::Ready, it->second->img, "", ""};
        }
    }
    try {
        auto img = ImagePrep::load_from_file(check.full_path, decode_width);
        {
            std::lock_guard<std::mutex> lock(g_cache_mu);
            if (!g_map.count(key)) {
                g_lru.push_front({key, img});
                g_map[key] = g_lru.begin();
                while (g_map.size() > kMaxCacheEntries) {
                    auto last = std::prev(g_lru.end());
                    g_map.erase(last->key);
                    g_lru.pop_back();
                }
            }
        }
        return {ProductPhotoStatus::Ready, std::move(img), "", ""};
    } catch (...) {
        return {ProductPhotoStatus::Corrupted, nullptr, ProductPhotoInfo::CorruptedShortLabel, ProductPhotoInfo::CorruptedDetail};
    }
}

ProductPhotoDisplay load_local_preview(const std::wstring& full_path, int decode_width) {
    if (full_path.empty()) return ProductPhotoDisplay::empty();
    if (!file_exists_w(full_path)) {
        return {ProductPhotoStatus::Missing, nullptr, ProductPhotoInfo::MissingShortLabel, "选中的照片文件不见了，请重新选一张。"};
    }
    try {
        auto img = ImagePrep::load_from_file(full_path, decode_width);
        return {ProductPhotoStatus::Ready, std::move(img), "", ""};
    } catch (...) {
        return {ProductPhotoStatus::Corrupted, nullptr, ProductPhotoInfo::CorruptedShortLabel, "这张照片打不开，换一张正常的 JPG 或 PNG 照片试试。"};
    }
}

void clear_cache() {
    std::lock_guard<std::mutex> lock(g_cache_mu);
    g_map.clear();
    g_lru.clear();
}

} // namespace ProductPhotoLoader

} // namespace lsm
