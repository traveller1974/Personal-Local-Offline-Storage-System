#include "platform/winrt_bridge.h"
#include "core/data_paths.h"
#include "core/types.h"
#include "core/utf8_util.h"

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Globalization.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Capture.h>
#include <winrt/Windows.Media.Ocr.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.Streams.h>
#include <shobjidl.h>
#include <thread>

namespace lsm {

namespace OfflineOcr {

InvoiceParseResult recognize_sync(const std::wstring& image_path) {
    InvoiceParseResult result;
    std::string error_msg;
    bool had_error = false;
    bool is_biz = false;

    // Run WinRT OCR on a dedicated MTA thread so STA UI threads never deadlock on .get()
    std::thread worker([&]() {
        try {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            using namespace winrt::Windows::Globalization;
            using namespace winrt::Windows::Graphics::Imaging;
            using namespace winrt::Windows::Media::Ocr;
            using namespace winrt::Windows::Storage;

            auto engine = OcrEngine::TryCreateFromUserProfileLanguages();
            if (!engine) {
                Language zh(L"zh-Hans-CN");
                engine = OcrEngine::TryCreateFromLanguage(zh);
            }
            if (!engine) {
                is_biz = true;
                error_msg = "这台电脑没有中文离线识别，请用云端识别或手动填写。";
                had_error = true;
                return;
            }

            auto full = path_full_w(image_path);
            auto file = StorageFile::GetFileFromPathAsync(full).get();
            auto stream = file.OpenAsync(FileAccessMode::Read).get();
            auto decoder = BitmapDecoder::CreateAsync(stream).get();
            auto bitmap = decoder.GetSoftwareBitmapAsync(BitmapPixelFormat::Bgra8, BitmapAlphaMode::Premultiplied).get();
            auto ocr_res = engine.RecognizeAsync(bitmap).get();

            OcrResponse resp;
            resp.success = true;
            resp.image_width = static_cast<int>(decoder.PixelWidth());
            resp.image_height = static_cast<int>(decoder.PixelHeight());
            for (const auto& line : ocr_res.Lines()) {
                for (const auto& word : line.Words()) {
                    auto r = word.BoundingRect();
                    OcrBlock blk;
                    blk.text = wide_to_utf8(word.Text().c_str());
                    blk.confidence = 0.85;
                    blk.box = {
                        {r.X, r.Y},
                        {r.X + r.Width, r.Y},
                        {r.X + r.Width, r.Y + r.Height},
                        {r.X, r.Y + r.Height}
                    };
                    resp.blocks.push_back(std::move(blk));
                }
            }
            result = InvoiceParser::parse(resp);
        } catch (const winrt::hresult_error& ex) {
            had_error = true;
            error_msg = wide_to_utf8(ex.message().c_str());
        } catch (const std::exception& ex) {
            had_error = true;
            error_msg = ex.what();
        }
        winrt::uninit_apartment();
    });
    worker.join();

    if (had_error) {
        if (is_biz) throw BusinessException(error_msg);
        throw std::runtime_error(error_msg);
    }
    return result;
}

} // namespace OfflineOcr

namespace CameraCapture {

std::wstring capture_sync(HWND owner) {
    try {
        using namespace winrt::Windows::Media::Capture;
        CameraCaptureUI ui;
        ui.PhotoSettings().Format(CameraCaptureUIPhotoFormat::Jpeg);
        if (owner) {
            if (auto init = ui.try_as<IInitializeWithWindow>()) {
                init->Initialize(owner);
            }
        }
        auto file = ui.CaptureFileAsync(CameraCaptureUIMode::Photo).get();
        if (!file) return {};
        auto temp_dir = DataPaths::temp_directory_from_environment();
        ensure_dir_w(temp_dir);
        auto target = path_combine_w(temp_dir, utf8_to_wide("stock-photo-" + new_guid_n() + ".jpg"));
        CopyFileW(file.Path().c_str(), target.c_str(), FALSE);
        return target;
    } catch (const winrt::hresult_error&) {
        throw BusinessException("打不开系统拍照界面，可能这台电脑没有摄像头。可以改用「选照片」导入手机拍的照片。");
    }
}

} // namespace CameraCapture

} // namespace lsm
