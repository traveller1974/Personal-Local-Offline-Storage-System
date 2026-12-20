#pragma once

#include "core/recognition_core.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <string>

namespace lsm {

namespace OfflineOcr {
    InvoiceParseResult recognize_sync(const std::wstring& image_path);
}

namespace CameraCapture {
    std::wstring capture_sync(HWND owner); // returns empty if cancelled
}

} // namespace lsm
