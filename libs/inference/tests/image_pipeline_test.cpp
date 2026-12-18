#include "tagger/inference/image_pipeline.hpp"

#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using namespace tagger::inference;

void require(bool value, std::string_view message) {
  if (!value) throw std::runtime_error(std::string(message));
}

template <typename Function>
void requireInvalid(Function&& function) {
  try { function(); } catch (const std::invalid_argument&) { return; }
  throw std::runtime_error("expected invalid_argument");
}

class FakeDecoder final : public ImageDecoder {
 public:
  InspectedImageFile inspect(const std::filesystem::path&,
                             const ImageDecodeLimits&) const override {
    return {{ImageFormat::png, 1, 1, 1, false}, 3};
  }

  DecodedImage decodeFirstFrame(const std::filesystem::path& path,
                                const ImageDecodeLimits&) const override {
    const int value = std::stoi(path.string());
    return {1, 1, PixelFormat::bgr8,
            {static_cast<std::uint8_t>(value), static_cast<std::uint8_t>(value + 1),
             static_cast<std::uint8_t>(value + 2)}};
  }
};

class FakeEngine final : public InferenceEngine {
 public:
  FakeEngine() : info_{"fake", "v1", "input", "output",
                       {TensorLayout::nhwc, 1, 1, 3}, 2, 2} {}

  const ModelInfo& modelInfo() const noexcept override { return info_; }

  BatchConfidences predict(std::span<const TensorInput> inputs) override {
    validateInferenceInputs(inputs, info_);
    batchSizes.push_back(inputs.size());
    BatchConfidences result;
    result.reserve(inputs.size());
    for (const TensorInput& input : inputs) {
      const float value = input.values.front() / 255.0F;
      result.push_back({value, 1.0F - value});
    }
    return result;
  }

  std::vector<std::size_t> batchSizes;

 private:
  ModelInfo info_;
};

void testPrepareAndRun() {
  const std::vector<std::filesystem::path> paths{"10", "20", "30", "40", "50"};
  const FakeDecoder decoder;
  PreparedImageBatch prepared = prepareOpenCvImages(
      paths, decoder, {TensorLayout::nhwc, 1, 1, 3}, ImagePreprocessMode::legacyExact, 3);
  require(prepared.paths == paths && prepared.tensors.size() == paths.size(),
          "prepared batch did not preserve path order");
  for (std::size_t index = 0; index < paths.size(); ++index) {
    require(prepared.tensors[index].values().front() == static_cast<float>((index + 1) * 10),
            "prepared tensor order changed");
  }

  FakeEngine engine;
  const InferenceRunResult result = runPreparedInference(engine, prepared, {2, 1, 2});
  require(result.confidences.size() == paths.size() && result.inferenceMillisecondsPerRun >= 0.0,
          "runner returned invalid result metadata");
  require(engine.batchSizes == std::vector<std::size_t>({2, 2, 1, 2, 2, 1, 2, 2, 1}),
          "runner did not split warmup/measured batches as configured");
  for (std::size_t index = 0; index < paths.size(); ++index) {
    require(result.confidences[index][0] == static_cast<float>((index + 1) * 10) / 255.0F,
            "runner changed output order");
  }
}

void testInvalidOptions() {
  const FakeDecoder decoder;
  requireInvalid([&] {
    static_cast<void>(prepareOpenCvImages({}, decoder, {TensorLayout::nhwc, 1, 1, 3}));
  });
  const std::vector<std::filesystem::path> paths{"1"};
  requireInvalid([&] {
    static_cast<void>(prepareOpenCvImages(
        paths, decoder, {TensorLayout::nhwc, 1, 1, 3}, ImagePreprocessMode::legacyExact, -1));
  });
  PreparedImageBatch prepared = prepareOpenCvImages(
      paths, decoder, {TensorLayout::nhwc, 1, 1, 3}, ImagePreprocessMode::legacyExact, 1);
  FakeEngine engine;
  requireInvalid([&] { static_cast<void>(runPreparedInference(engine, prepared, {3, 0, 1})); });
  requireInvalid([&] { static_cast<void>(runPreparedInference(engine, prepared, {1, -1, 1})); });
}

void testManifestDrivenPixaiPreprocess() {
  const FakeDecoder decoder;
  ModelManifest manifest;
  manifest.preprocessVersion = 2;
  manifest.input = {TensorLayout::nchw, 2, 2, 3};
  manifest.channelOrder = "rgb";
  manifest.fit = "stretch";
  manifest.padding = "none";
  manifest.resize = "bicubic";
  manifest.rescale = 1.0F / 255.0F;
  manifest.mean = std::array<float, 3>{0.5F, 0.5F, 0.5F};
  manifest.std = std::array<float, 3>{0.5F, 0.5F, 0.5F};
  const std::vector<std::filesystem::path> paths{"255"};
  const PreparedImageBatch batch =
      prepareOpenCvImagesForManifest(paths, decoder, manifest, 1);
  require(batch.tensors.size() == 1 &&
              batch.tensors[0].spec().layout == TensorLayout::nchw &&
              batch.tensors[0].values().size() == 12,
          "manifest-driven PixAI NCHW preprocess produced wrong shape");
  // FakeDecoder emits BGR = (255, 0, 0) -> RGB = (0, 0, 255) -> normalized (-1, -1, +1)
  const auto vals = batch.tensors[0].values();
  require(vals[0] < -0.95F && vals[4] < -0.95F && vals[8] > 0.95F,
          "manifest-driven PixAI RGB [-1,1] normalization values mismatch");
}

}  // namespace

int main() {
  try {
    testPrepareAndRun();
    testInvalidOptions();
    testManifestDrivenPixaiPreprocess();
    std::cout << "image_pipeline_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "image_pipeline_test failed: " << error.what() << '\n';
    return 1;
  }
}
