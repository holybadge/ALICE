#include "tagger/service/thumbnail_cache.hpp"

#include <openssl/sha.h>
#include <vips/vips.h>

#include <array>
#include <chrono>
#include <cmath>
#include <fstream>
#include <mutex>
#include <stdexcept>

#include "tagger/core/portable_path.hpp"
#include "tagger/core/uuid.hpp"

namespace tagger::service {
namespace {

constexpr int kVipsThumbnailAlgorithmVersion = 1;
constexpr std::uint64_t kMaximumSourceBytes = 128ULL * 1024 * 1024;
constexpr std::uint64_t kMaximumSourcePixels = 64ULL * 1024 * 1024;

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

void initializeVips() {
  static std::once_flag initialized;
  std::call_once(initialized, [] {
    if (VIPS_INIT("tagger-local-backend") != 0) {
      const std::string message = vips_error_buffer();
      vips_error_clear();
      throw std::runtime_error("failed to initialize libvips: " + message);
    }
    // Every thumbnail has a unique source and destination. Retaining operation
    // graphs raises steady-state RSS without providing useful cache hits.
    vips_cache_set_max(0);
    // ThumbnailWorker already schedules three images concurrently. Keeping
    // each libvips graph single-threaded avoids nested parallelism and its
    // large transient tile buffers.
    vips_concurrency_set(1);
  });
}

[[noreturn]] void throwVipsError(std::string_view operation) {
  const std::string detail = vips_error_buffer();
  vips_error_clear();
  throw std::runtime_error(std::string(operation) + ": " + detail);
}

void atomicWrite(const std::filesystem::path& path,
                 std::span<const std::uint8_t> bytes) {
  std::filesystem::create_directories(path.parent_path());
  const std::filesystem::path temporary =
      path.parent_path() /
      ("." + path.filename().string() + ".tmp-" + core::generateUuidV7());
  try {
    {
      std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
      if (!stream ||
          !stream.write(reinterpret_cast<const char*>(bytes.data()),
                        static_cast<std::streamsize>(bytes.size())) ||
          !stream.flush()) {
        throw std::runtime_error("failed to write thumbnail cache file");
      }
    }
    std::error_code error;
    std::filesystem::rename(temporary, path, error);
    if (error) {
      std::filesystem::remove(path, error);
      error.clear();
      std::filesystem::rename(temporary, path, error);
      if (error) {
        throw std::runtime_error("failed to publish thumbnail cache file");
      }
    }
  } catch (...) {
    std::error_code ignored;
    std::filesystem::remove(temporary, ignored);
    throw;
  }
}

catalog::DesktopImageAssetReference currentAssetIdentity(
    const catalog::DesktopImageAssetReference& asset) {
  std::error_code error;
  const auto status = std::filesystem::symlink_status(asset.normalizedPath, error);
  if (error || !std::filesystem::is_regular_file(status) ||
      std::filesystem::is_symlink(status)) {
    throw std::runtime_error("thumbnail source is not a regular file");
  }
  auto result = asset;
  result.fileSize = std::filesystem::file_size(asset.normalizedPath, error);
  if (error || *result.fileSize > kMaximumSourceBytes) {
    throw std::runtime_error("thumbnail source size is unavailable or too large");
  }
  const auto modified = std::filesystem::last_write_time(asset.normalizedPath, error);
  if (error) throw std::runtime_error("thumbnail source timestamp is unavailable");
  result.modifiedAt = core::fileTimeToUnixMilliseconds(modified);
  return result;
}

struct GObjectDeleter {
  void operator()(void* value) const noexcept {
    if (value) g_object_unref(value);
  }
};

using VipsImagePtr = std::unique_ptr<VipsImage, GObjectDeleter>;
using VipsSourcePtr = std::unique_ptr<VipsSource, GObjectDeleter>;

struct ImageDimensions {
  int width;
  int height;
};

ImageDimensions loadOrientedHeader(const std::filesystem::path& path) {
  VipsSource* rawSource = vips_source_new_from_file(path.c_str());
  if (!rawSource) throwVipsError("failed to open libvips thumbnail source");
  VipsSourcePtr source(rawSource);
  VipsImagePtr image(vips_image_new_from_source(
      source.get(), "", "access", VIPS_ACCESS_SEQUENTIAL, "fail_on",
      VIPS_FAIL_ON_ERROR, nullptr));
  if (!image) throwVipsError("failed to inspect libvips thumbnail source");
  VipsImage* rawOriented = nullptr;
  if (vips_autorot(image.get(), &rawOriented, nullptr) != 0 || !rawOriented) {
    throwVipsError("failed to inspect libvips thumbnail orientation");
  }
  VipsImagePtr oriented(rawOriented);
  const int width = vips_image_get_width(oriented.get());
  const int height = vips_image_get_height(oriented.get());
  if (vips_image_get_format(oriented.get()) != VIPS_FORMAT_UCHAR) {
    throw std::runtime_error("only 8-bit thumbnail sources are supported");
  }
  if (width <= 0 || height <= 0 ||
      static_cast<std::uint64_t>(width) *
              static_cast<std::uint64_t>(height) >
          kMaximumSourcePixels) {
    throw std::runtime_error("thumbnail source dimensions are invalid or too large");
  }
  return {width, height};
}

VipsImagePtr makeOpaqueSrgb(VipsImagePtr image) {
  if (vips_image_hasalpha(image.get())) {
    VipsArrayDouble* background =
        vips_array_double_newv(3, 255.0, 255.0, 255.0);
    VipsImage* rawFlattened = nullptr;
    const int result = vips_flatten(image.get(), &rawFlattened, "background",
                                    background, nullptr);
    vips_area_unref(VIPS_AREA(background));
    if (result != 0 || !rawFlattened) {
      throwVipsError("failed to flatten libvips thumbnail alpha");
    }
    image.reset(rawFlattened);
  }
  const auto interpretation = vips_image_get_interpretation(image.get());
  if (interpretation != VIPS_INTERPRETATION_sRGB &&
      interpretation != VIPS_INTERPRETATION_B_W) {
    VipsImage* rawConverted = nullptr;
    if (vips_colourspace(image.get(), &rawConverted, VIPS_INTERPRETATION_sRGB,
                         nullptr) != 0 ||
        !rawConverted) {
      throwVipsError("failed to convert libvips thumbnail colourspace");
    }
    image.reset(rawConverted);
  }
  return image;
}

std::vector<std::uint8_t> encodeJpeg(const VipsImagePtr& image, int quality) {
  void* buffer = nullptr;
  std::size_t size = 0;
  if (vips_jpegsave_buffer(image.get(), &buffer, &size, "Q", quality,
                          "optimize_coding", FALSE, "keep",
                          VIPS_FOREIGN_KEEP_NONE, nullptr) != 0) {
    throwVipsError("failed to encode libvips thumbnail");
  }
  std::unique_ptr<void, decltype(&g_free)> owned(buffer, &g_free);
  const auto* bytes = static_cast<const std::uint8_t*>(buffer);
  return {bytes, bytes + size};
}

VipsImagePtr renderThumbnail(const std::filesystem::path& path,
                             std::uint32_t maximumEdge,
                             double maximumAspectRatio) {
  const auto header = loadOrientedHeader(path);
  int width = static_cast<int>(maximumEdge);
  int height = static_cast<int>(maximumEdge);
  bool crop = false;
  if (static_cast<double>(header.width) / header.height >
      maximumAspectRatio) {
    height = std::max(1, static_cast<int>(std::floor(
                             maximumEdge / maximumAspectRatio)));
    crop = true;
  } else if (static_cast<double>(header.height) / header.width >
             maximumAspectRatio) {
    width = std::max(1, static_cast<int>(std::floor(
                            maximumEdge / maximumAspectRatio)));
    crop = true;
  }

  VipsSource* rawSource = vips_source_new_from_file(path.c_str());
  if (!rawSource) throwVipsError("failed to open libvips thumbnail source");
  VipsSourcePtr source(rawSource);
  VipsImage* rawImage = nullptr;
  const int result = crop
                         ? vips_thumbnail_source(
                               source.get(), &rawImage, width, "height", height,
                               "size", VIPS_SIZE_DOWN, "no_rotate", FALSE,
                               "fail_on", VIPS_FAIL_ON_ERROR, "crop",
                               VIPS_INTERESTING_CENTRE, nullptr)
                         : vips_thumbnail_source(
                               source.get(), &rawImage, width, "height", height,
                               "size", VIPS_SIZE_DOWN, "no_rotate", FALSE,
                               "fail_on", VIPS_FAIL_ON_ERROR, nullptr);
  if (result != 0 || !rawImage) {
    throwVipsError("failed to render libvips thumbnail");
  }
  return makeOpaqueSrgb(VipsImagePtr(rawImage));
}

class VipsThumbnailCache final : public ThumbnailCache {
 public:
  explicit VipsThumbnailCache(std::filesystem::path root)
      : root_(std::move(root)) {
    if (!root_.is_absolute()) {
      throw std::invalid_argument("thumbnail cache root must be absolute");
    }
    initializeVips();
  }

  std::optional<CachedThumbnail> read(
      const catalog::DesktopImageAssetReference& asset,
      ThumbnailProfile profile) const override {
    try {
      return readCurrent(currentAssetIdentity(asset), profile);
    } catch (const std::exception&) {
      return std::nullopt;
    }
  }

  void create(const catalog::DesktopImageAssetReference& asset,
              ThumbnailProfile profile) const override {
    const auto current = currentAssetIdentity(asset);
    if (readCurrent(current, profile)) return;
    const auto spec = thumbnailProfileSpec(profile);
    const auto image = renderThumbnail(current.normalizedPath, spec.maximumEdge,
                                       kThumbnailMaximumAspectRatio);
    atomicWrite(cachePath(current, profile),
                encodeJpeg(image, spec.jpegQuality));
  }

  RenderedPreview renderPreview(
      const catalog::DesktopImageAssetReference& asset) const override {
    const auto current = currentAssetIdentity(asset);
    const auto header = loadOrientedHeader(current.normalizedPath);
    auto image = renderThumbnail(current.normalizedPath, 1280,
                                 std::numeric_limits<double>::infinity());
    auto encoded = encodeJpeg(image, 85);
    if (encoded.size() > 768 * 1024) {
      image = renderThumbnail(current.normalizedPath, 960,
                              std::numeric_limits<double>::infinity());
      encoded = encodeJpeg(image, 78);
    }
    return {"image/jpeg", std::move(encoded),
            static_cast<std::uint32_t>(header.width),
            static_cast<std::uint32_t>(header.height)};
  }

  void erase(
      const catalog::DesktopImageAssetReference& asset) const noexcept override {
    std::error_code ignored;
    for (const auto profile : {ThumbnailProfile::economy,
                               ThumbnailProfile::balanced,
                               ThumbnailProfile::quality}) {
      std::filesystem::remove(cachePath(asset, profile), ignored);
    }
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

 private:
  std::optional<CachedThumbnailPath> resolveCurrentPath(
      const catalog::DesktopImageAssetReference& current,
      ThumbnailProfile profile) const {
    const std::filesystem::path path = cachePath(current, profile);
    std::error_code error;
    const auto status = std::filesystem::symlink_status(path, error);
    if (error || !std::filesystem::is_regular_file(status) ||
        std::filesystem::is_symlink(status)) {
      return std::nullopt;
    }
    const std::uint64_t size = std::filesystem::file_size(path, error);
    if (error || size == 0 || size > 1024 * 1024) return std::nullopt;
    return CachedThumbnailPath{"image/jpeg", path, size};
  }

  std::optional<CachedThumbnail> readCurrent(
      const catalog::DesktopImageAssetReference& current,
      ThumbnailProfile profile) const {
    const auto resolved = resolveCurrentPath(current, profile);
    if (!resolved) return std::nullopt;
    std::ifstream stream(resolved->path, std::ios::binary);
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
        "engine=vips\nversion=" +
        std::to_string(kVipsThumbnailAlgorithmVersion) + "\nprofile=" +
        std::string(thumbnailProfileName(profile)) + "\nedge=" +
        std::to_string(spec.maximumEdge) + "\nquality=" +
        std::to_string(spec.jpegQuality) + "\nimage=" + asset.imageUuid +
        "\nasset=" + asset.assetUuid + "\nsize=" +
        (asset.fileSize ? std::to_string(*asset.fileSize) : "unknown") +
        "\nmodified=" +
        (asset.modifiedAt ? std::to_string(*asset.modifiedAt) : "unknown");
    const std::string digest = sha256(identity);
    return root_ / digest.substr(0, 2) / (digest + ".jpg");
  }

  std::filesystem::path root_;
};

}  // namespace

std::unique_ptr<ThumbnailCache> createVipsThumbnailCache(
    std::filesystem::path root) {
  return std::make_unique<VipsThumbnailCache>(std::move(root));
}

}  // namespace tagger::service
