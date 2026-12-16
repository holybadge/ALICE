#pragma once

#include <cstddef>
#include <optional>
#include <span>

#include "tagger/inference/tag_vocabulary.hpp"
#include "tagger/inference/types.hpp"

namespace tagger::inference {

struct CategorySelectionPolicy {
  float threshold;
  std::size_t candidateLimit;
  std::size_t displayLimit;
};

struct PredictionSelectionPolicy {
  CategorySelectionPolicy general{0.35F, 64, 8};
  CategorySelectionPolicy character{0.85F, 32, 8};
};

struct SelectedPredictions {
  ImagePredictions generalCandidates;
  ImagePredictions characterCandidates;
  std::optional<Prediction> rating;
  std::size_t generalDisplayLimit = 0;
  std::size_t characterDisplayLimit = 0;

  [[nodiscard]] std::span<const Prediction> generalDisplay() const noexcept;
  [[nodiscard]] std::span<const Prediction> characterDisplay() const noexcept;
};

class PredictionPostprocessor {
 public:
  explicit PredictionPostprocessor(PredictionSelectionPolicy policy = {});

  [[nodiscard]] const PredictionSelectionPolicy& policy() const noexcept;
  [[nodiscard]] SelectedPredictions select(std::span<const float> confidence,
                                           const TagVocabulary& vocabulary) const;

 private:
  PredictionSelectionPolicy policy_;
};

}  // namespace tagger::inference
