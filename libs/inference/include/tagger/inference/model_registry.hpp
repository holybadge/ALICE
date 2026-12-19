#pragma once

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "tagger/inference/inference_runtime.hpp"

namespace tagger::inference {

enum class DesktopPlatform {
  linux,
  windows,
};

struct ModelRootEnvironment {
  std::optional<std::filesystem::path> explicitRoot;
  std::optional<std::filesystem::path> taggerModelRoot;
  std::optional<std::filesystem::path> xdgDataHome;
  std::optional<std::filesystem::path> homeDirectory;
  std::optional<std::filesystem::path> localAppData;
};

// Precedence: explicitRoot, TAGGER_MODEL_ROOT, then platform data directory.
// Linux uses XDG_DATA_HOME/tagger/models or ~/.local/share/tagger/models.
// Windows uses LOCALAPPDATA/Tagger/models.
[[nodiscard]] std::filesystem::path resolveModelRoot(
    DesktopPlatform platform,
    const ModelRootEnvironment& environment);

// Reads the current process environment and applies the host platform policy.
[[nodiscard]] std::filesystem::path currentPlatformModelRoot(
    std::optional<std::filesystem::path> explicitRoot = std::nullopt);

struct InstalledModelPackage {
  std::filesystem::path directory;
  std::filesystem::path manifestPath;
  bool reused = false;
  ManifestModelPackage package;
};

inline constexpr std::string_view kEva02V3RepositoryProfile =
    "wd-eva02-large-tagger-v3";

struct ModelRegistryIssue {
  std::string code;
  std::optional<std::string> modelId;
  std::optional<std::string> revision;
};

struct ModelRegistryDiagnostics {
  std::size_t invalidPackageCount = 0;
  std::vector<ModelRegistryIssue> issues;
};

// Validates a complete source package, copies only manifest-declared files into
// a non-discoverable same-filesystem staging directory, revalidates it, and
// publishes MODEL_ROOT/<model-id>/<semantic-sha256> with rename. An existing
// byte-identical manifest/package is reused; conflicts or corruption are never
// overwritten.
[[nodiscard]] InstalledModelPackage installModelPackage(
    const std::filesystem::path& modelRoot,
    const std::filesystem::path& sourceManifestPath,
    std::vector<InferenceBackend> backendPreference);

// Imports a cloned, materialized repository using a named built-in profile.
// v1 supports the EVA02 v3 top-level layout: model.onnx + selected_tags.csv.
// Repository code and unrecognized files are never executed or copied.
[[nodiscard]] InstalledModelPackage installModelRepository(
    const std::filesystem::path& modelRoot,
    const std::filesystem::path& sourceDirectory,
    std::string_view profile,
    std::vector<InferenceBackend> backendPreference);

class ModelRegistry {
 public:
  static ModelRegistry load(const std::filesystem::path& modelRoot,
                            std::vector<InferenceBackend> backendPreference);

  // Keeps valid packages available while quarantining invalid manifests and
  // every package involved in a duplicate model identity.
  static ModelRegistry loadIsolated(
      const std::filesystem::path& modelRoot,
      std::vector<InferenceBackend> backendPreference,
      ModelRegistryDiagnostics& diagnostics);

  // Strictly read-only inspection variant of loadIsolated: never creates
  // directories and never removes abandoned .staging-* directories.
  // Returns an empty registry if modelRoot does not exist.
  static ModelRegistry inspectReadOnly(
      const std::filesystem::path& modelRoot,
      std::vector<InferenceBackend> backendPreference,
      ModelRegistryDiagnostics& diagnostics);

  [[nodiscard]] std::span<const ManifestModelPackage> packages() const noexcept;
  [[nodiscard]] std::vector<std::string_view> modelIds() const;
  [[nodiscard]] std::vector<std::string_view> revisions(
      std::string_view modelId) const;

  // Revisions are internal lowercase SHA-256 strings without "sha256:".
  [[nodiscard]] const ManifestModelPackage* find(
      std::string_view modelId,
      std::string_view semanticRevision) const noexcept;
  [[nodiscard]] const ManifestModelPackage& require(
      std::string_view modelId,
      std::string_view semanticRevision) const;

  // Succeeds only when exactly one revision of the model is installed.
  [[nodiscard]] const ManifestModelPackage& requireUnique(
      std::string_view modelId) const;

 private:
  explicit ModelRegistry(std::vector<ManifestModelPackage> packages);

  std::vector<ManifestModelPackage> packages_;
};

}  // namespace tagger::inference
