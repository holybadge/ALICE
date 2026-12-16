#include "tagger/inference/engine_registry.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace tagger::inference {

std::string_view inferenceBackendName(InferenceBackend backend) noexcept {
  switch (backend) {
    case InferenceBackend::tensorRt:
      return "tensorRt";
    case InferenceBackend::windowsMl:
      return "windowsMl";
    case InferenceBackend::onnxCuda:
      return "onnxCuda";
    case InferenceBackend::onnxCpu:
      return "onnxCpu";
  }
  return "unknown";
}

void EngineRegistry::registerFactory(InferenceBackend backend,
                                     InferenceEngineFactory factory) {
  if (!factory) throw std::invalid_argument("inference engine factory must not be empty");
  if (contains(backend)) {
    throw std::invalid_argument("inference backend factory is already registered");
  }
  registrations_.push_back({backend, std::move(factory)});
}

bool EngineRegistry::contains(InferenceBackend backend) const noexcept {
  return std::ranges::any_of(registrations_, [backend](const Registration& registration) {
    return registration.backend == backend;
  });
}

SelectedInferenceEngine EngineRegistry::create(
    const std::vector<InferenceBackend>& preference) const {
  if (preference.empty()) {
    throw std::invalid_argument("inference backend preference must not be empty");
  }

  std::vector<InferenceBackend> validated;
  validated.reserve(preference.size());
  for (const InferenceBackend backend : preference) {
    if (std::ranges::find(validated, backend) != validated.end()) {
      throw std::invalid_argument("inference backend preference contains a duplicate");
    }
    validated.push_back(backend);
  }

  std::vector<BackendAttempt> unavailable;
  unavailable.reserve(preference.size());
  for (const InferenceBackend backend : preference) {
    const auto registration =
        std::ranges::find_if(registrations_, [backend](const Registration& candidate) {
          return candidate.backend == backend;
        });
    if (registration == registrations_.end()) {
      unavailable.push_back({backend, "backend is not registered"});
      continue;
    }

    try {
      std::unique_ptr<InferenceEngine> engine = registration->factory();
      if (!engine) throw std::runtime_error("inference engine factory returned null");
      validateModelInfo(engine->modelInfo());
      return {std::move(engine), backend, std::move(unavailable)};
    } catch (const BackendUnavailableError& error) {
      unavailable.push_back({backend, error.what()});
    }
  }

  std::string message = "no requested inference backend is available";
  for (const BackendAttempt& attempt : unavailable) {
    message.append("; ");
    message.append(inferenceBackendName(attempt.backend));
    message.append(": ");
    message.append(attempt.reason);
  }
  throw BackendUnavailableError(message);
}

}  // namespace tagger::inference
