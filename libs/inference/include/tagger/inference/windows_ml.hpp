#pragma once

#include <string>
#include <vector>

namespace tagger::inference {

struct WindowsMlCatalogProviderInfo {
  std::string name;
  std::string version;
  std::string packageFamilyName;
  std::string readyState;     // "ready", "notReady", "notPresent", "unknown"
  std::string certification;  // "certified", "uncertified", "unknown"
  std::string error;
};

struct WindowsMlEpDeviceInfo {
  std::string epName;
  std::string epVendor;
  std::string deviceType;     // "gpu", "npu", "cpu", "unknown"
  std::string deviceVendor;
};

struct WindowsMlStatus {
  bool supported = false;
  bool hardwareAccelerated = false;
  std::string activeProvider;
  std::string summary;
  std::vector<WindowsMlCatalogProviderInfo> catalogProviders;
  std::vector<WindowsMlEpDeviceInfo> epDevices;
  std::string error;
};

// Returns true when this binary was built with the Windows ML C API and runtime.
[[nodiscard]] bool isWindowsMlSupported() noexcept;

// Enumerates already-installed Windows ML execution providers without starting
// any network downloads, registers ready EPs, and reports available hardware EPs.
[[nodiscard]] WindowsMlStatus inspectWindowsMlStatus();

// Calls WinMLEpEnsureReady for compatible Windows ML execution providers
// (downloading/attaching them as needed) and returns the updated status.
[[nodiscard]] WindowsMlStatus installWindowsMlProviders();

}  // namespace tagger::inference
