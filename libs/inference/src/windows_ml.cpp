#include "tagger/inference/windows_ml.hpp"
#include "windows_ml_internal.hpp"

#include <algorithm>
#include <filesystem>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#if defined(TAGGER_ENABLE_WINDOWS_ML) && defined(_WIN32)
#include <Windows.h>
#include <objbase.h>
#include <WinMLEpCatalog.h>
#include <onnxruntime_cxx_api.h>
#endif

namespace tagger::inference {

#if defined(TAGGER_ENABLE_WINDOWS_ML) && defined(_WIN32)
namespace {

class ScopedComInitializer {
 public:
  ScopedComInitializer() {
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    initialized_ = SUCCEEDED(hr);
  }
  ~ScopedComInitializer() {
    if (initialized_) CoUninitialize();
  }
  ScopedComInitializer(const ScopedComInitializer&) = delete;
  ScopedComInitializer& operator=(const ScopedComInitializer&) = delete;

 private:
  bool initialized_ = false;
};

std::string formatHresult(HRESULT hr) {
  std::ostringstream stream;
  stream << "0x" << std::uppercase << std::hex << std::setw(8) << std::setfill('0')
         << static_cast<std::uint32_t>(hr);
  return stream.str();
}

std::string readyStateName(WinMLEpReadyState state) {
  switch (state) {
    case WinMLEpReadyState_Ready:
      return "ready";
    case WinMLEpReadyState_NotReady:
      return "notReady";
    case WinMLEpReadyState_NotPresent:
      return "notPresent";
  }
  return "unknown";
}

std::string certificationName(WinMLEpCertification cert) {
  switch (cert) {
    case WinMLEpCertification_Certified:
      return "certified";
    case WinMLEpCertification_Uncertified:
      return "uncertified";
    case WinMLEpCertification_Unknown:
      return "unknown";
  }
  return "unknown";
}

std::string deviceTypeName(OrtHardwareDeviceType type) {
  switch (type) {
    case OrtHardwareDeviceType_CPU:
      return "cpu";
    case OrtHardwareDeviceType_GPU:
      return "gpu";
    case OrtHardwareDeviceType_NPU:
      return "npu";
  }
  return "unknown";
}

std::wstring utf8ToWide(std::string_view utf8) {
  if (utf8.empty()) return {};
  const int length = MultiByteToWideChar(
      CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
  if (length <= 0) return {};
  std::wstring wide(static_cast<std::size_t>(length), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                      wide.data(), length);
  return wide;
}

std::string queryEpLibraryPath(WinMLEpHandle ep, const WinMLEpInfo* info) {
  if (info && info->libraryPath && info->libraryPath[0] != '\0') {
    return info->libraryPath;
  }
  std::size_t size = 0;
  if (FAILED(WinMLEpGetLibraryPathSize(ep, &size)) || size == 0) {
    return {};
  }
  std::string buffer(size, '\0');
  std::size_t used = 0;
  if (FAILED(WinMLEpGetLibraryPath(ep, buffer.size(), buffer.data(), &used))) {
    return {};
  }
  while (!buffer.empty() && buffer.back() == '\0') {
    buffer.pop_back();
  }
  return buffer;
}

bool equalsIgnoreCase(std::string_view lhs, std::string_view rhs) {
  if (lhs.size() != rhs.size()) return false;
  for (std::size_t i = 0; i < lhs.size(); ++i) {
    const unsigned char a = static_cast<unsigned char>(lhs[i]);
    const unsigned char b = static_cast<unsigned char>(rhs[i]);
    const char la = (a >= 'A' && a <= 'Z') ? static_cast<char>(a - 'A' + 'a')
                                           : static_cast<char>(a);
    const char lb = (b >= 'A' && b <= 'Z') ? static_cast<char>(b - 'A' + 'a')
                                           : static_cast<char>(b);
    if (la != lb) return false;
  }
  return true;
}

bool isDeprecatedOrExperimentalEp(std::string_view epName) {
  return equalsIgnoreCase(epName, "WinMLCGExecutionProvider") ||
         equalsIgnoreCase(epName, "MIGraphXExecutionProvider");
}

int rankHardwareEpDevice(std::string_view epName, OrtHardwareDeviceType type) {
  if (equalsIgnoreCase(epName, "CPUExecutionProvider") ||
      isDeprecatedOrExperimentalEp(epName)) {
    return -1;
  }
  if (equalsIgnoreCase(epName, "NvTensorRTRTXExecutionProvider") &&
      type == OrtHardwareDeviceType_GPU) {
    return 100;
  }
  if (equalsIgnoreCase(epName, "AMDGPUExecutionProvider") &&
      type == OrtHardwareDeviceType_GPU) {
    return 95;
  }
  if (equalsIgnoreCase(epName, "OpenVINOExecutionProvider") &&
      type == OrtHardwareDeviceType_GPU) {
    return 90;
  }
  if (equalsIgnoreCase(epName, "QNNExecutionProvider") &&
      type == OrtHardwareDeviceType_NPU) {
    return 85;
  }
  if (equalsIgnoreCase(epName, "VitisAIExecutionProvider") &&
      type == OrtHardwareDeviceType_NPU) {
    return 80;
  }
  if (equalsIgnoreCase(epName, "OpenVINOExecutionProvider") &&
      type == OrtHardwareDeviceType_NPU) {
    return 75;
  }
  if (equalsIgnoreCase(epName, "WebGpuExecutionProvider") &&
      type == OrtHardwareDeviceType_GPU) {
    return 60;
  }
  if (equalsIgnoreCase(epName, "DmlExecutionProvider") &&
      type == OrtHardwareDeviceType_GPU) {
    return 50;
  }
  if (type == OrtHardwareDeviceType_GPU) return 70;
  if (type == OrtHardwareDeviceType_NPU) return 65;
  return -1;
}

struct EnumContext {
  Ort::Env* env = nullptr;
  bool downloadMissing = false;
  std::unordered_set<std::string> alreadyRegistered;
  std::vector<WindowsMlCatalogProviderInfo> providers;
};

BOOL CALLBACK enumProvidersCallback(WinMLEpHandle ep,
                                    const WinMLEpInfo* info,
                                    void* rawContext) {
  auto* ctx = static_cast<EnumContext*>(rawContext);
  if (!ctx || !info || !info->name || info->name[0] == '\0') {
    return TRUE;
  }

  WindowsMlCatalogProviderInfo entry;
  entry.name = info->name;
  entry.version = info->version ? info->version : "";
  entry.packageFamilyName = info->packageFamilyName ? info->packageFamilyName : "";
  entry.readyState = readyStateName(info->readyState);
  entry.certification = certificationName(info->certification);

  if (isDeprecatedOrExperimentalEp(entry.name)) {
    ctx->providers.push_back(std::move(entry));
    return TRUE;
  }

  WinMLEpReadyState currentState = info->readyState;
  const bool shouldAttachWithoutDownload =
      currentState == WinMLEpReadyState_NotReady;
  const bool shouldDownload =
      ctx->downloadMissing &&
      currentState == WinMLEpReadyState_NotPresent &&
      info->certification != WinMLEpCertification_Uncertified;

  if (shouldAttachWithoutDownload || shouldDownload) {
    const HRESULT ensureHr = WinMLEpEnsureReady(ep);
    if (FAILED(ensureHr)) {
      entry.error = "WinMLEpEnsureReady failed (" + formatHresult(ensureHr) + ")";
    } else {
      WinMLEpReadyState refreshed = currentState;
      if (SUCCEEDED(WinMLEpGetReadyState(ep, &refreshed))) {
        currentState = refreshed;
        entry.readyState = readyStateName(currentState);
      } else {
        currentState = WinMLEpReadyState_Ready;
        entry.readyState = "ready";
      }
    }
  }

  if (currentState == WinMLEpReadyState_Ready && ctx->env &&
      !ctx->alreadyRegistered.contains(entry.name)) {
    const std::string libraryPath = queryEpLibraryPath(ep, info);
    if (!libraryPath.empty()) {
      try {
        ctx->env->RegisterExecutionProviderLibrary(
            entry.name.c_str(), utf8ToWide(libraryPath));
        ctx->alreadyRegistered.insert(entry.name);
      } catch (const Ort::Exception& error) {
        entry.error = std::string("EP registration failed: ") + error.what();
      }
    }
  }

  ctx->providers.push_back(std::move(entry));
  return TRUE;
}

std::string friendlyEpDisplayName(std::string_view epName) {
  if (equalsIgnoreCase(epName, "NvTensorRTRTXExecutionProvider")) {
    return "NVIDIA TensorRT RTX";
  }
  if (equalsIgnoreCase(epName, "AMDGPUExecutionProvider")) return "AMD GPU";
  if (equalsIgnoreCase(epName, "OpenVINOExecutionProvider")) return "Intel OpenVINO";
  if (equalsIgnoreCase(epName, "QNNExecutionProvider")) return "Qualcomm QNN";
  if (equalsIgnoreCase(epName, "VitisAIExecutionProvider")) return "AMD VitisAI";
  if (equalsIgnoreCase(epName, "WebGpuExecutionProvider")) return "WebGPU";
  if (equalsIgnoreCase(epName, "DmlExecutionProvider")) return "DirectML";
  return std::string(epName);
}

// ORT environments can share the process-wide provider registry with in-process inference.
std::mutex catalogMutex;

WindowsMlStatus runWindowsMlCatalog(Ort::Env& env, bool downloadMissing) {
  std::lock_guard lock(catalogMutex);
  ScopedComInitializer com;
  WindowsMlStatus status;
  status.supported = true;

  EnumContext context;
  context.env = &env;
  context.downloadMissing = downloadMissing;

  try {
    for (const auto& device : env.GetEpDevices()) {
      if (const char* name = device.EpName(); name && name[0] != '\0') {
        context.alreadyRegistered.insert(name);
      }
    }
  } catch (const Ort::Exception&) {
    // Continue to catalog enumeration even if pre-scan throws.
  }

  WinMLEpCatalogHandle catalog = nullptr;
  const HRESULT createHr = WinMLEpCatalogCreate(&catalog);
  if (SUCCEEDED(createHr) && catalog != nullptr) {
    const HRESULT enumHr =
        WinMLEpCatalogEnumProviders(catalog, enumProvidersCallback, &context);
    if (FAILED(enumHr)) {
      status.error = "WinMLEpCatalogEnumProviders failed (" +
                     formatHresult(enumHr) + ")";
    }
    WinMLEpCatalogRelease(catalog);
  } else if (FAILED(createHr)) {
    // Older Windows builds (< Win11 24H2) may not expose the EP catalog;
    // DirectML remains available through the bundled ONNX Runtime.
    status.error = "Windows ML EP catalog unavailable (" +
                   formatHresult(createHr) + "); using bundled DirectML fallback if available.";
  }

  status.catalogProviders = std::move(context.providers);

  int bestRank = -1;
  std::string bestEpName;
  try {
    for (const auto& epDevice : env.GetEpDevices()) {
      const char* rawName = epDevice.EpName();
      const char* rawVendor = epDevice.EpVendor();
      const auto hw = epDevice.Device();
      const char* hwVendor = hw.Vendor();
      const auto hwType = hw.Type();

      WindowsMlEpDeviceInfo info;
      info.epName = rawName ? rawName : "";
      info.epVendor = rawVendor ? rawVendor : "";
      info.deviceType = deviceTypeName(hwType);
      info.deviceVendor = hwVendor ? hwVendor : "";

      const int rank = rankHardwareEpDevice(info.epName, hwType);
      if (rank > bestRank) {
        bestRank = rank;
        bestEpName = info.epName;
      }
      status.epDevices.push_back(std::move(info));
    }
  } catch (const Ort::Exception& error) {
    if (status.error.empty()) {
      status.error = std::string("Failed to enumerate ONNX Runtime EP devices: ") +
                     error.what();
    }
  }

  if (!bestEpName.empty()) {
    status.hardwareAccelerated = true;
    status.activeProvider = bestEpName;
    status.summary = "Windows ML (" + friendlyEpDisplayName(bestEpName) + ")";
    // Clear non-fatal catalog warning if DirectML or another hardware EP is active
    // and no catalog provider had an install error.
    const bool anyProviderError = std::ranges::any_of(
        status.catalogProviders,
        [](const auto& provider) { return !provider.error.empty(); });
    if (!downloadMissing && !anyProviderError && status.catalogProviders.empty()) {
      // Keep informative note when catalog isn't supported on older OS.
    } else if (!anyProviderError && SUCCEEDED(createHr)) {
      status.error.clear();
    }
  } else {
    status.hardwareAccelerated = false;
    status.summary = "Windows ML (no hardware EP available)";
  }

  return status;
}

}  // namespace

namespace detail {

WindowsMlStatus registerReadyWindowsMlProviders(Ort::Env& env) {
  return runWindowsMlCatalog(env, false);
}

std::vector<Ort::ConstEpDevice> rankedWindowsMlHardwareDevices(Ort::Env& env) {
  std::lock_guard lock(catalogMutex);
  struct Ranked {
    int rank;
    Ort::ConstEpDevice device;
  };
  std::vector<Ranked> candidates;
  for (const auto& epDevice : env.GetEpDevices()) {
    const char* rawName = epDevice.EpName();
    if (!rawName || rawName[0] == '\0') continue;
    const int rank = rankHardwareEpDevice(rawName, epDevice.Device().Type());
    if (rank >= 0) {
      candidates.push_back({rank, epDevice});
    }
  }
  std::stable_sort(candidates.begin(), candidates.end(),
                   [](const Ranked& lhs, const Ranked& rhs) {
                     return lhs.rank > rhs.rank;
                   });
  std::vector<Ort::ConstEpDevice> result;
  result.reserve(candidates.size());
  for (auto& item : candidates) {
    result.push_back(item.device);
  }
  return result;
}

std::string friendlyWindowsMlProviderLabel(std::string_view epName) {
  return friendlyEpDisplayName(epName);
}

}  // namespace detail

bool isWindowsMlSupported() noexcept { return true; }

WindowsMlStatus inspectWindowsMlStatus() {
  Ort::Env env(ORT_LOGGING_LEVEL_WARNING, "tagger-winml-inspect");
  return runWindowsMlCatalog(env, false);
}

WindowsMlStatus installWindowsMlProviders() {
  Ort::Env env(ORT_LOGGING_LEVEL_WARNING, "tagger-winml-install");
  return runWindowsMlCatalog(env, true);
}

#else

bool isWindowsMlSupported() noexcept { return false; }

WindowsMlStatus inspectWindowsMlStatus() {
  WindowsMlStatus status;
  status.supported = false;
  status.summary = "Windows ML is only available on Windows builds.";
  return status;
}

WindowsMlStatus installWindowsMlProviders() {
  return inspectWindowsMlStatus();
}

#endif

}  // namespace tagger::inference
