#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "tagger/catalog/catalog_database.hpp"
#include "tagger/inference/image_decoder.hpp"

namespace tagger::service {

inline constexpr int kThumbnailAlgorithmVersion = 6;
inline constexpr std::uint32_t kThumbnailMaximumEdge = 512;
inline constexpr int kThumbnailJpegQuality = 66;
inline constexpr double kThumbnailMaximumAspectRatio = 3.0;

enum class ThumbnailProfile {
  economy,
  balanced,
  quality,
};

struct ThumbnailProfileSpec {
  std::uint32_t maximumEdge;
  int jpegQuality;
};

[[nodiscard]] std::string_view thumbnailProfileName(ThumbnailProfile profile);
[[nodiscard]] ThumbnailProfile thumbnailProfileFromName(std::string_view name);
[[nodiscard]] ThumbnailProfileSpec thumbnailProfileSpec(ThumbnailProfile profile);

struct CachedThumbnail {
  std::string mimeType;
  std::vector<std::uint8_t> bytes;
};

struct CachedThumbnailPath {
  std::string mimeType;
  std::filesystem::path path;
  std::uint64_t fileSize = 0;
};

struct RenderedPreview {
  std::string mimeType;
  std::vector<std::uint8_t> bytes;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
};

class ThumbnailCache {
 public:
  virtual ~ThumbnailCache() = default;
  [[nodiscard]] virtual std::optional<CachedThumbnail> read(
      const catalog::DesktopImageAssetReference& asset,
      ThumbnailProfile profile = ThumbnailProfile::balanced) const = 0;
  [[nodiscard]] virtual std::optional<CachedThumbnailPath> resolvePath(
      const catalog::DesktopImageAssetReference& asset,
      ThumbnailProfile profile = ThumbnailProfile::balanced) const {
    static_cast<void>(asset);
    static_cast<void>(profile);
    return std::nullopt;
  }
  virtual void create(
      const catalog::DesktopImageAssetReference& asset,
      ThumbnailProfile profile = ThumbnailProfile::balanced) const = 0;
  [[nodiscard]] virtual RenderedPreview renderPreview(
      const catalog::DesktopImageAssetReference& asset) const = 0;
  virtual void erase(
      const catalog::DesktopImageAssetReference& asset) const noexcept = 0;
};

[[nodiscard]] std::unique_ptr<ThumbnailCache> createOpenCvThumbnailCache(
    std::filesystem::path root, const inference::ImageDecoder& decoder);
#if defined(TAGGER_ENABLE_VIPS_THUMBNAILS)
[[nodiscard]] std::unique_ptr<ThumbnailCache> createVipsThumbnailCache(
    std::filesystem::path root);
#endif
[[nodiscard]] std::string base64Encode(std::span<const std::uint8_t> bytes);

}  // namespace tagger::service
