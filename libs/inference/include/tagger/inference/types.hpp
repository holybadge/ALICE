#pragma once

#include <cstdint>
#include <vector>

namespace tagger::inference {

using TagIndex = std::uint32_t;
using ExternalTagId = std::uint32_t;
using TagCategory = std::uint8_t;

inline constexpr TagCategory kGeneralCategory = 0;
inline constexpr TagCategory kCharacterCategory = 4;
inline constexpr TagCategory kRatingCategory = 9;

struct Prediction {
  TagIndex tagIndex;
  float confidence;

  friend bool operator==(const Prediction&, const Prediction&) = default;
};

using ImagePredictions = std::vector<Prediction>;
using BatchPredictions = std::vector<ImagePredictions>;

}  // namespace tagger::inference
