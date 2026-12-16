#include "tagger/inference/image_decoder.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/videoio.hpp>

#include "tagger/core/portable_path.hpp"

namespace tagger::inference {
namespace {

InspectedImageFile inspectFile(const std::filesystem::path& path,
                               const ImageDecodeLimits& limits) {
  std::error_code error;
  const std::uint64_t bytes = std::filesystem::file_size(core::pathForFilesystem(path), error);
  if (error) throw ImageDecodeError(DecodeErrorCode::fileNotFound, "image file not found: " + core::pathToPortableUtf8(path));
  if (bytes > limits.maximumFileBytes) {
    throw ImageDecodeError(DecodeErrorCode::fileTooLarge, "image file size limit exceeded: " + core::pathToPortableUtf8(path));
  }
  constexpr std::size_t probeBytes = 1024 * 1024;
  std::vector<std::uint8_t> probe(static_cast<std::size_t>(std::min<std::uint64_t>(bytes, probeBytes)));
  std::ifstream file(core::pathForFilesystem(path), std::ios::binary);
  if (!file || !file.read(reinterpret_cast<char*>(probe.data()), static_cast<std::streamsize>(probe.size()))) {
    throw ImageDecodeError(DecodeErrorCode::invalidHeader, "cannot read image header: " + core::pathToPortableUtf8(path));
  }
  ImageHeader header = probeImageHeader(probe);
  validateImageHeader(header, limits);
  return {header, bytes};
}

void applyOrientation(cv::Mat& image, std::uint8_t orientation) {
  switch (orientation) {
    case 2: cv::flip(image, image, 1); break;
    case 3: cv::rotate(image, image, cv::ROTATE_180); break;
    case 4: cv::flip(image, image, 0); break;
    case 5: cv::transpose(image, image); break;
    case 6: cv::rotate(image, image, cv::ROTATE_90_CLOCKWISE); break;
    case 7: cv::transpose(image, image); cv::flip(image, image, -1); break;
    case 8: cv::rotate(image, image, cv::ROTATE_90_COUNTERCLOCKWISE); break;
    default: break;
  }
}

// The caller owns the decoded crop. Composite in place before averaging so
// invisible RGB cannot tint thin edges, without a full-size scratch image.
cv::Mat shrinkThumbnail(cv::Mat visible, const cv::Size& outputSize) {
  if (visible.channels() == 4) {
    for (int y = 0; y < visible.rows; ++y) {
      auto* line = visible.ptr<cv::Vec4b>(y);
      for (int x = 0; x < visible.cols; ++x) {
        auto& pixel = line[x];
        const int alpha = pixel[3];
        if (alpha == 255) continue;
        for (int c = 0; c < 3; ++c) {
          pixel[c] = static_cast<std::uint8_t>(
              255 - ((255 - pixel[c]) * alpha + 127) / 255);
        }
        pixel[3] = 255;
      }
    }
  }
  // OpenCV has a faster 2x area kernel. Only split exact 4x reductions:
  // fractional boundaries otherwise change which pixels contribute.
  if (visible.cols == 4LL * outputSize.width &&
      visible.rows == 4LL * outputSize.height) {
    cv::Mat half;
    cv::resize(visible, half, outputSize * 2, 0.0, 0.0, cv::INTER_AREA);
    visible = std::move(half);
  }
  cv::Mat result;
  cv::resize(visible, result, outputSize, 0.0, 0.0, cv::INTER_AREA);
  return result;
}

class OpenCvImageDecoder final : public ImageDecoder {
 public:
  InspectedImageFile inspect(const std::filesystem::path& path,
                             const ImageDecodeLimits& limits) const override {
    return inspectFile(path, limits);
  }

  DecodedImage decodeFirstFrame(const std::filesystem::path& path,
                                const ImageDecodeLimits& limits) const override {
    const auto inspected = inspectFile(path, limits);
    return decode(path, inspected, limits, 0, 0.0);
  }

  DecodedImageFile decodeFirstFrameWithMetadata(
      const std::filesystem::path& path,
      const ImageDecodeLimits& limits) const override {
    auto inspected = inspectFile(path, limits);
    auto image = decode(path, inspected, limits, 0, 0.0);
    return {std::move(inspected), std::move(image)};
  }

  DecodedImage decodeFirstFrameForThumbnail(
      const std::filesystem::path& path, std::uint32_t targetMaximumEdge,
      double maximumAspectRatio,
      const ImageDecodeLimits& limits) const override {
    if (targetMaximumEdge == 0 || maximumAspectRatio < 1.0 ||
        !std::isfinite(maximumAspectRatio)) {
      throw std::invalid_argument("thumbnail decode parameters are invalid");
    }
    const auto inspected = inspectFile(path, limits);
    return decode(path, inspected, limits, targetMaximumEdge,
                  maximumAspectRatio);
  }

 private:
  DecodedImage decode(const std::filesystem::path& path,
                      const InspectedImageFile& inspected,
                      const ImageDecodeLimits& limits,
                      std::uint32_t targetMaximumEdge,
                      double maximumAspectRatio) const {
    const ImageHeader& header = inspected.header;
    cv::Mat image;
    if (header.format == ImageFormat::gif) {
      cv::VideoCapture capture(core::pathToPortableUtf8(path), cv::CAP_FFMPEG);
      if (!capture.isOpened() || !capture.read(image)) {
        throw ImageDecodeError(DecodeErrorCode::decodeFailed, "failed to decode GIF first frame: " + core::pathToPortableUtf8(path));
      }
    } else {
      int readMode = cv::IMREAD_UNCHANGED | cv::IMREAD_IGNORE_ORIENTATION;
      int reduction = 1;
      if (header.format == ImageFormat::jpeg && targetMaximumEdge != 0) {
        const double shorter = std::min(header.width, header.height);
        const double visibleMaximumEdge = std::min(
            static_cast<double>(std::max(header.width, header.height)),
            shorter * maximumAspectRatio);
        if (visibleMaximumEdge / 8.0 >= targetMaximumEdge) reduction = 8;
        else if (visibleMaximumEdge / 4.0 >= targetMaximumEdge) reduction = 4;
        else if (visibleMaximumEdge / 2.0 >= targetMaximumEdge) reduction = 2;
        if (reduction == 8) readMode = cv::IMREAD_REDUCED_COLOR_8 | cv::IMREAD_IGNORE_ORIENTATION;
        else if (reduction == 4) readMode = cv::IMREAD_REDUCED_COLOR_4 | cv::IMREAD_IGNORE_ORIENTATION;
        else if (reduction == 2) readMode = cv::IMREAD_REDUCED_COLOR_2 | cv::IMREAD_IGNORE_ORIENTATION;
      }
      std::ifstream stream(core::pathForFilesystem(path), std::ios::binary);
      if (!stream) {
        throw ImageDecodeError(DecodeErrorCode::decodeFailed,
                               "failed to read image: " +
                                   core::pathToPortableUtf8(path));
      }
      // The header probe already established a bounded file length. Read it
      // directly instead of growing a vector through one iterator step per
      // byte (particularly expensive for large PNGs on the Windows STL).
      if (inspected.fileBytes > limits.maximumFileBytes ||
          inspected.fileBytes > std::numeric_limits<std::size_t>::max() ||
          inspected.fileBytes >
              static_cast<std::uint64_t>(std::numeric_limits<std::streamsize>::max())) {
        throw ImageDecodeError(DecodeErrorCode::fileTooLarge,
                               "image file size limit exceeded: " +
                                   core::pathToPortableUtf8(path));
      }
      std::vector<std::uint8_t> encoded(
          static_cast<std::size_t>(inspected.fileBytes));
      if (!stream.read(reinterpret_cast<char*>(encoded.data()),
                       static_cast<std::streamsize>(encoded.size())) ||
          stream.peek() != std::char_traits<char>::eof() || stream.bad()) {
        throw ImageDecodeError(DecodeErrorCode::decodeFailed,
                               "image could not be read or changed during reading: " +
                                   core::pathToPortableUtf8(path));
      }
      image = cv::imdecode(encoded, readMode);
      if (image.empty()) {
        throw ImageDecodeError(DecodeErrorCode::decodeFailed, "failed to decode image: " + core::pathToPortableUtf8(path));
      }
      if (reduction == 1 &&
          (static_cast<std::uint32_t>(image.cols) != header.width ||
           static_cast<std::uint32_t>(image.rows) != header.height)) {
        throw ImageDecodeError(DecodeErrorCode::decodeFailed,
                               "decoded image dimensions differ from header");
      }
    }
    if (image.depth() == CV_16U &&
        (image.channels() == 1 || image.channels() == 3 || image.channels() == 4)) {
      // OpenCV preserves 16-bit PNG samples for IMREAD_UNCHANGED. The
      // pipeline intentionally uses 8-bit pixels, so map the full unsigned
      // range to 8-bit before applying the common channel validation.
      cv::Mat converted;
      image.convertTo(converted, CV_MAKETYPE(CV_8U, image.channels()), 1.0 / 257.0);
      image = std::move(converted);
    }
    if (image.depth() != CV_8U || (image.channels() != 1 && image.channels() != 3 && image.channels() != 4)) {
      throw ImageDecodeError(DecodeErrorCode::decodeFailed, "only 8-bit gray/BGR/BGRA images are supported");
    }
    if (header.format == ImageFormat::gif &&
        (static_cast<std::uint32_t>(image.cols) != header.width ||
         static_cast<std::uint32_t>(image.rows) != header.height)) {
      throw ImageDecodeError(DecodeErrorCode::decodeFailed, "decoded image dimensions differ from header");
    }
    applyOrientation(image, header.exifOrientation);
    const std::uint64_t decodedBytes = image.total() * image.elemSize();
    if (decodedBytes > limits.maximumDecodedBytes) {
      throw ImageDecodeError(DecodeErrorCode::memoryLimitExceeded, "decoded image memory limit exceeded");
    }
    if (targetMaximumEdge != 0) {
      int cropWidth = image.cols;
      int cropHeight = image.rows;
      if (static_cast<double>(cropWidth) / cropHeight > maximumAspectRatio) {
        cropWidth = std::max(
            1, static_cast<int>(std::floor(cropHeight * maximumAspectRatio)));
      } else if (static_cast<double>(cropHeight) / cropWidth > maximumAspectRatio) {
        cropHeight = std::max(
            1, static_cast<int>(std::floor(cropWidth * maximumAspectRatio)));
      }
      cv::Mat visible = image(cv::Rect((image.cols - cropWidth) / 2,
                                       (image.rows - cropHeight) / 2,
                                       cropWidth, cropHeight));
      const double scale = std::min(
          1.0, static_cast<double>(targetMaximumEdge) /
                   std::max(visible.cols, visible.rows));
      if (scale < 1.0) {
        const cv::Size outputSize(
            std::max(1, static_cast<int>(std::lround(visible.cols * scale))),
            std::max(1, static_cast<int>(std::lround(visible.rows * scale))));
        image = shrinkThumbnail(visible, outputSize);
      } else {
        image = visible;
      }
    }
    if (!image.isContinuous()) image = image.clone();
    const std::uint64_t outputBytes = image.total() * image.elemSize();
    PixelFormat format = PixelFormat::gray8;
    if (image.channels() == 3) format = PixelFormat::bgr8;
    if (image.channels() == 4) format = PixelFormat::bgra8;
    return {static_cast<std::uint32_t>(image.cols), static_cast<std::uint32_t>(image.rows), format,
            std::vector<std::uint8_t>(image.data, image.data + outputBytes)};
  }
};

}  // namespace

InspectedImageFile inspectImageFile(const std::filesystem::path& path,
                                    const ImageDecodeLimits& limits) {
  return inspectFile(path, limits);
}

const ImageDecoder& opencvImageDecoder() {
  static const OpenCvImageDecoder decoder;
  return decoder;
}

std::vector<std::uint8_t> encodeJpegThumbnail(const DecodedImage& image,
                                               std::uint32_t maximumEdge,
                                               int quality) {
  return encodeVisibleJpegThumbnail(image, maximumEdge, quality,
                                    std::numeric_limits<double>::infinity());
}

std::vector<std::uint8_t> encodeVisibleJpegThumbnail(
    const DecodedImage& image, std::uint32_t maximumEdge, int quality,
    double maximumAspectRatio) {
  if (image.width == 0 || image.height == 0 || maximumEdge == 0 ||
      quality < 1 || quality > 100 || maximumAspectRatio < 1.0 ||
      std::isnan(maximumAspectRatio)) {
    throw std::invalid_argument("thumbnail encoding parameters are invalid");
  }
  int type = CV_8UC1;
  std::size_t channels = 1;
  if (image.pixelFormat == PixelFormat::bgr8) {
    type = CV_8UC3;
    channels = 3;
  } else if (image.pixelFormat == PixelFormat::bgra8) {
    type = CV_8UC4;
    channels = 4;
  }
  const std::uint64_t expected =
      static_cast<std::uint64_t>(image.width) * image.height * channels;
  if (image.pixels.size() != expected) {
    throw std::invalid_argument("decoded thumbnail source byte count is invalid");
  }
  cv::Mat source(static_cast<int>(image.height), static_cast<int>(image.width),
                 type, const_cast<std::uint8_t*>(image.pixels.data()));
  cv::Mat opaque;
  if (image.pixelFormat == PixelFormat::bgra8) {
    std::vector<cv::Mat> planes;
    cv::split(source, planes);
    cv::Mat alpha;
    planes[3].convertTo(alpha, CV_32F, 1.0 / 255.0);
    std::vector<cv::Mat> channels3(3);
    for (int index = 0; index < 3; ++index) {
      cv::Mat foreground;
      planes[index].convertTo(foreground, CV_32F);
      channels3[index] = foreground.mul(alpha) + 255.0 * (1.0 - alpha);
      channels3[index].convertTo(channels3[index], CV_8U);
    }
    cv::merge(channels3, opaque);
  } else if (image.pixelFormat == PixelFormat::gray8) {
    cv::cvtColor(source, opaque, cv::COLOR_GRAY2BGR);
  } else {
    opaque = source;
  }
  cv::Mat visible = opaque;
  if (std::isfinite(maximumAspectRatio)) {
    int cropWidth = opaque.cols;
    int cropHeight = opaque.rows;
    if (static_cast<double>(cropWidth) /
            static_cast<double>(cropHeight) >
        maximumAspectRatio) {
      cropWidth = std::max(
          1, static_cast<int>(std::floor(cropHeight * maximumAspectRatio)));
    } else if (static_cast<double>(cropHeight) /
                   static_cast<double>(cropWidth) >
               maximumAspectRatio) {
      cropHeight = std::max(
          1, static_cast<int>(std::floor(cropWidth * maximumAspectRatio)));
    }
    visible = opaque(cv::Rect((opaque.cols - cropWidth) / 2,
                              (opaque.rows - cropHeight) / 2, cropWidth,
                              cropHeight));
  }
  const double scale = std::min(
      1.0, static_cast<double>(maximumEdge) /
               static_cast<double>(std::max(visible.cols, visible.rows)));
  const cv::Size outputSize(
      std::max(1, static_cast<int>(std::lround(visible.cols * scale))),
      std::max(1, static_cast<int>(std::lround(visible.rows * scale))));
  cv::Mat resized;
  if (outputSize == visible.size()) {
    resized = visible;
  } else {
    cv::resize(visible, resized, outputSize, 0.0, 0.0,
               scale < 1.0 ? cv::INTER_AREA : cv::INTER_LINEAR);
  }
  std::vector<std::uint8_t> encoded;
  if (!cv::imencode(".jpg", resized, encoded,
                    {cv::IMWRITE_JPEG_QUALITY, quality})) {
    throw ImageDecodeError(DecodeErrorCode::decodeFailed,
                           "failed to encode thumbnail");
  }
  return encoded;
}

}  // namespace tagger::inference
