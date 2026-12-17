#include "onnx_runtime_loader.hpp"

#if defined(ORT_API_MANUAL_INIT) && defined(__linux__)
#include <dlfcn.h>

#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>
#endif

namespace tagger::inference::detail {

void ensureOnnxRuntimeApiInitialized() {
#if defined(ORT_API_MANUAL_INIT) && defined(__linux__)
  static std::mutex mutex;
  static bool initialized = false;

  std::lock_guard lock(mutex);
  if (initialized) {
    return;
  }

  std::vector<const char*> candidates{"libonnxruntime.so.1"};
#ifdef TAGGER_ONNXRUNTIME_FALLBACK_LIBRARY
  if (std::string(TAGGER_ONNXRUNTIME_FALLBACK_LIBRARY) != "libonnxruntime.so.1" &&
      std::string(TAGGER_ONNXRUNTIME_FALLBACK_LIBRARY) != "") {
    candidates.push_back(TAGGER_ONNXRUNTIME_FALLBACK_LIBRARY);
  }
#endif

  void* handle = nullptr;
  std::string primaryError;
  for (const char* candidate : candidates) {
    ::dlerror();
    handle = ::dlopen(candidate, RTLD_NOW | RTLD_LOCAL);
    if (handle != nullptr) {
      break;
    }
    const char* err = ::dlerror();
    if (primaryError.empty()) {
      primaryError = err ? err : (std::string("dlopen failed for ") + candidate);
    }
  }

  if (handle == nullptr) {
    throw std::runtime_error(
        "Failed to load ONNX Runtime shared library (libonnxruntime.so.1): " +
        primaryError);
  }

  using OrtGetApiBaseFn = const OrtApiBase*(ORT_API_CALL*)();
  ::dlerror();
  auto* getApiBase =
      reinterpret_cast<OrtGetApiBaseFn>(::dlsym(handle, "OrtGetApiBase"));
  const char* symError = ::dlerror();
  if (getApiBase == nullptr || symError != nullptr) {
    throw std::runtime_error(
        std::string("Failed to resolve OrtGetApiBase from ONNX Runtime: ") +
        (symError ? symError : "symbol not found"));
  }

  const OrtApiBase* apiBase = getApiBase();
  if (apiBase == nullptr) {
    throw std::runtime_error("OrtGetApiBase() returned null");
  }

  const OrtApi* api = apiBase->GetApi(ORT_API_VERSION);
  if (api == nullptr) {
    const char* version =
        apiBase->GetVersionString ? apiBase->GetVersionString() : "unknown";
    throw std::runtime_error(
        "Loaded ONNX Runtime (version " + std::string(version ? version : "unknown") +
        ") does not support required API version " +
        std::to_string(ORT_API_VERSION) +
        "; please use ONNX Runtime >= 1." + std::to_string(ORT_API_VERSION) + ".0");
  }

  // Intentionally keep `handle` loaded for the lifetime of the process; unloading
  // ONNX Runtime / CUDA shared libraries during static teardown is unsafe.
  Ort::InitApi(api);
  initialized = true;
#endif
}

}  // namespace tagger::inference::detail
