#include "tagger/service/thumbnail_cache.hpp"

#include <openssl/sha.h>

#include <array>
#include <chrono>
#include <fstream>
#include <stdexcept>

#include "tagger/core/portable_path.hpp"
#include "tagger/core/uuid.hpp"

namespace tagger::service {
namespace {

std::string sha256(std::string_view value) {
  std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
  SHA256(reinterpret_cast<const unsigned char*>(value.data()), value.size(),
         digest.data());
  constexpr char digits[] = "0123456789abcdef";
  std::string result;
  result.reserve(digest.size() * 2);
  for (const unsigned char byte : digest) {
    result.push_back(digits[byte >> 4]);
    result.push_back(digits[byte & 0x0f]);
  }
  return result;
}

void atomicWrite(const std::filesystem::path& path,
                 std::span<const std::uint8_t> bytes) {
  std::filesystem::create_directories(core::pathForFilesystem(path.parent_path()));
  const std::filesystem::path temporary =
      path.parent_path() /
      ("." + path.filename().string() + ".tmp-" + core::generateUuidV7());
  try {
    {
      std::ofstream stream(core::pathForFilesystem(temporary), std::ios::binary | std::ios::trunc);
      if (!stream ||
          !stream.write(reinterpret_cast<const char*>(bytes.data()),
                        static_cast<std::streamsize>(bytes.size())) ||
          !stream.flush()) {
        throw std::runtime_error("failed to write thumbnail cache file");
      }
    }
    std::error_code error;
    std::filesystem::rename(core::pathForFilesystem(temporary), core::pathForFilesystem(path), error);
    if (error) {
      std::filesystem::remove(core::pathForFilesystem(path), error);
      error.clear();
      std::filesystem::rename(core::pathForFilesystem(temporary), core::pathForFilesystem(path), error);
      if (error) throw std::runtime_error("failed to publish thumbnail cache file");
    }
  } catch (...) {
    std::error_code ignored;
    std::filesystem::remove(core::pathForFilesystem(temporary), ignored);
    throw;
  }
}

catalog::DesktopImageAssetReference currentAssetIdentity(
    const catalog::DesktopImageAssetReference& asset) {
  std::error_code error;
  const auto ioPath = core::pathForFilesystem(asset.normalizedPath);
  const auto status = std::filesystem::symlink_status(ioPath, error);
  if (error || !std::filesystem::is_regular_file(status) ||
      std::filesystem::is_symlink(status)) {
    throw std::runtime_error("thumbnail source is not a regular file");
  }
  auto result = asset;
  result.fileSize = std::filesystem::file_size(ioPath, error);
  if (error) throw std::runtime_error("thumbnail source size is unavailable");
  const auto modified = std::filesystem::last_write_time(ioPath, error);
  if (error) throw std::runtime_error("thumbnail source timestamp is unavailable");
  result.modifiedAt = core::fileTimeToUnixMilliseconds(modified);
  return result;
}

class OpenCvThumbnailCache final : public ThumbnailCache {
 public:
  OpenCvThumbnailCache(std::filesystem::path root,
                       const inference::ImageDecoder& decoder)
      : root_(std::move(root)), decoder_(decoder) {
    if (!root_.is_absolute()) {
      throw std::invalid_argument("thumbnail cache root must be absolute");
    }
  }

  std::optional<CachedThumbnail> read(
      const catalog::DesktopImageAssetReference& asset,
      ThumbnailProfile profile) const override {
    catalog::DesktopImageAssetReference current;
    try {
      current = currentAssetIdentity(asset);
    } catch (const std::exception&) {
      return std::nullopt;
    }
    return readCurrent(current, profile);
  }

  std::optional<CachedThumbnailPath> resolvePath(
      const catalog::DesktopImageAssetReference& asset,
      ThumbnailProfile profile) const override {
    catalog::DesktopImageAssetReference current;
    try {
      current = currentAssetIdentity(asset);
    } catch (const std::exception&) {
      return std::nullopt;
    }
    return resolveCurrentPath(current, profile);
  }

  void create(
      const catalog::DesktopImageAssetReference& asset,
      ThumbnailProfile profile) const override {
    const auto current = currentAssetIdentity(asset);
    if (readCurrent(current, profile)) return;
    const auto spec = thumbnailProfileSpec(profile);
    inference::ImageDecodeLimits limits;
    limits.maximumFileBytes = 128ULL * 1024 * 1024;
    limits.maximumPixels = 64ULL * 1024 * 1024;
    limits.maximumDecodedBytes = 256ULL * 1024 * 1024;
    const auto image = decoder_.decodeFirstFrameForThumbnail(
        current.normalizedPath, spec.maximumEdge,
        kThumbnailMaximumAspectRatio, limits);
    const auto encoded = inference::encodeVisibleJpegThumbnail(
        image, spec.maximumEdge, spec.jpegQuality,
        kThumbnailMaximumAspectRatio);
    atomicWrite(cachePath(current, profile), encoded);
  }

  RenderedPreview renderPreview(
      const catalog::DesktopImageAssetReference& asset) const override {
    const auto current = currentAssetIdentity(asset);
    const auto decoded = decoder_.decodeFirstFrame(current.normalizedPath);
    auto encoded = inference::encodeJpegThumbnail(decoded, 1280, 85);
    if (encoded.size() > 768 * 1024) {
      encoded = inference::encodeJpegThumbnail(decoded, 960, 78);
    }
    return {"image/jpeg", std::move(encoded), decoded.width, decoded.height};
  }

  void erase(const catalog::DesktopImageAssetReference& asset) const noexcept override {
    std::error_code ignored;
    for (const auto profile : {ThumbnailProfile::economy,
                               ThumbnailProfile::balanced,
                               ThumbnailProfile::quality}) {
      std::filesystem::remove(core::pathForFilesystem(cachePath(asset, profile)), ignored);
    }
  }

 private:
  std::optional<CachedThumbnailPath> resolveCurrentPath(
      const catalog::DesktopImageAssetReference& current,
      ThumbnailProfile profile) const {
    const std::filesystem::path path = cachePath(current, profile);
    std::error_code error;
    const auto ioPath = core::pathForFilesystem(path);
    const auto status = std::filesystem::symlink_status(ioPath, error);
    if (error || !std::filesystem::is_regular_file(status) ||
        std::filesystem::is_symlink(status)) {
      return std::nullopt;
    }
    const std::uint64_t size = std::filesystem::file_size(ioPath, error);
    if (error || size == 0 || size > 1024 * 1024) return std::nullopt;
    return CachedThumbnailPath{"image/jpeg", path, size};
  }

  std::optional<CachedThumbnail> readCurrent(
      const catalog::DesktopImageAssetReference& current,
      ThumbnailProfile profile) const {
    const auto resolved = resolveCurrentPath(current, profile);
    if (!resolved) return std::nullopt;
    const auto ioPath = core::pathForFilesystem(resolved->path);
    std::ifstream stream(ioPath, std::ios::binary);
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(resolved->fileSize));
    if (!stream ||
        !stream.read(reinterpret_cast<char*>(bytes.data()),
                     static_cast<std::streamsize>(bytes.size()))) {
      return std::nullopt;
    }
    return CachedThumbnail{resolved->mimeType, std::move(bytes)};
  }
  std::filesystem::path cachePath(
      const catalog::DesktopImageAssetReference& asset,
      ThumbnailProfile profile) const {
    const auto spec = thumbnailProfileSpec(profile);
    const std::string identity =
        "v=" + std::to_string(kThumbnailAlgorithmVersion) +
        "\nprofile=" + std::string(thumbnailProfileName(profile)) +
        "\nedge=" + std::to_string(spec.maximumEdge) +
        "\nquality=" + std::to_string(spec.jpegQuality) +
        "\nimage=" + asset.imageUuid + "\nasset=" + asset.assetUuid +
        "\nsize=" +
        (asset.fileSize ? std::to_string(*asset.fileSize) : "unknown") +
        "\nmodified=" +
        (asset.modifiedAt ? std::to_string(*asset.modifiedAt) : "unknown");
    const std::string digest = sha256(identity);
    return root_ / digest.substr(0, 2) / (digest + ".jpg");
  }

  std::filesystem::path root_;
  const inference::ImageDecoder& decoder_;
};

}  // namespace

std::unique_ptr<ThumbnailCache> createOpenCvThumbnailCache(
    std::filesystem::path root, const inference::ImageDecoder& decoder) {
  return std::make_unique<OpenCvThumbnailCache>(std::move(root), decoder);
}

}  // namespace tagger::service
