#include "tagger/inference/image_decoder.hpp"
#include "tagger/inference/opencv_image_preprocessor.hpp"

#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

#include <opencv2/imgcodecs.hpp>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "tagger/core/portable_path.hpp"

namespace {
using namespace tagger::inference;

void require(bool value, std::string_view message) {
  if (!value) throw std::runtime_error(std::string(message));
}

template <typename Function>
void requireCode(Function&& function, DecodeErrorCode code) {
  try { function(); } catch (const ImageDecodeError& error) {
    require(error.code() == code, "unexpected decode error code");
    return;
  }
  throw std::runtime_error("expected ImageDecodeError");
}

template <typename Function>
void requireInvalidArgument(Function&& function) {
  try { function(); } catch (const std::invalid_argument&) { return; }
  throw std::runtime_error("expected invalid_argument");
}

void requireValues(std::span<const float> actual, std::span<const float> expected) {
  require(actual.size() == expected.size(), "preprocessed tensor size mismatch");
  for (std::size_t index = 0; index < actual.size(); ++index) {
    require(std::abs(actual[index] - expected[index]) < 0.001F,
            "preprocessed tensor value mismatch");
  }
}

void testHeadersAndLimits() {
  std::array<std::uint8_t, 26> png{0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a,
                                   0, 0, 0, 13, 'I', 'H', 'D', 'R',
                                   0, 0, 0, 10, 0, 0, 0, 20, 8, 6};
  const ImageHeader pngHeader = probeImageHeader(png);
  require(pngHeader.format == ImageFormat::png && pngHeader.width == 10 && pngHeader.height == 20,
          "PNG dimensions were not parsed");

  const std::array<std::uint8_t, 10> gif{'G', 'I', 'F', '8', '9', 'a', 160, 0, 120, 0};
  const ImageHeader gifHeader = probeImageHeader(gif);
  require(gifHeader.format == ImageFormat::gif && gifHeader.animated, "GIF header was not parsed");

  ImageDecodeLimits limits;
  limits.maximumPixels = 100;
  requireCode([&] { validateImageHeader(pngHeader, limits); }, DecodeErrorCode::pixelLimitExceeded);
  requireCode(
      [] {
        static_cast<void>(
            probeImageHeader(std::array<std::uint8_t, 4>{'n', 'o', 'p', 'e'}));
      },
      DecodeErrorCode::unsupportedFormat);
}

void testPreprocessorContracts() {
  const InputTensorSpec onePixel{TensorLayout::nhwc, 1, 1, 3};

  EmbeddingImagePreprocess bilinear;
  bilinear.resizeMode = EmbeddingResizeMode::stretchBilinear;
  bilinear.rescale = 1;
  bilinear.mean = {0, 0, 0};
  bilinear.std = {1, 1, 1};
  const auto resized = preprocessEmbeddingImage(
      {4, 2, PixelFormat::gray8, {255, 0, 0, 0, 0, 0, 255, 0}},
      {TensorLayout::nchw, 3, 2, 3}, bilinear);
  // Pillow BILINEAR reference, downsampled horizontally and upsampled vertically.
  const std::array<float, 6> expectedPlane{109, 0, 73, 55, 36, 109};
  requireValues(resized.values().first(6), expectedPlane);

  const OwnedTensorInput gray = preprocessEvaWhiteSquare(
      {1, 1, PixelFormat::gray8, {42}}, onePixel);
  require(gray.spec() == onePixel, "grayscale preprocessing changed output spec");
  const std::array<float, 3> grayExpected{42, 42, 42};
  requireValues(gray.values(), grayExpected);

  const OwnedTensorInput bgr = preprocessEvaWhiteSquare(
      {1, 1, PixelFormat::bgr8, {10, 20, 30}}, onePixel);
  const std::array<float, 3> bgrExpected{10, 20, 30};
  requireValues(bgr.values(), bgrExpected);
  const OwnedTensorInput legacyBgr = preprocessEvaLegacyWhiteSquare(
      {1, 1, PixelFormat::bgr8, {10, 20, 30}}, onePixel);
  requireValues(legacyBgr.values(), bgrExpected);

  const std::array<std::array<std::uint8_t, 4>, 3> alphaPixels{{
      {10, 20, 30, 0}, {10, 20, 30, 128}, {10, 20, 30, 255},
  }};
  const std::array<std::array<float, 3>, 3> alphaExpected{{
      {255, 255, 255}, {132, 137, 142}, {10, 20, 30},
  }};
  for (std::size_t index = 0; index < alphaPixels.size(); ++index) {
    const auto& pixel = alphaPixels[index];
    const DecodedImage decoded{1, 1, PixelFormat::bgra8, {pixel.begin(), pixel.end()}};
    const OwnedTensorInput alpha = preprocessEvaWhiteSquare(decoded, onePixel);
    requireValues(alpha.values(), alphaExpected[index]);
    const OwnedTensorInput legacyAlpha = preprocessEvaLegacyWhiteSquare(decoded, onePixel);
    requireValues(legacyAlpha.values(), alphaExpected[index]);
  }

  requireInvalidArgument([&] {
    static_cast<void>(preprocessEvaWhiteSquare(
        {1, 1, PixelFormat::bgr8, {1, 2}}, onePixel));
  });
  requireInvalidArgument([&] {
    static_cast<void>(preprocessEvaWhiteSquare(
        {0, 1, PixelFormat::gray8, {}}, onePixel));
  });
  requireInvalidArgument([&] {
    static_cast<void>(preprocessEvaWhiteSquare(
        {1, 1, PixelFormat::gray8, {1}}, {TensorLayout::nchw, 1, 1, 3}));
  });

  const InputTensorSpec rectangular{TensorLayout::nhwc, 2, 3, 3};
  const OwnedTensorInput shaped = preprocessEvaWhiteSquare(
      {1, 1, PixelFormat::bgr8, {10, 20, 30}}, rectangular);
  require(shaped.spec() == rectangular && shaped.values().size() == 18,
          "preprocessor did not honor output shape/layout");
}

void testVisibleThumbnailCrop() {
  const DecodedImage wide{
      12, 2, PixelFormat::bgr8, std::vector<std::uint8_t>(12 * 2 * 3, 96)};
  const ImageHeader wideHeader = probeImageHeader(
      encodeVisibleJpegThumbnail(wide, 512, 80, 3.0));
  require(wideHeader.format == ImageFormat::jpeg && wideHeader.width == 6 &&
              wideHeader.height == 2,
          "wide visible thumbnail was not center-cropped to 3:1");

  const DecodedImage tall{
      2, 12, PixelFormat::gray8, std::vector<std::uint8_t>(2 * 12, 128)};
  const ImageHeader tallHeader = probeImageHeader(
      encodeVisibleJpegThumbnail(tall, 512, 80, 3.0));
  require(tallHeader.format == ImageFormat::jpeg && tallHeader.width == 2 &&
              tallHeader.height == 6,
          "tall visible thumbnail was not center-cropped to 1:3");

  const DecodedImage large{
      1200, 400, PixelFormat::gray8,
      std::vector<std::uint8_t>(1200 * 400, 160)};
  const ImageHeader boundedHeader = probeImageHeader(
      encodeVisibleJpegThumbnail(large, 512, 80, 3.0));
  require(std::max(boundedHeader.width, boundedHeader.height) == 512 &&
              boundedHeader.width <= boundedHeader.height * 3,
          "visible thumbnail did not honor its resolution and aspect bounds");

  requireInvalidArgument([&] {
    static_cast<void>(encodeVisibleJpegThumbnail(wide, 512, 80, 0.9));
  });
}

void testThumbnailCoverage() {
  // Bilinear point sampling misses all the black lines at this 4:1 scale.
  cv::Mat source(32, 64, CV_8UC4, cv::Scalar(0, 0, 255, 0));
  for (int x = 0; x < source.cols; x += 4) {
    source.col(x).setTo(cv::Scalar(0, 0, 0, 255));
  }
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto path = std::filesystem::temp_directory_path() /
      ("tagger-thumbnail-lines-" + std::to_string(nonce) + ".png");
  try {
    std::vector<std::uint8_t> encoded;
    require(cv::imencode(".png", source, encoded), "failed to encode line fixture");
    std::ofstream stream(path, std::ios::binary);
    stream.write(reinterpret_cast<const char*>(encoded.data()),
                 static_cast<std::streamsize>(encoded.size()));
    stream.close();
    const auto reduced = opencvImageDecoder().decodeFirstFrameForThumbnail(path, 16, 3.0);
    require(reduced.width == 16 && reduced.height == 8 &&
                reduced.pixelFormat == PixelFormat::bgra8,
            "unexpected line thumbnail format");
    for (std::size_t i = 0; i < reduced.pixels.size(); ++i) {
      const int expected = i % 4 == 3 ? 255 : 191;
      require(std::abs(reduced.pixels[i] - expected) <= 1,
              "thin lines vanished or transparent colors leaked into the thumbnail");
    }
    // A fractional footprint must preserve overall ink coverage too.
    const auto fractional = opencvImageDecoder().decodeFirstFrameForThumbnail(path, 13, 3.0);
    require(fractional.width == 13 && fractional.height == 7, "fractional crop changed");
    double sum = 0;
    for (std::size_t i = 0; i < fractional.pixels.size(); i += 4) {
      sum += fractional.pixels[i];
    }
    require(std::abs(sum / (13 * 7) - 191.25) < 1.0, "fractional coverage changed");
    std::filesystem::remove(path);
  } catch (...) {
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    throw;
  }
}

void testReducedJpegThumbnailDecode() {
  const DecodedImage source{
      2048, 512, PixelFormat::bgr8,
      std::vector<std::uint8_t>(2048 * 512 * 3, 112)};
  const auto jpeg = encodeJpegThumbnail(source, 2048, 80);
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const std::filesystem::path path = std::filesystem::temp_directory_path() /
      ("tagger-reduced-thumbnail-" + std::to_string(nonce) + ".jpg");
  try {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(reinterpret_cast<const char*>(jpeg.data()),
                 static_cast<std::streamsize>(jpeg.size()));
    stream.close();
    const DecodedImage reduced = opencvImageDecoder().decodeFirstFrameForThumbnail(
        path, 512, 3.0);
    require(std::max(reduced.width, reduced.height) == 512 &&
                reduced.width <= reduced.height * 3 &&
                reduced.height <= reduced.width * 3 &&
                reduced.pixelFormat == PixelFormat::bgr8,
            "large JPEG thumbnail decode did not return bounded visible pixels");
    std::filesystem::remove(path);
  } catch (...) {
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    throw;
  }
}

void testSixteenBitPngDecode() {
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto path = std::filesystem::temp_directory_path() /
      ("tagger-sixteen-bit-" + std::to_string(nonce) + ".png");
  const auto write = [&](const cv::Mat& source) {
    std::vector<std::uint8_t> encoded;
    require(cv::imencode(".png", source, encoded), "failed to encode 16-bit PNG fixture");
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(reinterpret_cast<const char*>(encoded.data()),
                 static_cast<std::streamsize>(encoded.size()));
    stream.close();
  };
  try {
    cv::Mat source(1, 2, CV_16UC4);
    source.at<cv::Vec4w>(0, 0) = cv::Vec4w(0, 257, 32768, 65535);
    source.at<cv::Vec4w>(0, 1) = cv::Vec4w(65535, 32768, 257, 0);
    write(source);
    const auto decoded = opencvImageDecoder().decodeFirstFrame(path);
    require(decoded.width == 2 && decoded.height == 1 &&
                decoded.pixelFormat == PixelFormat::bgra8,
            "16-bit PNG did not decode to BGRA8");
    require(decoded.pixels.size() == 8 && decoded.pixels[0] == 0 &&
                decoded.pixels[1] == 1 && decoded.pixels[2] == 128 &&
                decoded.pixels[3] == 255 && decoded.pixels[4] == 255 &&
                decoded.pixels[5] == 128 && decoded.pixels[6] == 1 &&
                decoded.pixels[7] == 0,
            "16-bit PNG samples were not mapped to 8-bit correctly");

    cv::Mat gray(1, 2, CV_16UC1);
    gray.at<std::uint16_t>(0, 0) = 257;
    gray.at<std::uint16_t>(0, 1) = 65535;
    write(gray);
    const auto grayDecoded = opencvImageDecoder().decodeFirstFrame(path);
    require(grayDecoded.pixelFormat == PixelFormat::gray8 && grayDecoded.pixels.size() == 2 &&
                grayDecoded.pixels[0] == 1 && grayDecoded.pixels[1] == 255,
            "16-bit grayscale PNG conversion failed");

    cv::Mat bgr(1, 1, CV_16UC3);
    bgr.at<cv::Vec3w>(0, 0) = cv::Vec3w(257, 32768, 65535);
    write(bgr);
    const auto bgrDecoded = opencvImageDecoder().decodeFirstFrame(path);
    require(bgrDecoded.pixelFormat == PixelFormat::bgr8 && bgrDecoded.pixels.size() == 3 &&
                bgrDecoded.pixels[0] == 1 && bgrDecoded.pixels[1] == 128 &&
                bgrDecoded.pixels[2] == 255,
            "16-bit BGR PNG conversion failed");

    cv::Mat four(2, 2, CV_16UC4, cv::Scalar(0, 0, 0, 0));
    write(four);
    ImageDecodeLimits tight;
    tight.maximumDecodedBytes = 47; // 4 pixels × (8-byte source + 4-byte output)
    requireCode([&] { static_cast<void>(opencvImageDecoder().decodeFirstFrame(path, tight)); },
                DecodeErrorCode::memoryLimitExceeded);
    tight.maximumDecodedBytes = 48;
    const auto bounded = opencvImageDecoder().decodeFirstFrame(path, tight);
    require(bounded.pixelFormat == PixelFormat::bgra8 && bounded.pixels.size() == 16,
            "16-bit PNG at conversion memory boundary did not decode");
    std::filesystem::remove(path);
  } catch (...) {
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    throw;
  }
}

void testBoundedFullFileRead() {
  // Exercise data beyond the 1 MiB header probe, including a non-ASCII path.
  // PNG is lossless, so every pixel must survive the bulk read unchanged.
  cv::Mat source(768, 768, CV_8UC3);
  std::uint32_t state = 0x514c4943U;
  for (std::size_t index = 0; index < source.total() * source.elemSize(); ++index) {
    state = state * 1664525U + 1013904223U;
    source.data[index] = static_cast<std::uint8_t>(state >> 24U);
  }
  std::vector<std::uint8_t> encoded;
  require(cv::imencode(".png", source, encoded), "could not create PNG read fixture");
  require(encoded.size() > 1024 * 1024, "PNG fixture must exceed the header probe");
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto path = std::filesystem::temp_directory_path() /
      tagger::core::pathFromPortableUtf8(
          "tagger-read-\xe5\x9b\xbe-" + std::to_string(nonce) + ".png");
  const auto write = [&](std::size_t length) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(reinterpret_cast<const char*>(encoded.data()),
                 static_cast<std::streamsize>(length));
    require(static_cast<bool>(stream), "could not write PNG read fixture");
  };
  try {
    write(encoded.size());
    ImageDecodeLimits limits;
    limits.maximumFileBytes = encoded.size();
    const auto decoded = opencvImageDecoder().decodeFirstFrameWithMetadata(path, limits);
    require(decoded.inspected.fileBytes == encoded.size() &&
                decoded.image.width == 768 && decoded.image.height == 768 &&
                decoded.image.pixelFormat == PixelFormat::bgr8 &&
                decoded.image.pixels == std::vector<std::uint8_t>(
                    source.data, source.data + source.total() * source.elemSize()),
            "full PNG contents changed during bounded read");
    --limits.maximumFileBytes;
    requireCode([&] { static_cast<void>(opencvImageDecoder().decodeFirstFrame(path, limits)); },
                DecodeErrorCode::fileTooLarge);
    write(encoded.size() / 2);
    requireCode([&] { static_cast<void>(opencvImageDecoder().decodeFirstFrame(path)); },
                DecodeErrorCode::decodeFailed);
    std::filesystem::remove(path);
  } catch (...) {
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    throw;
  }
}

#ifdef _WIN32
void testSharedFfmpegGif() {
  // A 2x2 solid red GIF. Exercise the production CAP_FFMPEG path without
  // needing external samples or an ffmpeg command-line installation.
  constexpr std::uint8_t gif[]{
      'G', 'I', 'F', '8', '7', 'a', 2, 0, 2, 0, 0x81, 0, 0,
      255, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
      0x2c, 0, 0, 0, 0, 2, 0, 2, 0, 0, 8, 6, 0, 1, 8, 4, 16, 16, 0, 0x3b};
  const auto path = std::filesystem::temp_directory_path() /
                    ("alice-ffmpeg-" + std::to_string(GetCurrentProcessId()) + ".gif");
  try {
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(gif), sizeof(gif));
    const auto image = opencvImageDecoder().decodeFirstFrame(path);
    require(image.width == 2 && image.height == 2 && image.pixels.size() == 12 &&
                image.pixels[2] == 255 && image.pixels[0] == 0,
            "unexpected FFmpeg GIF decode");
    require(GetModuleHandleW(L"avcodec-61.dll") && GetModuleHandleW(L"avformat-61.dll"),
            "Windows GIF decoding requires shared FFmpeg libraries");
  } catch (...) {
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    throw;
  }
  std::filesystem::remove(path);
}
#endif

void testExternalSamples(int argc, char** argv) {
  if (argc == 1) return;
  require(argc == 5, "expected GIF, two safety samples, and one wide RGBA sample");
  const DecodedImage gif = opencvImageDecoder().decodeFirstFrame(argv[1]);
  require(gif.width == 160 && gif.height == 120 && gif.pixelFormat == PixelFormat::bgr8,
          "GIF first frame has unexpected properties");
  require(gif.pixels.size() == 160U * 120U * 3U, "GIF first frame has unexpected byte count");
  requireCode(
      [&] { static_cast<void>(opencvImageDecoder().decodeFirstFrame(argv[2])); },
      DecodeErrorCode::pixelLimitExceeded);
  requireCode(
      [&] { static_cast<void>(opencvImageDecoder().decodeFirstFrame(argv[3])); },
      DecodeErrorCode::pixelLimitExceeded);

  const DecodedImage wide = opencvImageDecoder().decodeFirstFrame(argv[4]);
  require(wide.width == 15490 && wide.height == 3457 && wide.pixelFormat == PixelFormat::bgra8,
          "wide RGBA sample has unexpected decoded properties");
  const OwnedTensorInput tensor = preprocessEvaWhiteSquare(
      wide, {TensorLayout::nhwc, 448, 448, 3});
  require(tensor.values().size() == 448U * 448U * 3U,
          "wide RGBA preprocessing has unexpected tensor size");
}
}  // namespace

int main(int argc, char** argv) {
  try {
    testHeadersAndLimits();
    testPreprocessorContracts();
    testVisibleThumbnailCrop();
    testThumbnailCoverage();
    testReducedJpegThumbnailDecode();
    testSixteenBitPngDecode();
    testBoundedFullFileRead();
#ifdef _WIN32
    testSharedFfmpegGif();
#endif
    testExternalSamples(argc, argv);
    std::cout << "image_decoder_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "image_decoder_test failed: " << error.what() << '\n';
    return 1;
  }
}
