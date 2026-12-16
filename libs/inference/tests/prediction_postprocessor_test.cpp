#include "tagger/inference/prediction_postprocessor.hpp"

#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using tagger::inference::PredictionPostprocessor;
using tagger::inference::PredictionSelectionPolicy;
using tagger::inference::TagVocabulary;

void require(bool condition, std::string_view message) {
  if (!condition) {
    throw std::runtime_error(std::string(message));
  }
}

template <typename Function>
void requireInvalidArgument(Function&& function, std::string_view expectedMessage) {
  try {
    function();
  } catch (const std::invalid_argument& error) {
    require(std::string_view(error.what()).find(expectedMessage) != std::string_view::npos,
            "exception did not contain the expected message");
    return;
  }
  throw std::runtime_error("expected std::invalid_argument");
}

TagVocabulary testVocabulary() {
  return TagVocabulary::parseSelectedTagsCsv(
    "tag_id,name,category,count\n"
    "100,general_a,0,1\n"
    "101,rating_a,9,1\n"
    "102,character_a,4,1\n"
    "103,general_b,0,1\n"
    "104,rating_b,9,1\n"
    "105,character_b,4,1\n"
    "106,general_equal,0,1\n",
    "postprocessor.csv");
}

void testSelection() {
  PredictionSelectionPolicy policy;
  policy.general = {0.35F, 2, 1};
  policy.character = {0.85F, 2, 1};
  const PredictionPostprocessor postprocessor(policy);
  const TagVocabulary vocabulary = testVocabulary();
  const std::vector<float> confidence = {0.90F, 0.40F, 0.95F, 0.80F, 0.70F, 0.85F, 0.80F};

  const auto selected = postprocessor.select(confidence, vocabulary);
  require(selected.generalCandidates.size() == 2, "general candidate limit was not applied");
  require(selected.generalCandidates[0].tagIndex == 0, "general candidates were not sorted");
  require(selected.generalCandidates[1].tagIndex == 3,
          "equal confidence must use the lower tag index as tie-breaker");
  require(selected.characterCandidates.size() == 1, "strict character threshold was not applied");
  require(selected.characterCandidates[0].tagIndex == 2, "unexpected character candidate");
  require(selected.rating.has_value(), "rating argmax is missing");
  require(selected.rating->tagIndex == 4, "rating argmax selected the wrong output");
  require(selected.generalDisplay().size() == 1, "general display limit was not applied");
  require(selected.characterDisplay().size() == 1, "character display limit was not applied");
}

void testRatingTieBreak() {
  const PredictionPostprocessor postprocessor;
  const TagVocabulary vocabulary = testVocabulary();
  const std::vector<float> confidence = {0.0F, 0.75F, 0.0F, 0.0F, 0.75F, 0.0F, 0.0F};
  const auto selected = postprocessor.select(confidence, vocabulary);
  require(selected.rating && selected.rating->tagIndex == 1,
          "rating tie must use the lower tag index");
}

void testValidation() {
  PredictionSelectionPolicy invalidPolicy;
  invalidPolicy.general = {0.35F, 1, 2};
  requireInvalidArgument([&] { PredictionPostprocessor postprocessor(invalidPolicy); },
                         "display limit exceeds candidate limit");

  const PredictionPostprocessor postprocessor;
  const TagVocabulary vocabulary = testVocabulary();
  requireInvalidArgument(
    [&] { static_cast<void>(postprocessor.select(std::vector<float>{0.1F}, vocabulary)); },
    "confidence count");

  std::vector<float> invalidConfidence(vocabulary.size(), 0.1F);
  invalidConfidence[2] = std::numeric_limits<float>::quiet_NaN();
  requireInvalidArgument(
    [&] { static_cast<void>(postprocessor.select(invalidConfidence, vocabulary)); },
    "confidence must be finite");
  invalidConfidence[2] = 1.1F;
  requireInvalidArgument(
    [&] { static_cast<void>(postprocessor.select(invalidConfidence, vocabulary)); },
    "confidence must be finite");
}

}  // namespace

int main() {
  try {
    testSelection();
    testRatingTieBreak();
    testValidation();
    std::cout << "prediction_postprocessor_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "prediction_postprocessor_test failed: " << error.what() << '\n';
    return 1;
  }
}
