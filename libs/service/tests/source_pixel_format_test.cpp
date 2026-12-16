#include "tagger/service/source_pixel_format.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {

void require(bool condition, std::string_view message) {
  if (!condition) throw std::runtime_error(std::string(message));
}

void write(const std::filesystem::path& path,
           const std::vector<std::uint8_t>& bytes) {
  std::ofstream stream(path, std::ios::binary | std::ios::trunc);
  stream.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
  if (!stream) throw std::runtime_error("pixel format fixture write failed");
}

std::vector<std::uint8_t> jpeg(std::uint8_t ySampling,
                               std::uint8_t chromaSampling) {
  return {0xff, 0xd8, 0xff, 0xe0, 0x00, 0x02,
          0xff, 0xc0, 0x00, 0x11, 0x08, 0x00, 0x10, 0x00, 0x10, 0x03,
          0x01, ySampling, 0x00, 0x02, chromaSampling, 0x00,
          0x03, chromaSampling, 0x00, 0xff, 0xd9};
}

std::vector<std::uint8_t> jpegWithComponents(std::uint8_t precision,
                                             std::uint8_t componentCount) {
  const auto segmentLength = static_cast<std::uint16_t>(8U + componentCount * 3U);
  std::vector<std::uint8_t> bytes{
      0xff, 0xd8, 0xff, 0xc0,
      static_cast<std::uint8_t>(segmentLength >> 8U),
      static_cast<std::uint8_t>(segmentLength & 0xffU),
      precision, 0x00, 0x10, 0x00, 0x10, componentCount};
  for (std::uint8_t component = 0; component < componentCount; ++component) {
    bytes.insert(bytes.end(),
                 {static_cast<std::uint8_t>(component + 1U), 0x11, 0x00});
  }
  bytes.insert(bytes.end(), {0xff, 0xd9});
  return bytes;
}

std::vector<std::uint8_t> rgbJpeg() {
  auto bytes = jpeg(0x11, 0x11);
  bytes[16] = 'R';
  bytes[19] = 'G';
  bytes[22] = 'B';
  return bytes;
}

std::vector<std::uint8_t> asymmetricJpeg() {
  auto bytes = jpeg(0x22, 0x11);
  bytes[23] = 0x21;
  return bytes;
}

std::vector<std::uint8_t> png(std::uint8_t depth, std::uint8_t colorType) {
  return {0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a,
          0x00, 0x00, 0x00, 0x0d, 'I', 'H', 'D', 'R',
          0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
          depth, colorType, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
}

}  // namespace

int main(int argc, char** argv) {
  const auto root = std::filesystem::temp_directory_path() /
                    "tagger-source-pixel-format-test";
  std::filesystem::remove_all(root);
  std::filesystem::create_directories(root);
  try {
    write(root / "420.jpg", jpeg(0x22, 0x11));
    write(root / "422.jpg", jpeg(0x21, 0x11));
    write(root / "444.jpg", jpeg(0x11, 0x11));
    write(root / "440.jpg", jpeg(0x12, 0x11));
    write(root / "411.jpg", jpeg(0x41, 0x11));
    write(root / "rgb.jpg", rgbJpeg());
    write(root / "gray.jpg", jpegWithComponents(8, 1));
    write(root / "cmyk.jpg", jpegWithComponents(8, 4));
    write(root / "invalid-sampling.jpg", jpeg(0x22, 0x00));
    write(root / "asymmetric-sampling.jpg", asymmetricJpeg());
    write(root / "nonintegral-sampling.jpg", jpeg(0x32, 0x21));
    write(root / "rgba.png", png(8, 6));
    write(root / "rgb.png", png(8, 2));
    write(root / "gray.png", png(8, 0));
    write(root / "indexed.png", png(8, 3));
    write(root / "gray-alpha.png", png(8, 4));
    write(root / "invalid-rgba-depth.png", png(4, 6));
    require(tagger::service::sourcePixelFormat(root / "420.jpg") == "YUV420",
            "JPEG 4:2:0 sampling was not detected");
    require(tagger::service::sourcePixelFormat(root / "422.jpg") == "YUV422",
            "JPEG 4:2:2 sampling was not detected");
    require(tagger::service::sourcePixelFormat(root / "444.jpg") == "YUV444",
            "JPEG 4:4:4 sampling was not detected");
    require(tagger::service::sourcePixelFormat(root / "440.jpg") == "YUV440",
            "JPEG 4:4:0 sampling was not detected");
    require(tagger::service::sourcePixelFormat(root / "411.jpg") == "YUV411",
            "JPEG 4:1:1 sampling was not detected");
    require(tagger::service::sourcePixelFormat(root / "rgb.jpg") == "RGB24",
            "JPEG RGB component IDs were not detected");
    require(tagger::service::sourcePixelFormat(root / "gray.jpg") == "Gray8",
            "JPEG grayscale format was not detected");
    require(tagger::service::sourcePixelFormat(root / "cmyk.jpg") == "CMYK32",
            "JPEG CMYK format was not detected");
    require(!tagger::service::sourcePixelFormat(root / "invalid-sampling.jpg"),
            "invalid JPEG sampling unexpectedly had a pixel format");
    require(tagger::service::sourcePixelFormat(root / "asymmetric-sampling.jpg") ==
                "YUV",
            "asymmetric JPEG chroma sampling was misclassified");
    require(tagger::service::sourcePixelFormat(root / "nonintegral-sampling.jpg") ==
                "YUV",
            "nonintegral JPEG sampling was misclassified");
    require(tagger::service::sourcePixelFormat(root / "rgba.png") == "RGBA32",
            "PNG RGBA format was not detected");
    require(tagger::service::sourcePixelFormat(root / "rgb.png") == "RGB24",
            "PNG RGB format was not detected");
    require(tagger::service::sourcePixelFormat(root / "gray.png") == "Gray8",
            "PNG grayscale format was not detected");
    require(tagger::service::sourcePixelFormat(root / "indexed.png") == "Indexed8",
            "PNG indexed format was not detected");
    require(tagger::service::sourcePixelFormat(root / "gray-alpha.png") ==
                "GrayAlpha16",
            "PNG grayscale alpha format was not detected");
    require(!tagger::service::sourcePixelFormat(root / "invalid-rgba-depth.png"),
            "invalid PNG color depth unexpectedly had a pixel format");
    require(!tagger::service::sourcePixelFormat(root / "missing.jpg"),
            "missing source unexpectedly had a pixel format");
  } catch (...) {
    std::filesystem::remove_all(root);
    throw;
  }
  std::filesystem::remove_all(root);
  if (argc == 2) {
    require(tagger::service::sourcePixelFormat(argv[1]) == "YUV420",
            "external JPEG was not detected as YUV420");
  }
}
