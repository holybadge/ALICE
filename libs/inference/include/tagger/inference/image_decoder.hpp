#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace tagger::inference {

enum class ImageFormat {
  jpeg,
  png,
  gif,
  webp,
};

enum class PixelFormat {
  gray8,
  bgr8,
  bgra8,
};

enum class DecodeErrorCode {
  fileNotFound,
  fileTooLarge,
  unsupportedFormat,
  invalidHeader,
  dimensionLimitExceeded,
  pixelLimitExceeded,
  memoryLimitExceeded,
  decodeFailed,
};

struct ImageDecodeLimits {
  std::uint64_t maximumFileBytes = 128ULL * 1024 * 1024;
  std::uint32_t maximumDimension = 32768;
  std::uint64_t maximumPixels = 64ULL * 1024 * 1024;
  std::uint64_t maximumDecodedBytes = 256ULL * 1024 * 1024;
};

struct ImageHeader {
  ImageFormat format;
  std::uint32_t width;
  std::uint32_t height;
  std::uint8_t exifOrientation = 1;
  bool animated = false;
  // Conservative bytes-per-pixel estimates used before codec allocation. For
  // 16-bit PNG this includes the temporary 8-bit conversion destination.
  std::uint8_t peakDecodedBytesPerPixel = 4;
};

struct InspectedImageFile {
  ImageHeader header;
  std::uint64_t fileBytes;
};

struct DecodedImage {
  std::uint32_t width;
  std::uint32_t height;
  PixelFormat pixelFormat;
  std::vector<std::uint8_t> pixels;
};

struct DecodedImageFile {
  InspectedImageFile inspected;
  DecodedImage image;
};

class ImageDecodeError : public std::runtime_error {
 public:
  ImageDecodeError(DecodeErrorCode code, std::string message);
  [[nodiscard]] DecodeErrorCode code() const noexcept;

 private:
  DecodeErrorCode code_;
};

[[nodiscard]] ImageHeader probeImageHeader(std::span<const std::uint8_t> header);
void validateImageHeader(const ImageHeader& header, const ImageDecodeLimits& limits);
[[nodiscard]] InspectedImageFile inspectImageFile(
    const std::filesystem::path& path, const ImageDecodeLimits& limits = {});

class ImageDecoder {
 public:
  virtual ~ImageDecoder() = default;
  [[nodiscard]] virtual InspectedImageFile inspect(
      const std::filesystem::path& path, const ImageDecodeLimits& limits = {}) const = 0;
  [[nodiscard]] virtual DecodedImage decodeFirstFrame(
      const std::filesystem::path& path, const ImageDecodeLimits& limits = {}) const = 0;
  [[nodiscard]] virtual DecodedImageFile decodeFirstFrameWithMetadata(
      const std::filesystem::path& path,
      const ImageDecodeLimits& limits = {}) const {
    return {inspect(path, limits), decodeFirstFrame(path, limits)};
  }
  [[nodiscard]] virtual DecodedImage decodeFirstFrameForThumbnail(
      const std::filesystem::path& path, std::uint32_t targetMaximumEdge,
      double maximumAspectRatio,
      const ImageDecodeLimits& limits = {}) const {
    static_cast<void>(targetMaximumEdge);
    static_cast<void>(maximumAspectRatio);
    return decodeFirstFrame(path, limits);
  }
};

[[nodiscard]] const ImageDecoder& opencvImageDecoder();
[[nodiscard]] std::vector<std::uint8_t> encodeJpegThumbnail(
    const DecodedImage& image, std::uint32_t maximumEdge = 320,
    int quality = 82);
[[nodiscard]] std::vector<std::uint8_t> encodeVisibleJpegThumbnail(
    const DecodedImage& image, std::uint32_t maximumEdge, int quality,
    double maximumAspectRatio);

}  // namespace tagger::inference
