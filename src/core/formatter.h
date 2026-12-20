#pragma once

#include "core/types.h"
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lsm {

namespace ProductNameFormatter {
    inline constexpr size_t MaxAliasLength = 80;
    inline constexpr size_t MaxSuggestedLength = 40;

    std::string clean_single_line(std::string_view text);
    std::string primary_color(std::string_view color);
    bool color_already_in_text(std::string_view text, std::string_view color);
    bool is_generic_accessory_name(std::string_view name);
    std::string suggest_alias(ProductType type, std::string_view name, std::string_view spec, std::string_view color);
    std::string compact_title(ProductType type, std::string_view name, std::string_view spec, std::string_view color);
    std::string factory_summary(std::string_view name, std::string_view spec, std::string_view color,
                                std::string_view material_code, bool include_name = true);
} // namespace ProductNameFormatter

namespace DocumentDisplay {
    std::string color_text(std::string_view color);
    bool has_color(std::string_view color);
    std::string tag_text(DocumentKind kind, RecordStatus status);
    std::string tag_kind(DocumentKind kind, RecordStatus status);
    std::string list_tag_text(DocumentKind kind, std::string_view channel, RecordStatus status);
    std::string list_tag_kind(DocumentKind kind, std::string_view channel, RecordStatus status);
    std::string quantity_text(DocumentKind kind, int64_t total_quantity, int64_t net_delta);
    std::string quantity_sign(DocumentKind kind, int64_t total_quantity, int64_t net_delta);
    std::string summary_quantity_text(std::string_view kind, int64_t quantity, std::string_view unit);
    bool can_void(DocumentKind kind, RecordStatus status) noexcept;
    std::string format_category_summary(const std::vector<DocumentLine>& lines);
    std::string format_line_title(const DocumentLine& line, std::string_view alias);
    std::string format_compact_preview(const std::vector<DocumentLine>& lines,
                                       const std::function<std::string(int64_t)>& alias_lookup,
                                       int max_items = 3);
    std::string format_township_category_summary(int64_t vehicles, int64_t batteries, int64_t chargers,
                                                 int64_t accessories, int64_t total);
    std::string format_wholesale_wechat_text(const DocumentRecord& doc,
                                             const std::function<std::string(int64_t)>& alias_lookup = nullptr);
} // namespace DocumentDisplay

namespace ProductPhotoInfo {
    inline constexpr const char* NoneShortLabel = "无图";
    inline constexpr const char* MissingShortLabel = "图丢了";
    inline constexpr const char* CorruptedShortLabel = "图坏了";
    inline constexpr const char* NoneDetail = "还没配照片，点一下就能选一张照片。";
    inline constexpr const char* MissingDetail = "原来的照片文件不在了，点「重选照片」再选一张。";
    inline constexpr const char* CorruptedDetail = "照片文件打不开或已损坏，点「重选照片」换一张正常的。";

    bool looks_like_supported_image(const uint8_t* data, size_t len) noexcept;
} // namespace ProductPhotoInfo

} // namespace lsm
