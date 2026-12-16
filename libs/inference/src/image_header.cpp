#include "tagger/inference/image_decoder.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>

namespace tagger::inference {
namespace {

std::uint16_t readBe16(std::span<const std::uint8_t> data, std::size_t offset) {
  if (offset + 2 > data.size()) {
    throw ImageDecodeError(DecodeErrorCode::invalidHeader, "truncated image header");
  }
  return static_cast<std::uint16_t>((data[offset] << 8U) | data[offset + 1]);
}

std::uint32_t readBe32(std::span<const std::uint8_t> data, std::size_t offset) {
  if (offset + 4 > data.size()) {
    throw ImageDecodeError(DecodeErrorCode::invalidHeader, "truncated image header");
  }
  return (static_cast<std::uint32_t>(data[offset]) << 24U) |
         (static_cast<std::uint32_t>(data[offset + 1]) << 16U) |
         (static_cast<std::uint32_t>(data[offset + 2]) << 8U) | data[offset + 3];
}

std::uint32_t readLe24(std::span<const std::uint8_t> data, std::size_t offset) {
  if (offset + 3 > data.size()) {
    throw ImageDecodeError(DecodeErrorCode::invalidHeader, "truncated image header");
  }
  return data[offset] | (static_cast<std::uint32_t>(data[offset + 1]) << 8U) |
         (static_cast<std::uint32_t>(data[offset + 2]) << 16U);
}

std::uint32_t readLe32(std::span<const std::uint8_t> data, std::size_t offset) {
  if (offset + 4 > data.size()) {
    throw ImageDecodeError(DecodeErrorCode::invalidHeader, "truncated image header");
  }
  return data[offset] | (static_cast<std::uint32_t>(data[offset + 1]) << 8U) |
         (static_cast<std::uint32_t>(data[offset + 2]) << 16U) |
         (static_cast<std::uint32_t>(data[offset + 3]) << 24U);
}

std::uint8_t parseExifOrientation(std::span<const std::uint8_t> exif) {
  if (exif.size() < 14 || !std::equal(exif.begin(), exif.begin() + 6,
                                      std::begin("Exif\0\0") )) {
    return 1;
  }
  const std::size_t tiff = 6;
  const bool little = exif[tiff] == 'I' && exif[tiff + 1] == 'I';
  const bool big = exif[tiff] == 'M' && exif[tiff + 1] == 'M';
  if (!little && !big) {
    return 1;
  }
  auto read16 = [&](std::size_t offset) -> std::uint16_t {
    if (offset + 2 > exif.size()) throw ImageDecodeError(DecodeErrorCode::invalidHeader, "truncated EXIF header");
    return little ? static_cast<std::uint16_t>(exif[offset] | (exif[offset + 1] << 8U))
                  : static_cast<std::uint16_t>((exif[offset] << 8U) | exif[offset + 1]);
  };
  auto read32 = [&](std::size_t offset) -> std::uint32_t {
    if (offset + 4 > exif.size()) throw ImageDecodeError(DecodeErrorCode::invalidHeader, "truncated EXIF header");
    if (little) return exif[offset] | (static_cast<std::uint32_t>(exif[offset + 1]) << 8U) |
                       (static_cast<std::uint32_t>(exif[offset + 2]) << 16U) |
                       (static_cast<std::uint32_t>(exif[offset + 3]) << 24U);
    return (static_cast<std::uint32_t>(exif[offset]) << 24U) |
           (static_cast<std::uint32_t>(exif[offset + 1]) << 16U) |
           (static_cast<std::uint32_t>(exif[offset + 2]) << 8U) | exif[offset + 3];
  };
  if (read16(tiff + 2) != 42) return 1;
  const std::size_t ifd = tiff + read32(tiff + 4);
  const std::uint16_t count = read16(ifd);
  for (std::uint16_t index = 0; index < count; ++index) {
    const std::size_t entry = ifd + 2 + static_cast<std::size_t>(index) * 12;
    if (entry + 12 > exif.size()) throw ImageDecodeError(DecodeErrorCode::invalidHeader, "truncated EXIF IFD");
    if (read16(entry) == 0x0112 && read16(entry + 2) == 3 && read32(entry + 4) == 1) {
      const std::uint16_t orientation = read16(entry + 8);
      return orientation >= 1 && orientation <= 8 ? static_cast<std::uint8_t>(orientation) : 1;
    }
  }
  return 1;
}

ImageHeader probeJpeg(std::span<const std::uint8_t> data) {
  std::size_t offset = 2;
  std::uint8_t orientation = 1;
  while (offset + 4 <= data.size()) {
    if (data[offset] != 0xff) {
      throw ImageDecodeError(DecodeErrorCode::invalidHeader, "invalid JPEG marker");
    }
    while (offset < data.size() && data[offset] == 0xff) ++offset;
    if (offset >= data.size()) break;
    const std::uint8_t marker = data[offset++];
    if (marker == 0xd8 || marker == 0xd9) continue;
    if (marker == 0xda) break;
    const std::uint16_t length = readBe16(data, offset);
    if (length < 2 || offset + length > data.size()) {
      throw ImageDecodeError(DecodeErrorCode::invalidHeader, "truncated JPEG segment");
    }
    const std::size_t payload = offset + 2;
    if (marker == 0xe1) {
      orientation = parseExifOrientation(data.subspan(payload, length - 2));
    }
    const bool sof = (marker >= 0xc0 && marker <= 0xc3) ||
                     (marker >= 0xc5 && marker <= 0xc7) ||
                     (marker >= 0xc9 && marker <= 0xcb) ||
                     (marker >= 0xcd && marker <= 0xcf);
    if (sof) {
      if (length < 7) throw ImageDecodeError(DecodeErrorCode::invalidHeader, "invalid JPEG SOF");
      return {ImageFormat::jpeg, readBe16(data, payload + 3), readBe16(data, payload + 1), orientation, false};
    }
    offset += length;
  }
  throw ImageDecodeError(DecodeErrorCode::invalidHeader, "JPEG dimensions were not found in probe window");
}

}  // namespace

ImageDecodeError::ImageDecodeError(DecodeErrorCode code, std::string message)
    : std::runtime_error(std::move(message)), code_(code) {}

DecodeErrorCode ImageDecodeError::code() const noexcept { return code_; }

ImageHeader probeImageHeader(std::span<const std::uint8_t> data) {
  if (data.size() >= 26 && data[0] == 0x89 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G' &&
      data[12] == 'I' && data[13] == 'H' && data[14] == 'D' && data[15] == 'R') {
    const std::uint8_t bitDepth = data[24];
    const std::uint8_t colorType = data[25];
    std::uint8_t channels = 4;
    switch (colorType) {
      case 0: channels = 1; break;       // grayscale
      case 2: channels = 3; break;       // truecolor
      case 3: channels = 4; break;       // palette (OpenCV expands to BGRA)
      // OpenCV expands grayscale+alpha PNGs to BGRA on unchanged decode.
      case 4: channels = 4; break;       // grayscale + alpha
      case 6: channels = 4; break;       // truecolor + alpha
      default: break;                     // retain conservative default
    }
    // OpenCV's unchanged PNG path preserves 16-bit samples. During the
    // decoder's conversion to 8-bit, source and destination coexist.
    const std::uint8_t peakBytes = bitDepth == 16
        ? static_cast<std::uint8_t>(channels * 3U)
        : channels;
    return {ImageFormat::png, readBe32(data, 16), readBe32(data, 20), 1, false,
            peakBytes};
  }
  if (data.size() >= 10 && data[0] == 'G' && data[1] == 'I' && data[2] == 'F' &&
      data[3] == '8' && (data[4] == '7' || data[4] == '9') && data[5] == 'a') {
    const std::uint32_t width = data[6] | (static_cast<std::uint32_t>(data[7]) << 8U);
    const std::uint32_t height = data[8] | (static_cast<std::uint32_t>(data[9]) << 8U);
    return {ImageFormat::gif, width, height, 1, true};
  }
  if (data.size() >= 2 && data[0] == 0xff && data[1] == 0xd8) return probeJpeg(data);
  if (data.size() >= 30 && std::equal(data.begin(), data.begin() + 4, std::begin("RIFF")) &&
      std::equal(data.begin() + 8, data.begin() + 12, std::begin("WEBP"))) {
    if (std::equal(data.begin() + 12, data.begin() + 16, std::begin("VP8X"))) {
      const bool animated = (data[20] & 0x02U) != 0;
      return {ImageFormat::webp, readLe24(data, 24) + 1, readLe24(data, 27) + 1, 1, animated};
    }
    if (std::equal(data.begin() + 12, data.begin() + 16, std::begin("VP8L"))) {
      const std::uint32_t bits = readLe32(data, 21);
      return {ImageFormat::webp, (bits & 0x3fffU) + 1, ((bits >> 14U) & 0x3fffU) + 1, 1, false};
    }
    if (std::equal(data.begin() + 12, data.begin() + 16, std::begin("VP8 ")) &&
        data.size() >= 30 && data[23] == 0x9d && data[24] == 0x01 && data[25] == 0x2a) {
      const std::uint32_t width = (data[26] | (static_cast<std::uint32_t>(data[27]) << 8U)) & 0x3fffU;
      const std::uint32_t height = (data[28] | (static_cast<std::uint32_t>(data[29]) << 8U)) & 0x3fffU;
      return {ImageFormat::webp, width, height, 1, false};
    }
  }
  throw ImageDecodeError(DecodeErrorCode::unsupportedFormat, "unsupported image format");
}

void validateImageHeader(const ImageHeader& header, const ImageDecodeLimits& limits) {
  if (header.width == 0 || header.height == 0) {
    throw ImageDecodeError(DecodeErrorCode::invalidHeader, "image dimensions must be greater than zero");
  }
  if (header.width > limits.maximumDimension || header.height > limits.maximumDimension) {
    throw ImageDecodeError(DecodeErrorCode::dimensionLimitExceeded, "image dimension limit exceeded");
  }
  const std::uint64_t pixels = static_cast<std::uint64_t>(header.width) * header.height;
  if (pixels > limits.maximumPixels) {
    throw ImageDecodeError(DecodeErrorCode::pixelLimitExceeded, "image pixel limit exceeded");
  }
  const std::uint64_t bytesPerPixel =
      std::max<std::uint8_t>(header.peakDecodedBytesPerPixel, 1);
  if (pixels > limits.maximumDecodedBytes / bytesPerPixel) {
    throw ImageDecodeError(DecodeErrorCode::memoryLimitExceeded, "image decoded memory limit exceeded");
  }
}

}  // namespace tagger::inference
