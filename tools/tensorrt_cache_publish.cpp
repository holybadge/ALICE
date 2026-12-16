#include "tagger/inference/tensorrt_engine.hpp"

#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

std::size_t parseSize(const char* value, const char* role, bool allowZero = false) {
  try {
    const std::string text(value);
    std::size_t offset = 0;
    const unsigned long long parsed = std::stoull(text, &offset);
    if (offset != text.size() || (!allowZero && parsed == 0)) {
      throw std::invalid_argument("invalid");
    }
    return static_cast<std::size_t>(parsed);
  } catch (const std::exception&) {
    throw std::invalid_argument(std::string(role) +
                                (allowZero ? " must be a non-negative integer"
                                           : " must be a positive integer"));
  }
}

}  // namespace

int main(int argc, char** argv) {
  try {
    if (argc != 11) {
      throw std::invalid_argument(
          "usage: tagger_tensorrt_cache_publish [--lookup] CACHE_ROOT [PLAN] MODEL_ID "
          "SEMANTIC_MODEL SOURCE_ARTIFACT VOCABULARY PREPROCESS_VERSION OPT_BATCH "
          "MAX_BATCH DEVICE");
    }
    const bool lookup = std::string_view(argv[1]) == "--lookup";
    const int preprocessVersion =
        static_cast<int>(parseSize(argv[7], "preprocess version"));
    const std::size_t optimalBatch = parseSize(argv[8], "optimal batch");
    const std::size_t maximumBatch = parseSize(argv[9], "maximum batch");
    const int device = static_cast<int>(parseSize(argv[10], "device", true));
    const auto identity = tagger::inference::currentTensorRtBuildIdentity(
        argv[3], argv[4], argv[5], argv[6], preprocessVersion, 1, optimalBatch,
        maximumBatch, "linear-fp32", "linear-fp32", 5, -1, device);
    if (lookup) {
      const std::filesystem::path cacheRoot = argv[2];
      const std::filesystem::path directory =
          cacheRoot / tagger::inference::tensorRtCacheKey(identity);
      if (!std::filesystem::exists(directory)) return 2;
      const auto artifact = tagger::inference::loadTensorRtPlan(cacheRoot, identity);
      std::cout << "cacheKey=" << artifact.cacheKey << '\n'
                << "plan=" << artifact.planPath << '\n'
                << "manifest=" << artifact.manifestPath << '\n'
                << "planSha256=" << artifact.planSha256 << '\n';
      return 0;
    }
    const auto artifact = tagger::inference::publishTensorRtPlan(argv[1], argv[2], identity);
    std::cout << "cacheKey=" << artifact.cacheKey << '\n'
              << "plan=" << artifact.planPath << '\n'
              << "manifest=" << artifact.manifestPath << '\n'
              << "planSha256=" << artifact.planSha256 << '\n';
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "TensorRT cache publication failed: " << error.what() << '\n';
    return 1;
  }
}
