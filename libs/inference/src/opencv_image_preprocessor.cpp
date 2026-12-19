#include "tagger/inference/opencv_image_preprocessor.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <stdexcept>
#include <vector>

namespace tagger::inference {
namespace {

int cvType(PixelFormat format) {
  switch (format) {
    case PixelFormat::gray8: return CV_8UC1;
    case PixelFormat::bgr8: return CV_8UC3;
    case PixelFormat::bgra8: return CV_8UC4;
  }
  throw std::invalid_argument("unsupported decoded pixel format");
}

cv::Mat decodedView(const DecodedImage& decoded) {
  if (decoded.width == 0 || decoded.height == 0) {
    throw std::invalid_argument("decoded image dimensions must be non-zero");
  }
  if (decoded.width > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
      decoded.height > static_cast<std::uint32_t>(std::numeric_limits<int>::max())) {
    throw std::invalid_argument("decoded image dimensions exceed OpenCV limits");
  }
  const std::size_t channels =
    decoded.pixelFormat == PixelFormat::gray8 ? 1 :
    decoded.pixelFormat == PixelFormat::bgr8 ? 3 : 4;
  const std::size_t expectedBytes = static_cast<std::size_t>(decoded.width) * decoded.height * channels;
  if (decoded.pixels.size() != expectedBytes) {
    throw std::invalid_argument("decoded pixel buffer size does not match image metadata");
  }
  cv::Mat source(static_cast<int>(decoded.height), static_cast<int>(decoded.width),
                 cvType(decoded.pixelFormat), const_cast<std::uint8_t*>(decoded.pixels.data()));
  return source;
}

cv::Mat compositeToBgr(const DecodedImage& decoded) {
  const cv::Mat source = decodedView(decoded);
  if (decoded.pixelFormat == PixelFormat::bgr8) return source;
  cv::Mat bgr;
  if (decoded.pixelFormat == PixelFormat::gray8) {
    cv::cvtColor(source, bgr, cv::COLOR_GRAY2BGR);
    return bgr;
  }

  bgr.create(source.rows, source.cols, CV_8UC3);
  for (int y = 0; y < source.rows; ++y) {
    const cv::Vec4b* input = source.ptr<cv::Vec4b>(y);
    cv::Vec3b* output = bgr.ptr<cv::Vec3b>(y);
    for (int x = 0; x < source.cols; ++x) {
      const float alpha = input[x][3] * (1.0F / 255.0F);
      for (int channel = 0; channel < 3; ++channel) {
        output[x][channel] = cv::saturate_cast<std::uint8_t>(
          input[x][channel] * alpha + 255.0F * (1.0F - alpha));
      }
    }
  }
  return bgr;
}

// Pillow BILINEAR scales the triangle filter when downsampling, clips at the
// edges, and rounds each separable pass to uint8 with 22-bit coefficients.
cv::Mat resizeBilinearAxis(const cv::Mat& source, int length, bool horizontal) {
  const int inputLength = horizontal ? source.cols : source.rows;
  if (inputLength == length) return source;
  const double scale = static_cast<double>(inputLength) / length;
  const double radius = std::max(1.0, scale);
  constexpr int unit = 1 << 22;
  cv::Mat result(horizontal ? source.rows : length, horizontal ? length : source.cols, CV_8UC3);
  std::vector<double> weights;
  std::vector<int> coefficients;
  for (int i = 0; i < length; ++i) {
    const double center = (i + 0.5) * scale;
    const int begin = static_cast<int>(std::max(0.0, center - radius + 0.5));
    const int end = static_cast<int>(std::min<double>(inputLength, center + radius + 0.5));
    weights.clear();
    double total = 0.0;
    for (int j = begin; j < end; ++j) {
      const double w = std::max(0.0, 1.0 - std::abs((j + 0.5 - center) / radius));
      weights.push_back(w);
      total += w;
    }
    coefficients.clear();
    for (double w : weights) coefficients.push_back(static_cast<int>(w / total * unit + 0.5));
    const int lines = horizontal ? source.rows : source.cols;
    for (int line = 0; line < lines; ++line) {
      cv::Vec3i sum = cv::Vec3i::all(unit / 2);
      for (int j = begin; j < end; ++j) {
        const auto& pixel = source.at<cv::Vec3b>(horizontal ? line : j, horizontal ? j : line);
        for (int c = 0; c < 3; ++c) sum[c] += coefficients[j - begin] * pixel[c];
      }
      auto& pixel = result.at<cv::Vec3b>(horizontal ? line : i, horizontal ? i : line);
      for (int c = 0; c < 3; ++c) pixel[c] = cv::saturate_cast<std::uint8_t>(sum[c] >> 22);
    }
  }
  return result;
}

void validateOutputSpec(const InputTensorSpec& outputSpec) {
  if (outputSpec.layout != TensorLayout::nhwc || outputSpec.channels != 3 ||
      outputSpec.height == 0 || outputSpec.width == 0 ||
      outputSpec.height > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
      outputSpec.width > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
    throw std::invalid_argument("OpenCV preprocessor requires a valid NHWC three-channel output");
  }
}

OwnedTensorInput copyTensor(const cv::Mat& image, const InputTensorSpec& outputSpec) {
  if (image.type() != CV_32FC3 || !image.isContinuous() ||
      image.rows != static_cast<int>(outputSpec.height) ||
      image.cols != static_cast<int>(outputSpec.width)) {
    throw std::runtime_error("OpenCV preprocessor produced an invalid output tensor");
  }
  std::vector<float> values(tensorElementCount(outputSpec));
  std::memcpy(values.data(), image.ptr<float>(), values.size() * sizeof(float));
  return OwnedTensorInput(outputSpec, std::move(values));
}

}  // namespace

OwnedTensorInput preprocessEvaLegacyWhiteSquare(const DecodedImage& decoded,
                                                 const InputTensorSpec& outputSpec) {
  validateOutputSpec(outputSpec);
  cv::Mat image = decodedView(decoded).clone();
  if (decoded.pixelFormat == PixelFormat::bgra8) {
    std::vector<cv::Mat> bgra;
    cv::split(image, bgra);
    cv::Mat alpha;
    bgra[3].convertTo(alpha, CV_32F, 1.0 / 255.0);
    cv::Mat bgr;
    cv::merge(std::vector<cv::Mat>{bgra[0], bgra[1], bgra[2]}, bgr);
    bgr.convertTo(bgr, CV_32F);
    std::vector<cv::Mat> alphaChannels(3, alpha);
    cv::Mat alpha3;
    cv::merge(alphaChannels, alpha3);
    cv::Mat white(bgr.size(), CV_32FC3, cv::Scalar::all(255));
    cv::Mat inverseAlpha = cv::Scalar::all(1.0) - alpha3;
    bgr = bgr.mul(alpha3) + white.mul(inverseAlpha);
    bgr.convertTo(image, CV_8U);
  } else if (decoded.pixelFormat == PixelFormat::gray8) {
    cv::cvtColor(image, image, cv::COLOR_GRAY2BGR);
  }

  const int squareSize = std::max(image.cols, image.rows);
  cv::Mat square(squareSize, squareSize, CV_8UC3, cv::Scalar::all(255));
  const int left = (squareSize - image.cols) / 2;
  const int top = (squareSize - image.rows) / 2;
  image.copyTo(square(cv::Rect(left, top, image.cols, image.rows)));

  cv::Mat resized;
  if (square.cols == static_cast<int>(outputSpec.width) &&
      square.rows == static_cast<int>(outputSpec.height)) {
    resized = std::move(square);
  } else {
    cv::resize(square, resized,
               cv::Size(static_cast<int>(outputSpec.width), static_cast<int>(outputSpec.height)),
               0.0, 0.0, cv::INTER_CUBIC);
  }
  resized.convertTo(resized, CV_32F);
  return copyTensor(resized, outputSpec);
}

OwnedTensorInput preprocessEvaWhiteSquare(const DecodedImage& decoded,
                                            const InputTensorSpec& outputSpec) {
  validateOutputSpec(outputSpec);
  const cv::Mat source = compositeToBgr(decoded);
  const int squareSize = std::max(source.cols, source.rows);
  const int left = (squareSize - source.cols) / 2;
  const int top = (squareSize - source.rows) / 2;
  const int outputWidth = static_cast<int>(outputSpec.width);
  const int outputHeight = static_cast<int>(outputSpec.height);

  cv::Mat mapX(outputHeight, outputWidth, CV_32F);
  cv::Mat mapY(outputHeight, outputWidth, CV_32F);
  const double scaleX = static_cast<double>(squareSize) / outputWidth;
  const double scaleY = static_cast<double>(squareSize) / outputHeight;
  for (int y = 0; y < outputHeight; ++y) {
    float* rowX = mapX.ptr<float>(y);
    float* rowY = mapY.ptr<float>(y);
    for (int x = 0; x < outputWidth; ++x) {
      rowX[x] = static_cast<float>((x + 0.5) * scaleX - 0.5 - left);
      rowY[x] = static_cast<float>((y + 0.5) * scaleY - 0.5 - top);
    }
  }

  cv::Mat resized;
  cv::remap(source, resized, mapX, mapY, cv::INTER_CUBIC, cv::BORDER_CONSTANT,
            cv::Scalar::all(255));
  resized.convertTo(resized, CV_32F);
  return copyTensor(resized, outputSpec);
}

OwnedTensorInput preprocessEmbeddingImage(
    const DecodedImage& decoded,
    const InputTensorSpec& outputSpec,
    const EmbeddingImagePreprocess& preprocess) {
  if (outputSpec.channels != 3 || outputSpec.height == 0 || outputSpec.width == 0 ||
      outputSpec.height > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
      outputSpec.width > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
    throw std::invalid_argument(
        "embedding preprocessor requires a valid 3-channel output spec");
  }
  for (float s : preprocess.std) {
    if (s <= 0.0F) {
      throw std::invalid_argument("embedding preprocess std must be positive");
    }
  }

  const cv::Mat sourceBgr = compositeToBgr(decoded);
  const int outW = static_cast<int>(outputSpec.width);
  const int outH = static_cast<int>(outputSpec.height);

  cv::Mat resizedBgr;
  if (preprocess.resizeMode == EmbeddingResizeMode::stretchBilinear) {
    resizedBgr = resizeBilinearAxis(resizeBilinearAxis(sourceBgr, outW, true), outH, false);
  } else if (preprocess.resizeMode == EmbeddingResizeMode::stretchBicubic) {
    cv::resize(sourceBgr, resizedBgr, cv::Size(outW, outH), 0.0, 0.0, cv::INTER_CUBIC);
  } else if (preprocess.resizeMode == EmbeddingResizeMode::stretch) {
    if (sourceBgr.cols == outW && sourceBgr.rows == outH) {
      resizedBgr = sourceBgr;
    } else {
      const int interp = (sourceBgr.cols > outW || sourceBgr.rows > outH)
                             ? cv::INTER_AREA
                             : cv::INTER_CUBIC;
      cv::resize(sourceBgr, resizedBgr, cv::Size(outW, outH), 0.0, 0.0, interp);
    }
  } else if (preprocess.resizeMode == EmbeddingResizeMode::centerCrop) {
    const double scale = std::max(
        static_cast<double>(outW) / static_cast<double>(sourceBgr.cols),
        static_cast<double>(outH) / static_cast<double>(sourceBgr.rows));
    const int scaledW = std::max(outW, static_cast<int>(std::lround(sourceBgr.cols * scale)));
    const int scaledH = std::max(outH, static_cast<int>(std::lround(sourceBgr.rows * scale)));
    cv::Mat scaled;
    cv::resize(sourceBgr, scaled, cv::Size(scaledW, scaledH), 0.0, 0.0, cv::INTER_CUBIC);
    const int cropX = (scaledW - outW) / 2;
    const int cropY = (scaledH - outH) / 2;
    resizedBgr = scaled(cv::Rect(cropX, cropY, outW, outH)).clone();
  } else {
    // Letterbox preserving aspect ratio with centered neutral padding.
    const double scale = std::min(
        static_cast<double>(outW) / static_cast<double>(sourceBgr.cols),
        static_cast<double>(outH) / static_cast<double>(sourceBgr.rows));
    const int fitW = std::max(1, std::min(outW, static_cast<int>(std::lround(sourceBgr.cols * scale))));
    const int fitH = std::max(1, std::min(outH, static_cast<int>(std::lround(sourceBgr.rows * scale))));
    cv::Mat fitted;
    cv::resize(sourceBgr, fitted, cv::Size(fitW, fitH), 0.0, 0.0, cv::INTER_CUBIC);
    resizedBgr = cv::Mat(outH, outW, CV_8UC3, cv::Scalar(127, 127, 127));
    const int padX = (outW - fitW) / 2;
    const int padY = (outH - fitH) / 2;
    fitted.copyTo(resizedBgr(cv::Rect(padX, padY, fitW, fitH)));
  }

  cv::Mat ordered;
  if (preprocess.colorOrder == EmbeddingColorOrder::rgb) {
    cv::cvtColor(resizedBgr, ordered, cv::COLOR_BGR2RGB);
  } else {
    ordered = resizedBgr;
  }

  const std::size_t planeSize = outputSpec.height * outputSpec.width;
  std::vector<float> values(tensorElementCount(outputSpec));
  const float scale0 = preprocess.rescale / preprocess.std[0];
  const float scale1 = preprocess.rescale / preprocess.std[1];
  const float scale2 = preprocess.rescale / preprocess.std[2];
  const float bias0 = -preprocess.mean[0] / preprocess.std[0];
  const float bias1 = -preprocess.mean[1] / preprocess.std[1];
  const float bias2 = -preprocess.mean[2] / preprocess.std[2];

  if (outputSpec.layout == TensorLayout::nchw) {
    float* c0 = values.data();
    float* c1 = values.data() + planeSize;
    float* c2 = values.data() + planeSize * 2;
    for (int y = 0; y < outH; ++y) {
      const cv::Vec3b* row = ordered.ptr<cv::Vec3b>(y);
      const std::size_t rowOffset = static_cast<std::size_t>(y) * outputSpec.width;
      for (int x = 0; x < outW; ++x) {
        const std::size_t idx = rowOffset + static_cast<std::size_t>(x);
        c0[idx] = static_cast<float>(row[x][0]) * scale0 + bias0;
        c1[idx] = static_cast<float>(row[x][1]) * scale1 + bias1;
        c2[idx] = static_cast<float>(row[x][2]) * scale2 + bias2;
      }
    }
  } else {
    float* dst = values.data();
    for (int y = 0; y < outH; ++y) {
      const cv::Vec3b* row = ordered.ptr<cv::Vec3b>(y);
      for (int x = 0; x < outW; ++x) {
        *dst++ = static_cast<float>(row[x][0]) * scale0 + bias0;
        *dst++ = static_cast<float>(row[x][1]) * scale1 + bias1;
        *dst++ = static_cast<float>(row[x][2]) * scale2 + bias2;
      }
    }
  }

  return OwnedTensorInput(outputSpec, std::move(values));
}

}  // namespace tagger::inference
