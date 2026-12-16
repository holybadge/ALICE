#include "tagger/service/image_color_analysis.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace tagger::service {
namespace {

// Dominant-color extraction adapted from Kynash & Semeniv, "New Approach to
// Dominant and Prominent Color Extraction in Images with a Wide Range of
// Hues", Technologies 2025 (orthogonal color-space clustering with a
// spectral-residual saliency map and size/saturation/contrast selection),
// combined with the candidate deduplication of Bao et al., "A dominant color
// extraction method based on salient object detection", ISCTIS 2023.  The
// neural saliency detector of the latter is intentionally replaced by the
// classical spectral residual so the import pipeline stays model-free and
// deterministic.

constexpr std::size_t kMaximumSamples = 65'536;
constexpr int kSaliencyGridSize = 64;
constexpr std::size_t kMinimumSaliencyPixels = 4'096;
constexpr std::size_t kMaximumChromaticClusters = 5;
constexpr double kClusterMergeDistance = 0.07;
constexpr double kMinimumClusterShare = 0.02;
constexpr double kAchromaticShareThreshold = 0.15;
constexpr double kChromaticSaturationThreshold = 0.10;
constexpr double kAchromaticLightnessLow = 0.08;
constexpr double kAchromaticLightnessHigh = 0.92;
constexpr double kAchromaticBucketSaturation = 0.12;

double srgbToLinear(double value) {
  value /= 255.0;
  return value <= 0.04045 ? value / 12.92
                          : std::pow((value + 0.055) / 1.055, 2.4);
}

const std::array<double, 256>& srgbByteToLinearTable() {
  // Decode output contains 8-bit channels. Cache the exact transfer function
  // once rather than evaluating pow for every sampled channel. Function-local
  // static initialization is thread-safe for concurrent import workers.
  static const auto table = [] {
    std::array<double, 256> values{};
    for (std::size_t channel = 0; channel < values.size(); ++channel) {
      values[channel] = srgbToLinear(static_cast<double>(channel));
    }
    return values;
  }();
  return table;
}

double linearToSrgb(double value) {
  value = std::clamp(value, 0.0, 1.0);
  return value <= 0.0031308 ? value * 12.92
                            : 1.055 * std::pow(value, 1.0 / 2.4) - 0.055;
}

struct OklabColor {
  double l = 0.0;
  double a = 0.0;
  double b = 0.0;
};

OklabColor linearToOklab(double red, double green, double blue) {
  const double l = std::cbrt(0.4122214708 * red + 0.5363325363 * green +
                             0.0514459929 * blue);
  const double m = std::cbrt(0.2119034982 * red + 0.6806995451 * green +
                             0.1073969566 * blue);
  const double s = std::cbrt(0.0883024619 * red + 0.2817188376 * green +
                             0.6299787005 * blue);
  OklabColor color;
  color.l = 0.2104542553 * l + 0.7936177850 * m - 0.0040720468 * s;
  color.a = 1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s;
  color.b = 0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s;
  return color;
}

void oklabToLinear(const OklabColor& color, double& red, double& green,
                   double& blue) {
  const double l = color.l + 0.3963377774 * color.a + 0.2158037573 * color.b;
  const double m = color.l - 0.1055613458 * color.a - 0.0638541728 * color.b;
  const double s = color.l - 0.0894841775 * color.a - 1.2914855480 * color.b;
  const double lCubed = l * l * l;
  const double mCubed = m * m * m;
  const double sCubed = s * s * s;
  red = 4.0767416621 * lCubed - 3.3077115913 * mCubed + 0.2309699292 * sCubed;
  green = -1.2684380046 * lCubed + 2.6097574011 * mCubed -
          0.3413193965 * sCubed;
  blue =
      -0.0041960863 * lCubed - 0.7034186147 * mCubed + 1.7076147010 * sCubed;
}

std::uint32_t oklabToRgb24(const OklabColor& color) {
  double red = 0.0;
  double green = 0.0;
  double blue = 0.0;
  oklabToLinear(color, red, green, blue);
  const auto channel = [](double linear) {
    return static_cast<std::uint32_t>(
        std::lround(std::clamp(linearToSrgb(linear), 0.0, 1.0) * 255.0));
  };
  return (channel(red) << 16U) | (channel(green) << 8U) | channel(blue);
}

double hueFromSrgb(double red, double green, double blue) {
  const double maximum = std::max({red, green, blue});
  const double minimum = std::min({red, green, blue});
  const double delta = maximum - minimum;
  if (delta <= 1e-9) return 0.0;
  double hue = 0.0;
  if (maximum == red) hue = 60.0 * std::fmod((green - blue) / delta, 6.0);
  else if (maximum == green) hue = 60.0 * ((blue - red) / delta + 2.0);
  else hue = 60.0 * ((red - green) / delta + 4.0);
  if (hue < 0.0) hue += 360.0;
  return hue;
}

double saturationFromSrgb(double red, double green, double blue) {
  const double maximum = std::max({red, green, blue});
  const double minimum = std::min({red, green, blue});
  return maximum <= 1e-9 ? 0.0 : (maximum - minimum) / maximum;
}


// Iterative radix-2 FFT over `size` samples; `size` must be a power of two.
// `sign` is -1 for the forward transform and +1 for the inverse transform
// (with 1/N normalization).
void fft1d(std::vector<double>& real, std::vector<double>& imaginary,
           double sign) {
  const std::size_t size = real.size();
  for (std::size_t i = 1, j = 0; i < size; ++i) {
    std::size_t bit = size >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) {
      std::swap(real[i], real[j]);
      std::swap(imaginary[i], imaginary[j]);
    }
  }
  for (std::size_t length = 2; length <= size; length <<= 1) {
    const double angle =
        sign * 6.28318530717958647692 / static_cast<double>(length);
    const double stepReal = std::cos(angle);
    const double stepImaginary = std::sin(angle);
    for (std::size_t offset = 0; offset < size; offset += length) {
      double twiddleReal = 1.0;
      double twiddleImaginary = 0.0;
      for (std::size_t k = 0; k < length / 2; ++k) {
        const std::size_t even = offset + k;
        const std::size_t odd = even + length / 2;
        const double productReal =
            twiddleReal * real[odd] - twiddleImaginary * imaginary[odd];
        const double productImaginary =
            twiddleReal * imaginary[odd] + twiddleImaginary * real[odd];
        real[odd] = real[even] - productReal;
        imaginary[odd] = imaginary[even] - productImaginary;
        real[even] += productReal;
        imaginary[even] += productImaginary;
        const double nextReal =
            twiddleReal * stepReal - twiddleImaginary * stepImaginary;
        twiddleImaginary =
            twiddleReal * stepImaginary + twiddleImaginary * stepReal;
        twiddleReal = nextReal;
      }
    }
  }
  if (sign > 0.0) {
    for (std::size_t i = 0; i < size; ++i) {
      real[i] /= static_cast<double>(size);
      imaginary[i] /= static_cast<double>(size);
    }
  }
}

struct SaliencyGrid {
  std::vector<double> cells;  // kSaliencyGridSize^2 values in [0, 1]
};

// Spectral residual saliency (Hou & Zhang 2007) over a pooled lightness
// grid, as used by the OSM dominant-color method.  Returns an empty grid
// when the spectrum is degenerate; callers then treat every pixel as
// equally salient.
SaliencyGrid spectralResidualSaliency(
    const std::vector<double>& pooledLightness) {
  constexpr int n = kSaliencyGridSize;
  const std::size_t cellCount = static_cast<std::size_t>(n) * n;
  std::vector<double> real(pooledLightness);
  std::vector<double> imaginary(cellCount, 0.0);
  std::vector<double> lineReal(n);
  std::vector<double> lineImaginary(n);
  const auto transformRows = [&](double sign) {
    for (int row = 0; row < n; ++row) {
      for (int column = 0; column < n; ++column) {
        lineReal[column] = real[row * n + column];
        lineImaginary[column] = imaginary[row * n + column];
      }
      fft1d(lineReal, lineImaginary, sign);
      for (int column = 0; column < n; ++column) {
        real[row * n + column] = lineReal[column];
        imaginary[row * n + column] = lineImaginary[column];
      }
    }
  };
  const auto transformColumns = [&](double sign) {
    for (int column = 0; column < n; ++column) {
      for (int row = 0; row < n; ++row) {
        lineReal[row] = real[row * n + column];
        lineImaginary[row] = imaginary[row * n + column];
      }
      fft1d(lineReal, lineImaginary, sign);
      for (int row = 0; row < n; ++row) {
        real[row * n + column] = lineReal[row];
        imaginary[row * n + column] = lineImaginary[row];
      }
    }
  };
  transformRows(-1.0);
  transformColumns(-1.0);
  std::vector<double> logAmplitude(cellCount);
  std::vector<double> phase(cellCount);
  for (std::size_t index = 0; index < cellCount; ++index) {
    logAmplitude[index] =
        std::log(std::hypot(real[index], imaginary[index]) + 1e-8);
    phase[index] = std::atan2(imaginary[index], real[index]);
  }
  std::vector<double> residual(cellCount);
  for (int row = 0; row < n; ++row) {
    for (int column = 0; column < n; ++column) {
      double sum = 0.0;
      for (int dRow = -1; dRow <= 1; ++dRow) {
        for (int dColumn = -1; dColumn <= 1; ++dColumn) {
          const int sampleRow = (row + dRow + n) % n;
          const int sampleColumn = (column + dColumn + n) % n;
          sum += logAmplitude[sampleRow * n + sampleColumn];
        }
      }
      residual[row * n + column] =
          logAmplitude[row * n + column] - sum / 9.0;
    }
  }
  for (std::size_t index = 0; index < cellCount; ++index) {
    const double amplitude = std::exp(residual[index]);
    real[index] = amplitude * std::cos(phase[index]);
    imaginary[index] = amplitude * std::sin(phase[index]);
  }
  transformRows(1.0);
  transformColumns(1.0);
  SaliencyGrid grid;
  grid.cells.assign(cellCount, 0.0);
  double maximum = 0.0;
  for (std::size_t index = 0; index < cellCount; ++index) {
    grid.cells[index] =
        real[index] * real[index] + imaginary[index] * imaginary[index];
    maximum = std::max(maximum, grid.cells[index]);
  }
  if (maximum <= 1e-12) return SaliencyGrid{};
  for (double& cell : grid.cells) cell = std::clamp(cell / maximum, 0.0, 1.0);
  return grid;
}

struct PixelSample {
  OklabColor color;
  double saturation = 0.0;  // sRGB saturation of the pixel
  double saliency = 1.0;    // normalized [0, 1]
  bool chromatic = false;
  std::size_t pixelIndex = 0;  // source pixel position for saliency lookup
};

struct ColorCluster {
  OklabColor centroid;
  std::size_t pixels = 0;
  double saturationSum = 0.0;
  double saliencySum = 0.0;
};

double squaredDistance(const OklabColor& left, const OklabColor& right) {
  const double dl = left.l - right.l;
  const double da = left.a - right.a;
  const double db = left.b - right.b;
  return dl * dl + da * da + db * db;
}



// Lloyd iterations with saliency-weighted centroids, then one statistics
// pass per surviving cluster.
std::vector<ColorCluster> lloydRefine(
    const std::vector<PixelSample>& samples,
    const std::vector<std::size_t>& chromaticIndices,
    std::vector<OklabColor> centroids) {
  std::vector<std::size_t> assignment(chromaticIndices.size(), 0);
  for (int iteration = 0; iteration < 12; ++iteration) {
    bool changed = false;
    for (std::size_t position = 0; position < chromaticIndices.size();
         ++position) {
      std::size_t nearest = 0;
      double nearestDistance = std::numeric_limits<double>::infinity();
      for (std::size_t cluster = 0; cluster < centroids.size(); ++cluster) {
        const double distance = squaredDistance(
            samples[chromaticIndices[position]].color, centroids[cluster]);
        if (distance < nearestDistance) {
          nearestDistance = distance;
          nearest = cluster;
        }
      }
      if (assignment[position] != nearest) {
        assignment[position] = nearest;
        changed = true;
      }
    }
    std::vector<double> weightSum(centroids.size(), 0.0);
    std::vector<double> lSum(centroids.size(), 0.0);
    std::vector<double> aSum(centroids.size(), 0.0);
    std::vector<double> bSum(centroids.size(), 0.0);
    for (std::size_t position = 0; position < chromaticIndices.size();
         ++position) {
      const PixelSample& sample = samples[chromaticIndices[position]];
      const std::size_t cluster = assignment[position];
      // Salient pixels pull the centroid harder, echoing the OSM method's
      // saliency-weighted mean.
      const double weight = 0.15 + 0.85 * sample.saliency;
      weightSum[cluster] += weight;
      lSum[cluster] += weight * sample.color.l;
      aSum[cluster] += weight * sample.color.a;
      bSum[cluster] += weight * sample.color.b;
    }
    for (std::size_t cluster = 0; cluster < centroids.size(); ++cluster) {
      if (weightSum[cluster] > 0.0) {
        centroids[cluster] = OklabColor{lSum[cluster] / weightSum[cluster],
                                        aSum[cluster] / weightSum[cluster],
                                        bSum[cluster] / weightSum[cluster]};
      }
    }
    if (!changed) break;
  }
  std::vector<ColorCluster> clusters;
  for (std::size_t cluster = 0; cluster < centroids.size(); ++cluster) {
    ColorCluster entry;
    entry.centroid = centroids[cluster];
    for (std::size_t position = 0; position < chromaticIndices.size();
         ++position) {
      if (assignment[position] != cluster) continue;
      const PixelSample& sample = samples[chromaticIndices[position]];
      ++entry.pixels;
      entry.saturationSum += sample.saturation;
      entry.saliencySum += sample.saliency;
    }
    if (entry.pixels > 0) clusters.push_back(std::move(entry));
  }
  return clusters;
}


// Deterministic saliency-weighted k-means: the first seed is the most
// salient sample, further seeds maximise the minimum squared distance to the
// existing seeds (ties resolved by the lowest sample index).
std::vector<ColorCluster> clusterChromaticSamples(
    const std::vector<PixelSample>& samples) {
  std::vector<std::size_t> chromaticIndices;
  for (std::size_t index = 0; index < samples.size(); ++index) {
    if (samples[index].chromatic) chromaticIndices.push_back(index);
  }
  if (chromaticIndices.empty()) return {};
  const std::size_t clusterCount =
      std::min(kMaximumChromaticClusters, chromaticIndices.size());
  std::vector<OklabColor> centroids;
  centroids.reserve(clusterCount);
  std::size_t firstSeed = chromaticIndices[0];
  for (const std::size_t index : chromaticIndices) {
    if (samples[index].saliency > samples[firstSeed].saliency) {
      firstSeed = index;
    }
  }
  centroids.push_back(samples[firstSeed].color);
  while (centroids.size() < clusterCount) {
    // Pick the sample with the largest distance to its nearest existing
    // centroid (farthest-point seeding, deterministic via scan order).
    std::size_t bestPosition = chromaticIndices.size();
    double bestDistance = -1.0;
    for (std::size_t position = 0; position < chromaticIndices.size();
         ++position) {
      double nearest = std::numeric_limits<double>::infinity();
      for (const OklabColor& centroid : centroids) {
        nearest = std::min(nearest, squaredDistance(
                                        samples[chromaticIndices[position]].color,
                                        centroid));
      }
      if (nearest > bestDistance) {
        bestDistance = nearest;
        bestPosition = position;
      }
    }
    if (bestPosition == chromaticIndices.size() || bestDistance <= 1e-12) {
      break;  // Remaining seeds would duplicate existing centroids.
    }
    centroids.push_back(samples[chromaticIndices[bestPosition]].color);
  }
  if (centroids.empty()) return {};
  return lloydRefine(samples, chromaticIndices, centroids);
}

// Merge chromatic clusters closer than kClusterMergeDistance (the candidate
// deduplication step of the saliency-based extraction method).
void mergeSimilarClusters(std::vector<ColorCluster>& clusters) {
  bool merged = true;
  while (merged && clusters.size() > 1) {
    merged = false;
    std::size_t bestLeft = 0;
    std::size_t bestRight = 0;
    double bestDistance = kClusterMergeDistance;
    for (std::size_t left = 0; left + 1 < clusters.size(); ++left) {
      for (std::size_t right = left + 1; right < clusters.size(); ++right) {
        const double distance = std::sqrt(squaredDistance(
            clusters[left].centroid, clusters[right].centroid));
        if (distance < bestDistance) {
          bestDistance = distance;
          bestLeft = left;
          bestRight = right;
        }
      }
    }
    if (bestDistance < kClusterMergeDistance) {
      ColorCluster& left = clusters[bestLeft];
      ColorCluster& right = clusters[bestRight];
      const double total =
          static_cast<double>(left.pixels + right.pixels);
      left.centroid = OklabColor{
          (left.centroid.l * static_cast<double>(left.pixels) +
           right.centroid.l * static_cast<double>(right.pixels)) /
              total,
          (left.centroid.a * static_cast<double>(left.pixels) +
           right.centroid.a * static_cast<double>(right.pixels)) /
              total,
          (left.centroid.b * static_cast<double>(left.pixels) +
           right.centroid.b * static_cast<double>(right.pixels)) /
              total};
      left.pixels += right.pixels;
      left.saturationSum += right.saturationSum;
      left.saliencySum += right.saliencySum;
      clusters.erase(clusters.begin() +
                     static_cast<std::ptrdiff_t>(bestRight));
      merged = true;
    }
  }
}

struct ScoredCluster {
  ColorCluster cluster;
  double score = 0.0;
  double weightShare = 0.0;
};

}  // namespace




void applyImageColorAnalysis(const inference::DecodedImage& decoded,
                             catalog::NewImageAsset& image) {
  const std::size_t channels =
      decoded.pixelFormat == inference::PixelFormat::gray8
          ? 1
          : decoded.pixelFormat == inference::PixelFormat::bgr8 ? 3 : 4;
  const std::size_t pixelCount =
      static_cast<std::size_t>(decoded.width) * decoded.height;
  if (pixelCount == 0 || decoded.pixels.size() < pixelCount * channels) return;

  const auto& linearChannels = srgbByteToLinearTable();
  const std::size_t step = std::max<std::size_t>(
      1, (pixelCount + kMaximumSamples - 1) / kMaximumSamples);
  std::vector<PixelSample> samples;
  samples.reserve(pixelCount / step + 1);
  std::size_t totalSamples = 0;
  std::size_t opaqueSamples = 0;
  std::size_t transparentSamples = 0;
  for (std::size_t pixel = 0; pixel < pixelCount; pixel += step) {
    const auto* value = decoded.pixels.data() + pixel * channels;
    const std::uint8_t alpha = channels == 4 ? value[3] : 255;
    ++totalSamples;
    if (alpha < 250) ++transparentSamples;
    if (alpha == 0) continue;
    std::uint8_t srgbRed = 0;
    std::uint8_t srgbGreen = 0;
    std::uint8_t srgbBlue = 0;
    if (channels == 1) {
      srgbRed = srgbGreen = srgbBlue = value[0];
    } else {
      srgbBlue = value[0];
      srgbGreen = value[1];
      srgbRed = value[2];
    }
    PixelSample sample;
    sample.pixelIndex = pixel;
    sample.color = linearToOklab(linearChannels[srgbRed],
                                 linearChannels[srgbGreen],
                                 linearChannels[srgbBlue]);
    sample.saturation = saturationFromSrgb(srgbRed / 255.0,
                                           srgbGreen / 255.0,
                                           srgbBlue / 255.0);
    sample.chromatic = sample.saturation >= kChromaticSaturationThreshold &&
                       sample.color.l >= kAchromaticLightnessLow &&
                       sample.color.l <= kAchromaticLightnessHigh;
    samples.push_back(sample);
    ++opaqueSamples;
  }
  if (opaqueSamples == 0 || samples.empty()) return;
  image.transparentRatio =
      static_cast<double>(transparentSamples) /
      static_cast<double>(totalSamples);

  // Spectral residual saliency over a pooled lightness grid.  Small images
  // skip the transform and keep uniform saliency.
  if (pixelCount >= kMinimumSaliencyPixels) {
    constexpr int n = kSaliencyGridSize;
    const std::size_t cellCount = static_cast<std::size_t>(n) * n;
    std::vector<double> lightnessSum(cellCount, 0.0);
    std::vector<std::size_t> lightnessCount(cellCount, 0);
    double totalLightness = 0.0;
    for (std::size_t index = 0; index < samples.size(); ++index) {
      const std::size_t pixel = samples[index].pixelIndex;
      const std::size_t x = pixel % decoded.width;
      const std::size_t y = pixel / decoded.width;
      const auto cellX = static_cast<std::size_t>(
          std::min<std::size_t>(n - 1, x * n / decoded.width));
      const auto cellY = static_cast<std::size_t>(
          std::min<std::size_t>(n - 1, y * n / decoded.height));
      const std::size_t cell = cellY * n + cellX;
      lightnessSum[cell] += samples[index].color.l;
      ++lightnessCount[cell];
      totalLightness += samples[index].color.l;
    }
    std::size_t filledCells = 0;
    std::vector<double> pooledLightness(cellCount, 0.0);
    for (std::size_t cell = 0; cell < cellCount; ++cell) {
      if (lightnessCount[cell] > 0) {
        pooledLightness[cell] =
            lightnessSum[cell] / static_cast<double>(lightnessCount[cell]);
        ++filledCells;
      }
    }
    if (filledCells > 0) {
      const double fallback =
          totalLightness / static_cast<double>(samples.size());
      for (std::size_t cell = 0; cell < cellCount; ++cell) {
        if (lightnessCount[cell] == 0) pooledLightness[cell] = fallback;
      }
      const SaliencyGrid saliency = spectralResidualSaliency(pooledLightness);
      if (!saliency.cells.empty()) {
        for (std::size_t index = 0; index < samples.size(); ++index) {
          const std::size_t pixel = samples[index].pixelIndex;
          const std::size_t x = pixel % decoded.width;
          const std::size_t y = pixel / decoded.width;
          const auto cellX = static_cast<std::size_t>(
              std::min<std::size_t>(n - 1, x * n / decoded.width));
          const auto cellY = static_cast<std::size_t>(
              std::min<std::size_t>(n - 1, y * n / decoded.height));
          samples[index].saliency = saliency.cells[cellY * n + cellX];
        }
      }
    }
  }

  std::size_t chromaticCount = 0;
  std::size_t achromaticCount = 0;
  OklabColor achromaticSum;
  for (const PixelSample& sample : samples) {
    if (sample.chromatic) {
      ++chromaticCount;
    } else {
      ++achromaticCount;
      achromaticSum.l += sample.color.l;
      achromaticSum.a += sample.color.a;
      achromaticSum.b += sample.color.b;
    }
  }

  std::vector<ColorCluster> clusters = clusterChromaticSamples(samples);
  mergeSimilarClusters(clusters);

  // Rank the chromatic clusters with the OSM selection criteria: cluster
  // size, color saturation, and saliency contrast with the environment.
  std::vector<ScoredCluster> scored;
  scored.reserve(clusters.size());
  for (const ColorCluster& cluster : clusters) {
    ScoredCluster entry;
    entry.cluster = cluster;
    entry.weightShare =
        static_cast<double>(cluster.pixels) /
        static_cast<double>(chromaticCount);
    const double saturationMean =
        cluster.saturationSum / static_cast<double>(cluster.pixels);
    const double saliencyMean =
        cluster.saliencySum / static_cast<double>(cluster.pixels);
    entry.score = entry.weightShare * (0.25 + 0.75 * saturationMean) *
                  (0.25 + 0.75 * saliencyMean);
    if (entry.weightShare >= kMinimumClusterShare) scored.push_back(entry);
  }
  if (scored.empty() && !clusters.empty()) {
    // Keep the largest cluster even when every share fell below the floor.
    const auto largest = std::max_element(
        clusters.begin(), clusters.end(),
        [](const ColorCluster& left, const ColorCluster& right) {
          return left.pixels < right.pixels;
        });
    ScoredCluster entry;
    entry.cluster = *largest;
    entry.weightShare =
        static_cast<double>(largest->pixels) /
        static_cast<double>(chromaticCount);
    entry.score = entry.weightShare;
    scored.push_back(entry);
  }
  std::sort(scored.begin(), scored.end(),
            [](const ScoredCluster& left, const ScoredCluster& right) {
              if (left.score != right.score) return left.score > right.score;
              if (left.weightShare != right.weightShare) {
                return left.weightShare > right.weightShare;
              }
              return left.cluster.centroid.a + left.cluster.centroid.b <
                     right.cluster.centroid.a + right.cluster.centroid.b;
            });
  if (scored.size() > kMaximumChromaticClusters) {
    scored.resize(kMaximumChromaticClusters);
  }


  const double opaqueTotal = static_cast<double>(opaqueSamples);
  std::vector<catalog::ColorSwatch> swatches;
  for (const ScoredCluster& entry : scored) {
    catalog::ColorSwatch swatch;
    swatch.weight = static_cast<double>(entry.cluster.pixels) / opaqueTotal;
    swatch.oklabL = entry.cluster.centroid.l;
    swatch.oklabA = entry.cluster.centroid.a;
    swatch.oklabB = entry.cluster.centroid.b;
    swatch.rgb = oklabToRgb24(entry.cluster.centroid);
    swatches.push_back(std::move(swatch));
  }
  if (achromaticCount > 0 &&
      static_cast<double>(achromaticCount) / opaqueTotal >=
          kAchromaticShareThreshold) {
    catalog::ColorSwatch swatch;
    swatch.weight = static_cast<double>(achromaticCount) / opaqueTotal;
    const double scale = 1.0 / static_cast<double>(achromaticCount);
    swatch.oklabL = achromaticSum.l * scale;
    swatch.oklabA = achromaticSum.a * scale;
    swatch.oklabB = achromaticSum.b * scale;
    swatch.rgb = oklabToRgb24(
        OklabColor{swatch.oklabL, swatch.oklabA, swatch.oklabB});
    swatches.push_back(std::move(swatch));
  }
  for (catalog::ColorSwatch& swatch : swatches) {
    const double red =
        static_cast<double>((swatch.rgb >> 16U) & 0xFFU) / 255.0;
    const double green =
        static_cast<double>((swatch.rgb >> 8U) & 0xFFU) / 255.0;
    const double blue = static_cast<double>(swatch.rgb & 0xFFU) / 255.0;
    const double saturation = saturationFromSrgb(red, green, blue);
    swatch.colorBucket =
        saturation < kAchromaticBucketSaturation
            ? 12
            : static_cast<int>(hueFromSrgb(red, green, blue) / 30.0) % 12;
  }
  if (swatches.empty()) return;
  for (std::size_t rank = 0; rank < swatches.size(); ++rank) {
    swatches[rank].rank = static_cast<int>(rank);
  }
  image.dominantColors = std::move(swatches);

  const catalog::ColorSwatch& primary = image.dominantColors[0];
  image.primaryOklabL = primary.oklabL;
  image.primaryOklabA = primary.oklabA;
  image.primaryOklabB = primary.oklabB;
  const double red =
      static_cast<double>((primary.rgb >> 16U) & 0xFFU) / 255.0;
  const double green =
      static_cast<double>((primary.rgb >> 8U) & 0xFFU) / 255.0;
  const double blue = static_cast<double>(primary.rgb & 0xFFU) / 255.0;
  image.hue = hueFromSrgb(red, green, blue);
  image.saturation = saturationFromSrgb(red, green, blue);
  image.lightness = primary.oklabL;
  image.colorBucket = primary.colorBucket;
}

}  // namespace tagger::service
