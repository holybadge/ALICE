#include "tagger/service/image_color_analysis.hpp"

#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

void require(bool condition, std::string_view message) {
  if (!condition) throw std::runtime_error(std::string(message));
}

void requireNear(double actual, double expected, double tolerance,
                 std::string_view message) {
  require(std::abs(actual - expected) <= tolerance, message);
}

tagger::catalog::NewImageAsset analyze(
    tagger::inference::PixelFormat format, std::uint32_t width,
    std::uint32_t height, std::vector<std::uint8_t> pixels) {
  tagger::inference::DecodedImage decoded{width, height, format,
                                          std::move(pixels)};
  tagger::catalog::NewImageAsset image;
  tagger::service::applyImageColorAnalysis(decoded, image);
  return image;
}

const tagger::catalog::ColorSwatch* findSwatch(
    const tagger::catalog::NewImageAsset& image, std::uint32_t rgb) {
  for (const auto& color : image.dominantColors) {
    // Compare channel-wise with a tolerance because cluster centroids
    // round to 24-bit output.
    const int delta =
        std::abs(static_cast<int>((color.rgb >> 16) & 0xFF) -
                 static_cast<int>((rgb >> 16) & 0xFF)) +
        std::abs(static_cast<int>((color.rgb >> 8) & 0xFF) -
                 static_cast<int>((rgb >> 8) & 0xFF)) +
        std::abs(static_cast<int>(color.rgb & 0xFF) -
                 static_cast<int>(rgb & 0xFF));
    if (delta <= 48) return &color;
  }
  return nullptr;
}

}  // namespace

int main() {
  using tagger::inference::PixelFormat;

  // Every decoded channel value must round-trip, including the sRGB transfer
  // function's branch between 10 and 11. Mixed channels exercise BGR ordering;
  // gray and BGRA also use the cached transfer values without quantization.
  for (std::uint32_t value = 0; value < 256; ++value) {
    const auto channel = static_cast<std::uint8_t>(value);
    const auto grayPixel = analyze(PixelFormat::gray8, 1, 1, {channel});
    require(grayPixel.dominantColors.size() == 1 &&
                grayPixel.dominantColors[0].rgb == value * 0x010101U,
            "8-bit gray channel did not round-trip through color analysis");
    const auto red = static_cast<std::uint8_t>((value * 37U) & 0xffU);
    const auto green = static_cast<std::uint8_t>((value * 73U) & 0xffU);
    const auto expectedRgb = (static_cast<std::uint32_t>(red) << 16U) |
                             (static_cast<std::uint32_t>(green) << 8U) |
                             value;
    const auto bgrPixel =
        analyze(PixelFormat::bgr8, 1, 1, {channel, green, red});
    const auto bgraPixel =
        analyze(PixelFormat::bgra8, 1, 1, {channel, green, red, 1});
    require(bgrPixel.dominantColors.size() == 1 &&
                bgrPixel.dominantColors[0].rgb == expectedRgb,
            "8-bit BGR channels did not round-trip through color analysis");
    require(bgraPixel.dominantColors.size() == 1 &&
                bgraPixel.dominantColors[0].rgb == expectedRgb,
            "partial-alpha BGRA changed the original pixel color");
    require(bgrPixel.primaryOklabL == bgraPixel.primaryOklabL &&
                bgrPixel.primaryOklabA == bgraPixel.primaryOklabA &&
                bgrPixel.primaryOklabB == bgraPixel.primaryOklabB,
            "BGR and partial-alpha BGRA produced different Oklab values");
  }

  // Pure gray: the only color is achromatic, so the palette collapses to a
  // single bucket-12 (black-and-white) swatch.
  const auto gray = analyze(PixelFormat::gray8, 2, 1, {128, 128});
  require(gray.dominantColors.size() == 1,
          "gray image should have one dominant color");
  require(gray.dominantColors[0].rank == 0,
          "gray dominant color rank is incorrect");
  requireNear(gray.dominantColors[0].weight, 1.0, 1e-9,
              "gray dominant color weight is incorrect");
  require(gray.colorBucket == 12,
          "gray dominant color bucket is incorrect");
  requireNear(*gray.saturation, 0.0, 1e-6, "gray saturation is incorrect");
  require(findSwatch(gray, 0x808080U) != nullptr,
          "gray dominant color should stay near the input gray");

  // Half red / half blue: two chromatic clusters survive with roughly equal
  // weights and dense, ordered ranks.
  const auto split =
      analyze(PixelFormat::bgr8, 2, 1, {0, 0, 255, 255, 0, 0});
  require(split.dominantColors.size() == 2,
          "red/blue split should produce two dominant colors");
  require(findSwatch(split, 0xff0000U) != nullptr,
          "red half was not extracted as a dominant color");
  require(findSwatch(split, 0x0000ffU) != nullptr,
          "blue half was not extracted as a dominant color");
  requireNear(split.dominantColors[0].weight, 0.5, 0.2,
              "red/blue weights should be balanced");
  requireNear(split.dominantColors[1].weight, 0.5, 0.2,
              "red/blue weights should be balanced");
  requireNear(split.dominantColors[0].weight +
                  split.dominantColors[1].weight,
              1.0, 1e-6, "dominant color weights should sum to 1");
  for (std::size_t index = 0; index < split.dominantColors.size(); ++index) {
    require(split.dominantColors[index].rank == static_cast<int>(index),
            "dominant color ranks must be dense and ordered");
  }
  require(*split.colorBucket == 0 || *split.colorBucket == 8,
          "red/blue primary bucket is incorrect");


  // A mostly-white image with a small saturated red region: the prominent
  // small-area color must survive as a dominant color, which is the core
  // promise of the saliency-based method over a plain pixel average.
  std::vector<std::uint8_t> prominent(10 * 10 * 3, 255);
  for (int y = 0; y < 2; ++y) {
    for (int x = 0; x < 2; ++x) {
      const std::size_t offset = (static_cast<std::size_t>(y) * 10 + x) * 3;
      prominent[offset] = 0;
      prominent[offset + 1] = 0;
      prominent[offset + 2] = 255;
    }
  }
  const auto salient = analyze(PixelFormat::bgr8, 10, 10, prominent);
  require(findSwatch(salient, 0xff0000U) != nullptr,
          "small salient red region was not preserved");
  require(findSwatch(salient, 0xffffffU) != nullptr,
          "large white background was not preserved");

  // Fully transparent pixels are excluded from the palette; the transparent
  // ratio still counts every sampled pixel.
  const auto bgra =
      analyze(PixelFormat::bgra8, 2, 1, {0, 0, 255, 255, 255, 0, 0, 0});
  require(bgra.dominantColors.size() == 1,
          "transparent pixels must not create dominant colors");
  require(findSwatch(bgra, 0xff0000U) != nullptr,
          "opaque red pixel was not extracted");
  requireNear(bgra.transparentRatio.value_or(1.0), 0.5, 1e-9,
              "BGRA transparency ratio is incorrect");

  // The fixed sample bound still applies to very wide images.
  constexpr std::uint32_t kLargeWidth = 65'537;
  std::vector<std::uint8_t> large(static_cast<std::size_t>(kLargeWidth) * 4U,
                                  0U);
  for (std::size_t offset = 0; offset < large.size(); offset += 4) {
    large[offset + 2] = 255;
    large[offset + 3] = 255;
  }
  large.back() = 0;
  const auto sampled =
      analyze(PixelFormat::bgra8, kLargeWidth, 1, std::move(large));
  require(sampled.dominantColors.size() == 1,
          "bounded large-image sampling changed the palette size");
  require(findSwatch(sampled, 0xff0000U) != nullptr,
          "bounded large-image sampling changed the dominant color");
  requireNear(*sampled.transparentRatio, 1.0 / 32'769.0, 1e-12,
              "large-image sampling exceeded its fixed sample bound");
  requireNear(sampled.dominantColors[0].weight, 1.0, 1e-9,
              "large-image dominant weight is incorrect");
}
