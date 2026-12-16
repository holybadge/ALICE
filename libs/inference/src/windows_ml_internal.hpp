#pragma once

#include "tagger/inference/windows_ml.hpp"

#include <string>
#include <string_view>
#include <vector>

#if defined(TAGGER_ENABLE_WINDOWS_ML) && defined(_WIN32)
#include <onnxruntime_cxx_api.h>

namespace tagger::inference::detail {

WindowsMlStatus registerReadyWindowsMlProviders(Ort::Env& env);
std::vector<Ort::ConstEpDevice> rankedWindowsMlHardwareDevices(Ort::Env& env);
std::string friendlyWindowsMlProviderLabel(std::string_view epName);

}  // namespace tagger::inference::detail
#endif
