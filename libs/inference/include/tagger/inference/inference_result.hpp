#pragma once

#include <filesystem>
#include <string>

#include "tagger/inference/engine_registry.hpp"
#include "tagger/inference/inference_runtime.hpp"
#include "tagger/inference/prediction_postprocessor.hpp"

namespace tagger::inference {

// Serializes one local inference result as compact JSON. `tags` contains all
// persisted candidates selected by candidateLimit; `displayTags` applies the
// smaller UI displayLimit. Rating argmax is present in both arrays.
[[nodiscard]] std::string serializeLocalInferenceResultJson(
    const std::filesystem::path& imagePath,
    const ModelManifest& manifest,
    const InferenceModelIdentity& identity,
    InferenceBackend backend,
    const std::vector<BackendAttempt>& unavailableBackends,
    const SelectedPredictions& predictions,
    const TagVocabulary& vocabulary);

}  // namespace tagger::inference
