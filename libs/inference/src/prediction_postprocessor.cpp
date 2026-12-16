#include "tagger/inference/prediction_postprocessor.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace tagger::inference {
namespace {

void validateCategoryPolicy(const CategorySelectionPolicy& policy, const char* name) {
  if (!std::isfinite(policy.threshold) || policy.threshold < 0.0F || policy.threshold > 1.0F) {
    throw std::invalid_argument(std::string(name) + " threshold must be finite and in [0, 1]");
  }
  if (policy.displayLimit > policy.candidateLimit) {
    throw std::invalid_argument(std::string(name) + " display limit exceeds candidate limit");
  }
}

void sortAndLimit(ImagePredictions& predictions, std::size_t limit) {
  const auto order = [](const Prediction& left, const Prediction& right) {
    if (left.confidence != right.confidence) {
      return left.confidence > right.confidence;
    }
    return left.tagIndex < right.tagIndex;
  };
  if (predictions.size() > limit) {
    std::partial_sort(predictions.begin(), predictions.begin() + limit, predictions.end(), order);
    predictions.resize(limit);
  } else {
    std::sort(predictions.begin(), predictions.end(), order);
  }
}

std::span<const Prediction> displaySpan(const ImagePredictions& predictions,
                                        std::size_t limit) noexcept {
  return std::span<const Prediction>(predictions).first(std::min(limit, predictions.size()));
}

}  // namespace

std::span<const Prediction> SelectedPredictions::generalDisplay() const noexcept {
  return displaySpan(generalCandidates, generalDisplayLimit);
}

std::span<const Prediction> SelectedPredictions::characterDisplay() const noexcept {
  return displaySpan(characterCandidates, characterDisplayLimit);
}

PredictionPostprocessor::PredictionPostprocessor(PredictionSelectionPolicy policy)
    : policy_(policy) {
  validateCategoryPolicy(policy_.general, "general");
  validateCategoryPolicy(policy_.character, "character");
}

const PredictionSelectionPolicy& PredictionPostprocessor::policy() const noexcept { return policy_; }

SelectedPredictions PredictionPostprocessor::select(std::span<const float> confidence,
                                                    const TagVocabulary& vocabulary) const {
  if (confidence.size() != vocabulary.size()) {
    throw std::invalid_argument("confidence count does not match vocabulary size");
  }

  SelectedPredictions selected;
  selected.generalDisplayLimit = policy_.general.displayLimit;
  selected.characterDisplayLimit = policy_.character.displayLimit;
  selected.generalCandidates.reserve(std::min(policy_.general.candidateLimit, vocabulary.size()));
  selected.characterCandidates.reserve(
    std::min(policy_.character.candidateLimit, vocabulary.size()));
  for (std::size_t index = 0; index < confidence.size(); ++index) {
    const float value = confidence[index];
    if (!std::isfinite(value) || value < 0.0F || value > 1.0F) {
      throw std::invalid_argument("confidence must be finite and in [0, 1]");
    }
    const TagIndex tagIndex = static_cast<TagIndex>(index);
    const TagCategory category = vocabulary.at(tagIndex).category;
    if (category == kGeneralCategory && value > policy_.general.threshold) {
      selected.generalCandidates.push_back({tagIndex, value});
    } else if (category == kCharacterCategory && value > policy_.character.threshold) {
      selected.characterCandidates.push_back({tagIndex, value});
    } else if (category == kRatingCategory &&
               (!selected.rating || value > selected.rating->confidence ||
                (value == selected.rating->confidence && tagIndex < selected.rating->tagIndex))) {
      selected.rating = Prediction{tagIndex, value};
    }
  }

  sortAndLimit(selected.generalCandidates, policy_.general.candidateLimit);
  sortAndLimit(selected.characterCandidates, policy_.character.candidateLimit);
  return selected;
}

}  // namespace tagger::inference
