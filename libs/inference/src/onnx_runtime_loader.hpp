#pragma once

#include <onnxruntime_cxx_api.h>

namespace tagger::inference::detail {

// Ensures the ONNX Runtime C API table is bound before any Ort:: wrapper call.
// On Linux, libonnxruntime.so.1 is opened dynamically with dlopen/dlsym so
// binaries do not record an exact ELF symbol version (such as VERS_1.22.0)
// that rejects newer user-imported CUDA runtimes (e.g. 1.23+, 1.27+).
void ensureOnnxRuntimeApiInitialized();

struct OrtRuntimeGuard {
  OrtRuntimeGuard() { ensureOnnxRuntimeApiInitialized(); }
};

}  // namespace tagger::inference::detail
