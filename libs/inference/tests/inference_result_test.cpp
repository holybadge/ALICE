#include "tagger/inference/inference_result.hpp"

#include <json/json.h>

#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace tagger::inference;

void require(bool condition, std::string_view message) {
  if (!condition) throw std::runtime_error(std::string(message));
}

}  // namespace

int main() {
  try {
    const TagVocabulary vocabulary = TagVocabulary::parseSelectedTagsCsv(
        "tag_id,name,category,count\n"
        "1,general_a,0,1\n"
        "2,general_b,0,1\n"
        "3,character_a,4,1\n"
        "4,rating_safe,9,1\n",
        "result-test.csv");
    ModelManifest manifest;
    manifest.modelId = "test-model";
    manifest.semanticModelRevision = std::string(64, '1');
    manifest.artifactRevision = std::string(64, '2');
    manifest.vocabularyRevision = std::string(64, '3');
    manifest.preprocessVersion = 1;
    const InferenceModelIdentity identity{
        manifest.modelId, manifest.semanticModelRevision,
        manifest.artifactRevision, manifest.vocabularyRevision, 1};
    SelectedPredictions predictions;
    predictions.generalCandidates = {{0, 0.9F}, {1, 0.8F}};
    predictions.characterCandidates = {{2, 0.95F}};
    predictions.rating = Prediction{3, 0.7F};
    predictions.generalDisplayLimit = 1;
    predictions.characterDisplayLimit = 1;

    const std::string text = serializeLocalInferenceResultJson(
        "/images/example.png", manifest, identity,
        InferenceBackend::onnxCpu,
        {{InferenceBackend::tensorRt, "TensorRT plan cache miss"}},
        predictions, vocabulary);
    Json::CharReaderBuilder reader;
    Json::Value root;
    std::string errors;
    std::istringstream stream(text);
    require(Json::parseFromStream(reader, stream, &root, &errors),
            "serialized result is not valid JSON");
    require(root["schemaVersion"].asInt() == 1 &&
                root["execution"]["backend"].asString() == "onnxCpu",
            "result identity or backend is incorrect");
    require(root["tags"].size() == 4,
            "candidate output did not preserve all candidates and rating");
    require(root["displayTags"].size() == 3,
            "display output did not apply category limits");
    require(root["execution"]["unavailableBackends"].size() == 1,
            "fallback attempts were not serialized");
    require(root["tags"][0]["tagIndex"].asUInt64() == 0 &&
                root["tags"][0]["name"].asString() == "general_a",
            "tag index was not resolved through vocabulary");

    manifest.artifactRevision = std::string(64, '4');
    bool rejected = false;
    try {
      static_cast<void>(serializeLocalInferenceResultJson(
          "image.png", manifest, identity, InferenceBackend::onnxCpu, {},
          predictions, vocabulary));
    } catch (const std::invalid_argument&) {
      rejected = true;
    }
    require(rejected, "manifest/identity mismatch was not rejected");

    std::cout << "inference_result_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "inference_result_test failed: " << error.what() << '\n';
    return 1;
  }
}
