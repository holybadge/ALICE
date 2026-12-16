#include "tagger/inference/inference_result.hpp"

#include <json/json.h>

#include <stdexcept>

namespace tagger::inference {
namespace {

Json::Value predictionJson(const Prediction& prediction,
                           const TagVocabulary& vocabulary) {
  const TagMetadata& tag = vocabulary.at(prediction.tagIndex);
  Json::Value value(Json::objectValue);
  value["tagIndex"] = Json::UInt64(prediction.tagIndex);
  value["name"] = tag.name;
  value["category"] = tag.category;
  value["confidence"] = prediction.confidence;
  return value;
}

void appendPredictions(Json::Value& array,
                       std::span<const Prediction> predictions,
                       const TagVocabulary& vocabulary) {
  for (const Prediction& prediction : predictions) {
    array.append(predictionJson(prediction, vocabulary));
  }
}

}  // namespace

std::string serializeLocalInferenceResultJson(
    const std::filesystem::path& imagePath,
    const ModelManifest& manifest,
    const InferenceModelIdentity& identity,
    InferenceBackend backend,
    const std::vector<BackendAttempt>& unavailableBackends,
    const SelectedPredictions& predictions,
    const TagVocabulary& vocabulary) {
  if (manifest.modelId != identity.modelId ||
      manifest.semanticModelRevision != identity.semanticModelSha256 ||
      manifest.artifactRevision != identity.sourceArtifactSha256 ||
      manifest.vocabularyRevision != identity.vocabularySha256 ||
      manifest.preprocessVersion != identity.preprocessVersion) {
    throw std::invalid_argument(
        "inference result manifest does not match model identity");
  }

  Json::Value root(Json::objectValue);
  root["schemaVersion"] = 1;
  root["imagePath"] = imagePath.string();

  Json::Value model(Json::objectValue);
  model["id"] = identity.modelId;
  model["revision"] = "sha256:" + identity.semanticModelSha256;
  model["artifactRevision"] = "sha256:" + identity.sourceArtifactSha256;
  model["vocabularyRevision"] = "sha256:" + identity.vocabularySha256;
  model["preprocessVersion"] = identity.preprocessVersion;
  root["model"] = std::move(model);

  Json::Value execution(Json::objectValue);
  execution["backend"] = std::string(inferenceBackendName(backend));
  Json::Value fallback(Json::arrayValue);
  for (const BackendAttempt& attempt : unavailableBackends) {
    Json::Value value(Json::objectValue);
    value["backend"] = std::string(inferenceBackendName(attempt.backend));
    value["reason"] = attempt.reason;
    fallback.append(std::move(value));
  }
  execution["unavailableBackends"] = std::move(fallback);
  root["execution"] = std::move(execution);

  Json::Value candidates(Json::arrayValue);
  appendPredictions(candidates, predictions.generalCandidates, vocabulary);
  appendPredictions(candidates, predictions.characterCandidates, vocabulary);
  if (predictions.rating) {
    candidates.append(predictionJson(*predictions.rating, vocabulary));
  }
  root["tags"] = std::move(candidates);

  Json::Value display(Json::arrayValue);
  appendPredictions(display, predictions.generalDisplay(), vocabulary);
  appendPredictions(display, predictions.characterDisplay(), vocabulary);
  if (predictions.rating) {
    display.append(predictionJson(*predictions.rating, vocabulary));
  }
  root["displayTags"] = std::move(display);

  Json::StreamWriterBuilder writer;
  writer["indentation"] = "";
  writer["commentStyle"] = "None";
  return Json::writeString(writer, root);
}

}  // namespace tagger::inference
