#pragma once

#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "tagger/inference/inference_engine.hpp"

namespace tagger::inference {

enum class InferenceBackend {
  tensorRt,
  windowsMl,
  onnxCuda,
  onnxCpu,
};

[[nodiscard]] std::string_view inferenceBackendName(InferenceBackend backend) noexcept;

// Factories throw this exception only when a backend is safely unavailable and
// the caller may try the next configured backend. Corrupt artifacts, invalid
// models, and backend initialization failures must use another exception type.
class BackendUnavailableError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

struct BackendAttempt {
  InferenceBackend backend = InferenceBackend::onnxCpu;
  std::string reason;
};

// Extensible runtime capability data; identifiers are not restricted to CUDA
// or TensorRT, and availability is separate from a job's selected backend.
struct InferenceBackendStatus {
  std::string id;
  std::string name;
  bool hardwareAccelerated = false;
  bool available = false;
  std::string reason;
};

struct SelectedInferenceEngine {
  std::unique_ptr<InferenceEngine> engine;
  InferenceBackend backend = InferenceBackend::onnxCpu;
  std::vector<BackendAttempt> unavailableBackends;
};

using InferenceEngineFactory = std::function<std::unique_ptr<InferenceEngine>()>;

class EngineRegistry {
 public:
  void registerFactory(InferenceBackend backend, InferenceEngineFactory factory);

  [[nodiscard]] bool contains(InferenceBackend backend) const noexcept;

  // Tries backends in caller-defined order. Missing registrations and explicit
  // BackendUnavailableError failures are recorded and skipped. Every other
  // exception is treated as fatal to avoid hiding corruption or bad config.
  [[nodiscard]] SelectedInferenceEngine create(
      const std::vector<InferenceBackend>& preference) const;

 private:
  struct Registration {
    InferenceBackend backend;
    InferenceEngineFactory factory;
  };

  std::vector<Registration> registrations_;
};

}  // namespace tagger::inference
