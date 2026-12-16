#include "tagger/service/source_pixel_format.hpp"
#include "tagger/core/portable_path.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

namespace tagger::service {
namespace {

using Byte = std::uint8_t;

bool readByte(std::istream& stream, Byte& value) {
  char byte = 0;
  if (!stream.get(byte)) return false;
  value = static_cast<Byte>(static_cast<unsigned char>(byte));
  return true;
}

bool readBigEndian16(std::istream& stream, std::uint16_t& value) {
  Byte high = 0;
  Byte low = 0;
  if (!readByte(stream, high) || !readByte(stream, low)) return false;
  value = static_cast<std::uint16_t>((static_cast<unsigned>(high) << 8U) | low);
  return true;
}

bool isStartOfFrame(Byte marker) {
  switch (marker) {
    case 0xc0:
    case 0xc1:
    case 0xc2:
    case 0xc3:
    case 0xc5:
    case 0xc6:
    case 0xc7:
    case 0xc9:
    case 0xca:
    case 0xcb:
    case 0xcd:
    case 0xce:
    case 0xcf: return true;
    default: return false;
  }
}

std::optional<std::string> jpegPixelFormat(std::istream& stream) {
  Byte first = 0;
  Byte second = 0;
  if (!readByte(stream, first) || !readByte(stream, second) || first != 0xff ||
      second != 0xd8) {
    return std::nullopt;
  }

  while (stream) {
    Byte prefix = 0;
    do {
      if (!readByte(stream, prefix)) return std::nullopt;
    } while (prefix != 0xff);

    Byte marker = 0xff;
    while (marker == 0xff) {
      if (!readByte(stream, marker)) return std::nullopt;
    }
    if (marker == 0xd9 || marker == 0xda) return std::nullopt;
    if (marker == 0x01 || (marker >= 0xd0 && marker <= 0xd8)) continue;

    std::uint16_t length = 0;
    if (!readBigEndian16(stream, length) || length < 2) return std::nullopt;
    if (!isStartOfFrame(marker)) {
      stream.seekg(static_cast<std::streamoff>(length - 2), std::ios::cur);
      continue;
    }

    Byte precision = 0;
    std::uint16_t height = 0;
    std::uint16_t width = 0;
    Byte componentCount = 0;
    if (!readByte(stream, precision) || !readBigEndian16(stream, height) ||
        !readBigEndian16(stream, width) || !readByte(stream, componentCount) ||
        precision == 0 || width == 0 || height == 0) {
      return std::nullopt;
    }
    if (componentCount == 1) {
      return "Gray" + std::to_string(precision);
    }
    if (componentCount == 4) {
      return "CMYK" + std::to_string(static_cast<unsigned>(precision) * 4U);
    }
    if (componentCount != 3) return std::nullopt;

    std::array<Byte, 3> ids{};
    std::array<Byte, 3> horizontal{};
    std::array<Byte, 3> vertical{};
    for (std::size_t index = 0; index < 3; ++index) {
      Byte sampling = 0;
      Byte table = 0;
      if (!readByte(stream, ids[index]) || !readByte(stream, sampling) ||
          !readByte(stream, table)) {
        return std::nullopt;
      }
      horizontal[index] = sampling >> 4U;
      vertical[index] = sampling & 0x0fU;
      if (horizontal[index] == 0 || vertical[index] == 0) return std::nullopt;
    }
    if ((ids[0] == 'R' || ids[0] == 'r') &&
        (ids[1] == 'G' || ids[1] == 'g') &&
        (ids[2] == 'B' || ids[2] == 'b')) {
      return "RGB" + std::to_string(static_cast<unsigned>(precision) * 3U);
    }

    if (horizontal[1] != horizontal[2] || vertical[1] != vertical[2]) {
      return "YUV";
    }
    const unsigned chromaHorizontal = horizontal[1];
    const unsigned chromaVertical = vertical[1];
    if (horizontal[0] % chromaHorizontal != 0 ||
        vertical[0] % chromaVertical != 0) {
      return "YUV";
    }
    const unsigned horizontalRatio = horizontal[0] / chromaHorizontal;
    const unsigned verticalRatio = vertical[0] / chromaVertical;
    if (horizontalRatio == 1 && verticalRatio == 1) return "YUV444";
    if (horizontalRatio == 2 && verticalRatio == 1) return "YUV422";
    if (horizontalRatio == 2 && verticalRatio == 2) return "YUV420";
    if (horizontalRatio == 1 && verticalRatio == 2) return "YUV440";
    if (horizontalRatio == 4 && verticalRatio == 1) return "YUV411";
    return "YUV";
  }
  return std::nullopt;
}

bool validPngDepth(Byte colorType, unsigned depth) {
  switch (colorType) {
    case 0:
      return depth == 1 || depth == 2 || depth == 4 || depth == 8 || depth == 16;
    case 2:
    case 4:
    case 6: return depth == 8 || depth == 16;
    case 3: return depth == 1 || depth == 2 || depth == 4 || depth == 8;
    default: return false;
  }
}

std::optional<std::string> pngPixelFormat(const std::array<Byte, 32>& bytes,
                                          std::size_t count) {
  constexpr std::array<Byte, 8> signature{0x89, 0x50, 0x4e, 0x47,
                                          0x0d, 0x0a, 0x1a, 0x0a};
  if (count < 26 || !std::equal(signature.begin(), signature.end(), bytes.begin()) ||
      bytes[12] != 'I' || bytes[13] != 'H' || bytes[14] != 'D' ||
      bytes[15] != 'R') {
    return std::nullopt;
  }
  const unsigned depth = bytes[24];
  const Byte colorType = bytes[25];
  if (!validPngDepth(colorType, depth)) return std::nullopt;
  switch (colorType) {
    case 0: return "Gray" + std::to_string(depth);
    case 2: return "RGB" + std::to_string(depth * 3U);
    case 3: return "Indexed" + std::to_string(depth);
    case 4: return "GrayAlpha" + std::to_string(depth * 2U);
    case 6: return "RGBA" + std::to_string(depth * 4U);
    default: return std::nullopt;
  }
}

}  // namespace

std::optional<std::string> sourcePixelFormat(
    const std::filesystem::path& path) noexcept {
  try {
    std::ifstream stream(core::pathForFilesystem(path), std::ios::binary);
    if (!stream) return std::nullopt;
    std::array<Byte, 32> header{};
    stream.read(reinterpret_cast<char*>(header.data()),
                static_cast<std::streamsize>(header.size()));
    const auto count = static_cast<std::size_t>(stream.gcount());
    if (const auto png = pngPixelFormat(header, count)) return png;
    stream.clear();
    stream.seekg(0);
    return jpegPixelFormat(stream);
  } catch (...) {
    return std::nullopt;
  }
}

}  // namespace tagger::service
