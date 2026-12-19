#include "tagger/inference/model_registry.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <json/json.h>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#endif

#ifndef _WIN32
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#endif

#include "tagger/core/portable_path.hpp"
#include "tagger/inference/tensorrt_cache.hpp"

namespace tagger::inference {
namespace {

#ifdef _WIN32
std::optional<std::filesystem::path> environmentPath(const wchar_t* name) {
  const wchar_t* value = _wgetenv(name);
  if (value == nullptr || *value == L'\0') return std::nullopt;
  return std::filesystem::path(value);
}
#else
std::optional<std::filesystem::path> environmentPath(const char* name) {
  const char* value = std::getenv(name);
  if (value == nullptr || *value == '\0') return std::nullopt;
  return std::filesystem::path(value);
}
#endif

std::filesystem::path requireAbsolute(std::filesystem::path path,
                                      const char* role) {
  if (path.empty() || !path.is_absolute()) {
    throw std::invalid_argument(std::string(role) + " must be an absolute path");
  }
  return path.lexically_normal();
}

void requireSafeDirectory(const std::filesystem::path& path, const char* role) {
  const auto ioPath = core::pathForFilesystem(path);
  if (std::filesystem::is_symlink(ioPath) ||
      !std::filesystem::is_directory(ioPath)) {
    throw std::runtime_error(std::string(role) +
                             " must be a non-symlink directory");
  }
}

void syncPath(const std::filesystem::path& path, bool directory) {
#ifndef _WIN32
  const int flags = O_RDONLY | O_CLOEXEC | (directory ? O_DIRECTORY : 0);
  const int descriptor = ::open(core::pathForFilesystem(path).c_str(), flags);
  if (descriptor < 0) {
    throw std::runtime_error("failed to open model package path for fsync: " +
                             std::string(std::strerror(errno)));
  }
  const int result = ::fsync(descriptor);
  const int syncError = errno;
  const int closeResult = ::close(descriptor);
  if (result != 0) {
    throw std::runtime_error("failed to fsync model package path: " +
                             std::string(std::strerror(syncError)));
  }
  if (closeResult != 0) {
    throw std::runtime_error(
        "failed to close model package path after fsync");
  }
#else
  // Win32 has no directory fsync equivalent available without volume access.
  // Flush the staged file contents before publishing their directory.  The
  // rename below requests write-through but cannot promise POSIX directory
  // fsync semantics or recovery from power loss on every filesystem/device.
  if (directory) return;
  const auto ioPath = core::pathForFilesystem(path);
  const HANDLE handle = ::CreateFileW(
      ioPath.c_str(), GENERIC_WRITE,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    throw std::runtime_error("failed to open model package file for flush: " +
                             std::to_string(::GetLastError()));
  }
  const BOOL flushed = ::FlushFileBuffers(handle);
  const DWORD flushError = flushed ? ERROR_SUCCESS : ::GetLastError();
  ::CloseHandle(handle);
  if (!flushed) {
    throw std::runtime_error("failed to flush model package file: " +
                             std::to_string(flushError));
  }
#endif
}

void publishRename(const std::filesystem::path& from,
                   const std::filesystem::path& to,
                   std::error_code& error) {
#ifdef _WIN32
  // No REPLACE_EXISTING or COPY_ALLOWED: publication must stay on the same
  // volume and must not overwrite an existing installation.  Microsoft's
  // explicit flush guarantee for WRITE_THROUGH concerns copy/delete moves;
  // it must not be interpreted as a directory fsync for this rename.
  const auto ioFrom = core::pathForFilesystem(from);
  const auto ioTo = core::pathForFilesystem(to);
  if (::MoveFileExW(ioFrom.c_str(), ioTo.c_str(), MOVEFILE_WRITE_THROUGH) != 0) {
    error.clear();
    return;
  }
  error = std::error_code(static_cast<int>(::GetLastError()),
                          std::system_category());
#else
  std::filesystem::rename(core::pathForFilesystem(from),
                          core::pathForFilesystem(to), error);
#endif
}

std::string stagingNonce() {
  std::random_device random;
  const auto timestamp =
      std::chrono::steady_clock::now().time_since_epoch().count();
  return std::to_string(timestamp) + "-" + std::to_string(random()) + "-" +
         std::to_string(random());
}

void validateBackendPreference(
    const std::vector<InferenceBackend>& backendPreference) {
  if (backendPreference.empty()) {
    throw std::invalid_argument(
        "model registry backend preference must not be empty");
  }
  std::vector<InferenceBackend> uniqueBackends;
  for (const InferenceBackend backend : backendPreference) {
    if (std::ranges::find(uniqueBackends, backend) != uniqueBackends.end()) {
      throw std::invalid_argument(
          "model registry backend preference contains a duplicate");
    }
    uniqueBackends.push_back(backend);
  }
}

void sortPackages(std::vector<ManifestModelPackage>& packages) {
  std::ranges::sort(packages, [](const ManifestModelPackage& left,
                                 const ManifestModelPackage& right) {
    if (left.manifest.modelId != right.manifest.modelId) {
      return left.manifest.modelId < right.manifest.modelId;
    }
    return left.manifest.semanticModelRevision <
           right.manifest.semanticModelRevision;
  });
}

class StagingCleanup {
 public:
  explicit StagingCleanup(std::filesystem::path path)
      : path_(std::move(path)) {}
  ~StagingCleanup() { cleanup(); }

  void cleanup() noexcept {
    if (!path_.empty()) {
      std::error_code ignored;
      std::filesystem::remove_all(core::pathForFilesystem(path_), ignored);
      path_.clear();
    }
  }

 private:
  std::filesystem::path path_;
};

// A process termination can happen after a staging directory is created but
// before the atomic publication rename.  The RAII cleanup above handles
// ordinary exceptions, while this pass removes only abandoned direct-child
// staging entries left by an earlier process.  Never recurse through a
// symlink/reparse point: an unexpected link is removed as a link itself.
void cleanupStagingDirectories(const std::filesystem::path& root) {
  const auto ioRoot = core::pathForFilesystem(root);
  if (!std::filesystem::exists(ioRoot)) return;
  std::error_code statusError;
  const auto status = std::filesystem::symlink_status(ioRoot, statusError);
  if (statusError || status.type() == std::filesystem::file_type::symlink ||
      !std::filesystem::is_directory(status)) {
    throw std::runtime_error(
        "model package installation root must be a non-symlink directory");
  }

  std::error_code iteratorError;
  std::filesystem::directory_iterator entries(ioRoot, iteratorError);
  if (iteratorError) {
    throw std::runtime_error("failed to inspect model package staging entries: " +
                             iteratorError.message());
  }
  std::vector<std::filesystem::path> abandonedEntries;
  for (const auto& entry : entries) {
    const std::string name = entry.path().filename().string();
    if (!name.starts_with(".staging-")) continue;

    std::error_code entryStatusError;
    const auto entryStatus = entry.symlink_status(entryStatusError);
    if (entryStatusError) {
      if (entryStatusError.default_error_condition() ==
          std::make_error_condition(std::errc::no_such_file_or_directory)) {
        continue;
      }
      throw std::runtime_error(
          "failed to inspect model package staging entry: " +
          entryStatusError.message());
    }
    if (entryStatus.type() != std::filesystem::file_type::directory &&
        entryStatus.type() != std::filesystem::file_type::symlink) {
      continue;
    }
    abandonedEntries.push_back(entry.path());
  }

  // Delete only after enumeration.  Removing a directory while a
  // directory_iterator is active can invalidate the iterator on Windows and
  // leave a second abandoned staging entry behind for the next startup.
  for (const auto& entry : abandonedEntries) {
    std::error_code entryStatusError;
    const auto entryStatus =
        std::filesystem::symlink_status(core::pathForFilesystem(entry),
                                        entryStatusError);
    if (entryStatusError) {
      if (entryStatusError.default_error_condition() ==
          std::make_error_condition(std::errc::no_such_file_or_directory)) {
        // Another startup/install pass may have removed this entry after the
        // first enumeration. Treat that race as already-cleaned work.
        continue;
      }
      throw std::runtime_error(
          "failed to inspect model package staging entry: " +
          entryStatusError.message());
    }
#ifdef _WIN32
    const auto ioEntry = core::pathForFilesystem(entry);
    const DWORD attributes = ::GetFileAttributesW(ioEntry.c_str());
    const bool isReparsePoint =
        attributes != INVALID_FILE_ATTRIBUTES &&
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
    const bool isReparsePoint = false;
#endif
    std::error_code removeError;
    if (entryStatus.type() == std::filesystem::file_type::symlink ||
        isReparsePoint) {
      std::filesystem::remove(core::pathForFilesystem(entry), removeError);
    } else {
      std::filesystem::remove_all(core::pathForFilesystem(entry), removeError);
    }
    if (removeError.default_error_condition() ==
        std::make_error_condition(std::errc::no_such_file_or_directory)) {
      continue;
    }
    if (removeError) {
      throw std::runtime_error("failed to remove abandoned model package staging "
                               "entry: " +
                               removeError.message());
    }
  }
}

bool pathIsAncestor(const std::filesystem::path& possibleAncestor,
                    const std::filesystem::path& path) {
  auto ancestor = possibleAncestor.begin();
  auto child = path.begin();
  for (; ancestor != possibleAncestor.end() && child != path.end();
       ++ancestor, ++child) {
    if (*ancestor != *child) return false;
  }
  return ancestor == possibleAncestor.end() && child != path.end();
}

void validateInstallPaths(const ModelManifest& manifest) {
  const std::array<std::filesystem::path, 3> paths{
      manifest.semanticModelRelativePath,
      manifest.sourceArtifactRelativePath,
      manifest.vocabularyRelativePath};
  const bool sharedModelArtifact =
      manifest.semanticModelRelativePath == manifest.sourceArtifactRelativePath &&
      manifest.semanticModelRevision == manifest.artifactRevision;
  for (std::size_t left = 0; left < paths.size(); ++left) {
    if (paths[left] == "manifest.json") {
      throw std::invalid_argument(
          "model package file path collides with manifest.json");
    }
    for (std::size_t right = left + 1; right < paths.size(); ++right) {
      if (left == 0 && right == 1 && sharedModelArtifact) {
        continue;
      }
      if (paths[left] == paths[right]) {
        throw std::invalid_argument(
            "model package file paths must be distinct");
      }
      if (pathIsAncestor(paths[left], paths[right]) ||
          pathIsAncestor(paths[right], paths[left])) {
        throw std::invalid_argument(
            "model package file paths have a directory collision");
      }
    }
  }
}

void copyPackageFile(const std::filesystem::path& source,
                     const std::filesystem::path& destination,
                     std::set<std::filesystem::path>& createdDirectories) {
  const auto ioSource = core::pathForFilesystem(source);
  const auto ioDestination = core::pathForFilesystem(destination);
  if (std::filesystem::is_symlink(ioSource) ||
      !std::filesystem::is_regular_file(ioSource)) {
    throw std::runtime_error(
        "model package source changed or became unsafe during installation");
  }
  std::filesystem::path directory = destination.parent_path();
  std::vector<std::filesystem::path> missing;
  while (!std::filesystem::exists(core::pathForFilesystem(directory))) {
    missing.push_back(directory);
    directory = directory.parent_path();
  }
  for (auto iterator = missing.rbegin(); iterator != missing.rend(); ++iterator) {
    if (!std::filesystem::create_directory(
            core::pathForFilesystem(*iterator))) {
      throw std::runtime_error(
          "failed to create model package staging subdirectory");
    }
    createdDirectories.insert(*iterator);
  }
  std::filesystem::copy_file(ioSource, ioDestination,
                             std::filesystem::copy_options::none);
#ifdef _WIN32
  // CopyFile preserves the source read-only flag.  These are private staging
  // copies, and FlushFileBuffers requires a handle opened with GENERIC_WRITE.
  const DWORD attributes = ::GetFileAttributesW(ioDestination.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES ||
      ((attributes & FILE_ATTRIBUTE_READONLY) != 0 &&
        !::SetFileAttributesW(ioDestination.c_str(),
                            attributes & ~FILE_ATTRIBUTE_READONLY))) {
    throw std::runtime_error("failed to prepare staged model file for flush: " +
                             std::to_string(::GetLastError()));
  }
#endif
}

InstalledModelPackage validateExistingInstall(
    const std::filesystem::path& target,
    const std::filesystem::path& sourceManifest,
    const std::vector<InferenceBackend>& backendPreference) {
  requireSafeDirectory(target, "installed model package directory");
  const std::filesystem::path targetManifest = target / "manifest.json";
  ManifestModelPackage package =
      loadInferenceModelManifest(targetManifest, backendPreference);
  if (sha256File(targetManifest) != sha256File(sourceManifest)) {
    throw std::runtime_error(
        "installed model package conflicts with the source manifest");
  }
  return {target, targetManifest, true, std::move(package)};
}

bool isGitLfsPointer(const std::filesystem::path& path) {
  std::ifstream stream(core::pathForFilesystem(path), std::ios::binary);
  std::string prefix(64, '\0');
  stream.read(prefix.data(), static_cast<std::streamsize>(prefix.size()));
  prefix.resize(static_cast<std::size_t>(stream.gcount()));
  return prefix.starts_with("version https://git-lfs.github.com/spec/v1");
}

Json::Value eva02V3Manifest(std::string_view semanticHash,
                           std::string_view vocabularyHash,
                           std::size_t tagCount) {
  Json::Value root(Json::objectValue);
  root["schemaVersion"] = 1;
  root["id"] = std::string(kEva02V3RepositoryProfile);
  root["revision"] = "sha256:" + std::string(semanticHash);
  root["artifactRevision"] = "sha256:" + std::string(semanticHash);
  root["files"]["semanticModel"] = "model.onnx";
  root["files"]["sourceArtifact"] = "model.onnx";
  root["files"]["vocabulary"] = "selected_tags.csv";
  root["vocabulary"]["id"] = "wd-v3-selected-tags";
  root["vocabulary"]["revision"] = "sha256:" + std::string(vocabularyHash);
  root["vocabulary"]["tagCount"] = Json::UInt64(tagCount);
  root["input"]["width"] = 448;
  root["input"]["height"] = 448;
  root["input"]["layout"] = "nhwc";
  root["input"]["tensorType"] = "float32";
  root["input"]["channelOrder"] = "bgr";
  root["preprocess"]["version"] = 1;
  root["preprocess"]["orientation"] = "applyExif";
  root["preprocess"]["alphaComposite"] = "white";
  root["preprocess"]["fit"] = "containSquare";
  root["preprocess"]["padding"] = "center";
  root["preprocess"]["resize"] = "bicubic";
  root["preprocess"]["acceptedUploadEncodings"].append("image/webp");
  root["preprocess"]["acceptedUploadEncodings"].append("image/png");
  auto category = [](std::string name, double threshold, Json::UInt64 candidate,
                     Json::UInt64 display, std::string selection) {
    Json::Value value(Json::objectValue);
    value["name"] = std::move(name);
    value["threshold"] = threshold;
    value["candidateLimit"] = candidate;
    value["displayLimit"] = display;
    value["selection"] = std::move(selection);
    return value;
  };
  root["categories"]["0"] = category("general", 0.35, 64, 8, "topConfidence");
  root["categories"]["4"] = category("character", 0.85, 32, 8, "topConfidence");
  root["categories"]["9"]["name"] = "rating";
  root["categories"]["9"]["candidateLimit"] = Json::UInt64(4);
  root["categories"]["9"]["displayLimit"] = Json::UInt64(1);
  root["categories"]["9"]["selection"] = "argmax";
  return root;
}

void writeCompactJson(const std::filesystem::path& path, const Json::Value& value) {
  Json::StreamWriterBuilder builder;
  builder["indentation"] = "";
  builder["commentStyle"] = "None";
  std::ofstream stream(core::pathForFilesystem(path),
                       std::ios::binary | std::ios::trunc);
  stream << Json::writeString(builder, value) << '\n';
  if (!stream) throw std::runtime_error("failed to write generated model manifest");
}

bool sameRepositoryProfile(const ManifestModelPackage& left,
                           const ManifestModelPackage& right) {
  const auto& a = left.manifest;
  const auto& b = right.manifest;
  return left.modelPackage.identity == right.modelPackage.identity &&
         a.vocabularyId == b.vocabularyId && a.tagCount == b.tagCount &&
         a.input == b.input && a.tensorType == b.tensorType &&
         a.channelOrder == b.channelOrder && a.orientation == b.orientation &&
         a.alphaComposite == b.alphaComposite && a.fit == b.fit &&
         a.padding == b.padding && a.resize == b.resize &&
         a.acceptedUploadEncodings == b.acceptedUploadEncodings &&
         a.general.name == b.general.name && a.general.threshold == b.general.threshold &&
         a.general.candidateLimit == b.general.candidateLimit &&
         a.general.displayLimit == b.general.displayLimit &&
         a.general.selection == b.general.selection &&
         a.character.name == b.character.name &&
         a.character.threshold == b.character.threshold &&
         a.character.candidateLimit == b.character.candidateLimit &&
         a.character.displayLimit == b.character.displayLimit &&
         a.character.selection == b.character.selection &&
         a.rating.name == b.rating.name &&
         a.rating.candidateLimit == b.rating.candidateLimit &&
         a.rating.displayLimit == b.rating.displayLimit &&
         a.rating.selection == b.rating.selection;
}

}  // namespace

std::filesystem::path resolveModelRoot(
    DesktopPlatform platform,
    const ModelRootEnvironment& environment) {
  if (environment.explicitRoot) {
    return requireAbsolute(*environment.explicitRoot, "explicit model root");
  }
  if (environment.taggerModelRoot) {
    return requireAbsolute(*environment.taggerModelRoot, "TAGGER_MODEL_ROOT");
  }
  if (platform == DesktopPlatform::linux) {
    if (environment.xdgDataHome) {
      return requireAbsolute(*environment.xdgDataHome, "XDG_DATA_HOME") /
             "tagger/models";
    }
    if (!environment.homeDirectory) {
      throw std::invalid_argument(
          "HOME is required when XDG_DATA_HOME is not set");
    }
    return requireAbsolute(*environment.homeDirectory, "HOME") /
           ".local/share/tagger/models";
  }
  if (!environment.localAppData) {
    throw std::invalid_argument("LOCALAPPDATA is required on Windows");
  }
  return requireAbsolute(*environment.localAppData, "LOCALAPPDATA") /
         "Tagger/models";
}

std::filesystem::path currentPlatformModelRoot(
    std::optional<std::filesystem::path> explicitRoot) {
  ModelRootEnvironment environment;
  environment.explicitRoot = std::move(explicitRoot);
#ifdef _WIN32
  environment.taggerModelRoot = environmentPath(L"TAGGER_MODEL_ROOT");
  environment.localAppData = environmentPath(L"LOCALAPPDATA");
  return resolveModelRoot(DesktopPlatform::windows, environment);
#else
  environment.taggerModelRoot = environmentPath("TAGGER_MODEL_ROOT");
  environment.xdgDataHome = environmentPath("XDG_DATA_HOME");
  environment.homeDirectory = environmentPath("HOME");
  return resolveModelRoot(DesktopPlatform::linux, environment);
#endif
}

InstalledModelPackage installModelPackage(
    const std::filesystem::path& modelRoot,
    const std::filesystem::path& sourceManifestPath,
    std::vector<InferenceBackend> backendPreference) {
  const std::filesystem::path root =
      requireAbsolute(modelRoot, "model package installation root");
  ManifestModelPackage source =
      loadInferenceModelManifest(sourceManifestPath, backendPreference);
  validateInstallPaths(source.manifest);
  const std::string sourceManifestHash = sha256File(sourceManifestPath);

  std::filesystem::create_directories(core::pathForFilesystem(root));
  requireSafeDirectory(root, "model package installation root");
  cleanupStagingDirectories(root);
  const std::filesystem::path modelDirectory =
      root / source.manifest.modelId;
  const std::filesystem::path target =
      modelDirectory / source.manifest.semanticModelRevision;
  if (std::filesystem::exists(core::pathForFilesystem(target)) ||
      std::filesystem::is_symlink(core::pathForFilesystem(target))) {
    return validateExistingInstall(target, sourceManifestPath,
                                   backendPreference);
  }

  const std::filesystem::path stagingRoot =
      root / (".staging-" + stagingNonce());
  if (!std::filesystem::create_directory(core::pathForFilesystem(stagingRoot))) {
    throw std::runtime_error(
        "failed to create model package staging directory");
  }
  StagingCleanup cleanup(stagingRoot);
  const std::filesystem::path stagingModel =
      stagingRoot / source.manifest.modelId;
  const std::filesystem::path stagingRevision =
      stagingModel / source.manifest.semanticModelRevision;
  std::filesystem::create_directories(core::pathForFilesystem(stagingRevision));

  std::set<std::filesystem::path> createdDirectories;
  const std::filesystem::path stagedManifest =
      stagingRevision / "manifest.json";
  copyPackageFile(sourceManifestPath, stagedManifest, createdDirectories);
  copyPackageFile(source.modelPackage.config.semanticModelPath,
                  stagingRevision /
                      source.manifest.semanticModelRelativePath,
                  createdDirectories);
  if (source.manifest.sourceArtifactRelativePath !=
      source.manifest.semanticModelRelativePath) {
    copyPackageFile(source.modelPackage.config.sourceArtifactPath,
                    stagingRevision /
                        source.manifest.sourceArtifactRelativePath,
                    createdDirectories);
  }
  copyPackageFile(source.modelPackage.config.vocabularyPath,
                  stagingRevision / source.manifest.vocabularyRelativePath,
                  createdDirectories);

  ManifestModelPackage staged =
      loadInferenceModelManifest(stagedManifest, backendPreference);
  if (staged.modelPackage.identity != source.modelPackage.identity ||
      sha256File(stagedManifest) != sourceManifestHash) {
    throw std::runtime_error(
        "model package source changed during installation");
  }

  syncPath(stagedManifest, false);
  syncPath(staged.modelPackage.config.semanticModelPath, false);
  if (staged.modelPackage.config.sourceArtifactPath !=
      staged.modelPackage.config.semanticModelPath) {
    syncPath(staged.modelPackage.config.sourceArtifactPath, false);
  }
  syncPath(staged.modelPackage.config.vocabularyPath, false);
  std::vector<std::filesystem::path> directories(createdDirectories.begin(),
                                                  createdDirectories.end());
  std::ranges::sort(directories, [](const auto& left, const auto& right) {
    return std::distance(left.begin(), left.end()) >
           std::distance(right.begin(), right.end());
  });
  for (const auto& directory : directories) syncPath(directory, true);
  syncPath(stagingRevision, true);
  syncPath(stagingModel, true);
  syncPath(stagingRoot, true);

  if (std::filesystem::exists(core::pathForFilesystem(modelDirectory)) ||
      std::filesystem::is_symlink(core::pathForFilesystem(modelDirectory))) {
    requireSafeDirectory(modelDirectory, "installed model directory");
  } else if (!std::filesystem::create_directory(
                 core::pathForFilesystem(modelDirectory))) {
    requireSafeDirectory(modelDirectory, "installed model directory");
  }
  syncPath(modelDirectory, true);
  syncPath(root, true);

  std::error_code renameError;
  publishRename(stagingRevision, target, renameError);
  if (renameError) {
    if (!std::filesystem::exists(core::pathForFilesystem(target)) &&
        !std::filesystem::is_symlink(core::pathForFilesystem(target))) {
      throw std::runtime_error("failed to publish model package: " +
                               renameError.message());
    }
    InstalledModelPackage reused = validateExistingInstall(
        target, sourceManifestPath, backendPreference);
    cleanup.cleanup();
    syncPath(root, true);
    return reused;
  }

  syncPath(modelDirectory, true);
  cleanup.cleanup();
  syncPath(root, true);
  ManifestModelPackage installed =
      loadInferenceModelManifest(target / "manifest.json", backendPreference);
  return {target, target / "manifest.json", false, std::move(installed)};
}

InstalledModelPackage installModelRepository(
    const std::filesystem::path& modelRoot,
    const std::filesystem::path& sourceDirectory,
    std::string_view profile,
    std::vector<InferenceBackend> backendPreference) {
  if (profile != kEva02V3RepositoryProfile) {
    throw std::invalid_argument("model repository profile is unsupported");
  }
  validateBackendPreference(backendPreference);
  const std::filesystem::path root =
      requireAbsolute(modelRoot, "model repository installation root");
  const std::filesystem::path source =
      requireAbsolute(sourceDirectory, "model repository source");
  requireSafeDirectory(source, "model repository source");
  const std::filesystem::path sourceModel = source / "model.onnx";
  const std::filesystem::path sourceVocabulary = source / "selected_tags.csv";
  if (std::filesystem::is_symlink(core::pathForFilesystem(sourceModel)) ||
      !std::filesystem::is_regular_file(core::pathForFilesystem(sourceModel)) ||
      std::filesystem::is_symlink(core::pathForFilesystem(sourceVocabulary)) ||
      !std::filesystem::is_regular_file(core::pathForFilesystem(sourceVocabulary))) {
    throw std::invalid_argument(
        "model repository must contain regular top-level model.onnx and selected_tags.csv files");
  }
  if (isGitLfsPointer(sourceModel)) {
    throw std::invalid_argument(
        "model repository model.onnx is a Git LFS pointer; materialize repository files first");
  }
  const TagVocabulary vocabulary =
      TagVocabulary::loadSelectedTagsCsv(sourceVocabulary);
  bool hasGeneral = false;
  bool hasCharacter = false;
  bool hasRating = false;
  std::size_t ratingCount = 0;
  for (const TagMetadata& tag : vocabulary.tags()) {
    if (tag.category == 0) hasGeneral = true;
    else if (tag.category == 4) hasCharacter = true;
    else if (tag.category == 9) {
      hasRating = true;
      ++ratingCount;
    } else {
      throw std::invalid_argument(
          "EVA02 v3 vocabulary contains an unsupported category");
    }
  }
  if (!hasGeneral || !hasCharacter || !hasRating || ratingCount != 4) {
    throw std::invalid_argument(
        "EVA02 v3 vocabulary must contain general, character, and four rating tags");
  }

  std::filesystem::create_directories(core::pathForFilesystem(root));
  requireSafeDirectory(root, "model repository installation root");
  cleanupStagingDirectories(root);
  const std::filesystem::path stagingRoot =
      root / (".staging-" + stagingNonce());
  if (!std::filesystem::create_directory(core::pathForFilesystem(stagingRoot))) {
    throw std::runtime_error("failed to create model repository staging directory");
  }
  StagingCleanup cleanup(stagingRoot);
  const std::filesystem::path stagingModel =
      stagingRoot / std::string(kEva02V3RepositoryProfile);
  const std::filesystem::path stagingRevisionPlaceholder = stagingModel / "pending";
  std::filesystem::create_directories(
      core::pathForFilesystem(stagingRevisionPlaceholder));
  std::set<std::filesystem::path> createdDirectories;
  const auto stagedModel = stagingRevisionPlaceholder / "model.onnx";
  const auto stagedVocabulary = stagingRevisionPlaceholder / "selected_tags.csv";
  copyPackageFile(sourceModel, stagedModel, createdDirectories);
  copyPackageFile(sourceVocabulary, stagedVocabulary, createdDirectories);
  const std::string semanticHash = sha256File(stagedModel);
  const std::string vocabularyHash = sha256File(stagedVocabulary);
  if (sha256File(sourceModel) != semanticHash ||
      sha256File(sourceVocabulary) != vocabularyHash) {
    throw std::runtime_error("model repository source changed during import");
  }
  const auto stagedManifest = stagingRevisionPlaceholder / "manifest.json";
  writeCompactJson(stagedManifest,
                   eva02V3Manifest(semanticHash, vocabularyHash,
                                  vocabulary.size()));
  const std::filesystem::path stagingRevision = stagingModel / semanticHash;
  std::filesystem::rename(core::pathForFilesystem(stagingRevisionPlaceholder),
                          core::pathForFilesystem(stagingRevision));
  ManifestModelPackage staged =
      loadInferenceModelManifest(stagingRevision / "manifest.json", backendPreference);

  const std::filesystem::path modelDirectory =
      root / std::string(kEva02V3RepositoryProfile);
  const std::filesystem::path target = modelDirectory / semanticHash;
  if (std::filesystem::exists(core::pathForFilesystem(target)) ||
      std::filesystem::is_symlink(core::pathForFilesystem(target))) {
    requireSafeDirectory(target, "installed model package directory");
    ManifestModelPackage installed = loadInferenceModelManifest(
        target / "manifest.json", backendPreference);
    if (!sameRepositoryProfile(installed, staged)) {
      throw std::runtime_error(
          "installed model package conflicts with the repository import");
    }
    return {target, target / "manifest.json", true, std::move(installed)};
  }

  syncPath(stagingRevision / "manifest.json", false);
  syncPath(staged.modelPackage.config.semanticModelPath, false);
  if (staged.modelPackage.config.sourceArtifactPath !=
      staged.modelPackage.config.semanticModelPath) {
    syncPath(staged.modelPackage.config.sourceArtifactPath, false);
  }
  syncPath(staged.modelPackage.config.vocabularyPath, false);
  syncPath(stagingRevision, true);
  syncPath(stagingModel, true);
  syncPath(stagingRoot, true);
  if (std::filesystem::exists(core::pathForFilesystem(modelDirectory)) ||
      std::filesystem::is_symlink(core::pathForFilesystem(modelDirectory))) {
    requireSafeDirectory(modelDirectory, "installed model directory");
  } else if (!std::filesystem::create_directory(
                 core::pathForFilesystem(modelDirectory))) {
    requireSafeDirectory(modelDirectory, "installed model directory");
  }
  syncPath(modelDirectory, true);
  syncPath(root, true);
  std::error_code renameError;
  publishRename(stagingRevision, target, renameError);
  if (renameError) {
    if (!std::filesystem::exists(core::pathForFilesystem(target)) &&
        !std::filesystem::is_symlink(core::pathForFilesystem(target))) {
      throw std::runtime_error("failed to publish model repository: " +
                               renameError.message());
    }
    ManifestModelPackage installed = loadInferenceModelManifest(
        target / "manifest.json", backendPreference);
    if (!sameRepositoryProfile(installed, staged)) {
      throw std::runtime_error(
          "installed model package conflicts with the repository import");
    }
    cleanup.cleanup();
    syncPath(root, true);
    return {target, target / "manifest.json", true, std::move(installed)};
  }
  syncPath(modelDirectory, true);
  cleanup.cleanup();
  syncPath(root, true);
  ManifestModelPackage installed = loadInferenceModelManifest(
      target / "manifest.json", backendPreference);
  return {target, target / "manifest.json", false, std::move(installed)};
}

ModelRegistry ModelRegistry::load(
    const std::filesystem::path& modelRoot,
    std::vector<InferenceBackend> backendPreference) {
  validateBackendPreference(backendPreference);
  cleanupStagingDirectories(modelRoot);
  std::vector<ManifestModelPackage> packages;
  for (const std::filesystem::path& manifest :
       discoverModelManifests(modelRoot)) {
    try {
      packages.push_back(
          loadInferenceModelManifest(manifest, backendPreference));
    } catch (const std::exception& error) {
      throw std::runtime_error("failed to load model manifest " +
                               manifest.string() + ": " + error.what());
    }
  }
  sortPackages(packages);
  for (std::size_t index = 1; index < packages.size(); ++index) {
    const ModelManifest& previous = packages[index - 1].manifest;
    const ModelManifest& current = packages[index].manifest;
    if (previous.modelId == current.modelId &&
        previous.semanticModelRevision == current.semanticModelRevision) {
      throw std::runtime_error(
          "duplicate installed model ID and semantic revision: " +
          current.modelId + "/" + current.semanticModelRevision);
    }
  }
  return ModelRegistry(std::move(packages));
}

namespace {

std::vector<ManifestModelPackage> loadIsolatedPackagesImpl(
    const std::filesystem::path& modelRoot,
    std::vector<InferenceBackend> backendPreference,
    ModelRegistryDiagnostics& diagnostics,
    bool allowCleanup,
    bool allowMissingRoot) {
  validateBackendPreference(backendPreference);
  diagnostics = {};
  const auto ioRoot = core::pathForFilesystem(modelRoot);
  std::error_code statusError;
  const auto rootStatus = std::filesystem::symlink_status(ioRoot, statusError);
  if (allowMissingRoot) {
    if (statusError &&
        statusError.default_error_condition() ==
            std::make_error_condition(std::errc::no_such_file_or_directory)) {
      return {};
    }
    if (!statusError &&
        rootStatus.type() == std::filesystem::file_type::not_found) {
      return {};
    }
    if (statusError) {
      throw std::runtime_error("failed to inspect model root: " +
                               statusError.message());
    }
  }
  if (allowCleanup) {
    cleanupStagingDirectories(modelRoot);
  }
  std::vector<ManifestModelPackage> candidates;
  for (const std::filesystem::path& manifest :
       discoverModelManifests(modelRoot)) {
    try {
      candidates.push_back(
          loadInferenceModelManifest(manifest, backendPreference));
    } catch (const std::exception&) {
      ++diagnostics.invalidPackageCount;
      diagnostics.issues.push_back({"manifest_invalid", std::nullopt,
                                    std::nullopt});
    }
  }
  sortPackages(candidates);

  std::vector<ManifestModelPackage> packages;
  for (std::size_t begin = 0; begin < candidates.size();) {
    std::size_t end = begin + 1;
    while (end < candidates.size() &&
           candidates[end].manifest.modelId ==
               candidates[begin].manifest.modelId &&
           candidates[end].manifest.semanticModelRevision ==
               candidates[begin].manifest.semanticModelRevision) {
      ++end;
    }
    if (end - begin == 1) {
      packages.push_back(std::move(candidates[begin]));
    } else {
      diagnostics.invalidPackageCount += end - begin;
      diagnostics.issues.push_back(
          {"duplicate_identity", candidates[begin].manifest.modelId,
           candidates[begin].manifest.semanticModelRevision});
    }
    begin = end;
  }
  return packages;
}

}  // namespace

ModelRegistry ModelRegistry::loadIsolated(
    const std::filesystem::path& modelRoot,
    std::vector<InferenceBackend> backendPreference,
    ModelRegistryDiagnostics& diagnostics) {
  return ModelRegistry(loadIsolatedPackagesImpl(
      modelRoot, std::move(backendPreference), diagnostics,
      /*allowCleanup=*/true, /*allowMissingRoot=*/false));
}

ModelRegistry ModelRegistry::inspectReadOnly(
    const std::filesystem::path& modelRoot,
    std::vector<InferenceBackend> backendPreference,
    ModelRegistryDiagnostics& diagnostics) {
  return ModelRegistry(loadIsolatedPackagesImpl(
      modelRoot, std::move(backendPreference), diagnostics,
      /*allowCleanup=*/false, /*allowMissingRoot=*/true));
}

ModelRegistry::ModelRegistry(std::vector<ManifestModelPackage> packages)
    : packages_(std::move(packages)) {}

std::span<const ManifestModelPackage> ModelRegistry::packages() const noexcept {
  return packages_;
}

std::vector<std::string_view> ModelRegistry::modelIds() const {
  std::vector<std::string_view> result;
  for (const ManifestModelPackage& package : packages_) {
    if (result.empty() || result.back() != package.manifest.modelId) {
      result.push_back(package.manifest.modelId);
    }
  }
  return result;
}

std::vector<std::string_view> ModelRegistry::revisions(
    std::string_view modelId) const {
  std::vector<std::string_view> result;
  for (const ManifestModelPackage& package : packages_) {
    if (package.manifest.modelId == modelId) {
      result.push_back(package.manifest.semanticModelRevision);
    }
  }
  return result;
}

const ManifestModelPackage* ModelRegistry::find(
    std::string_view modelId,
    std::string_view semanticRevision) const noexcept {
  const auto found = std::ranges::find_if(
      packages_, [&](const ManifestModelPackage& package) {
        return package.manifest.modelId == modelId &&
               package.manifest.semanticModelRevision == semanticRevision;
      });
  return found == packages_.end() ? nullptr : &*found;
}

const ManifestModelPackage& ModelRegistry::require(
    std::string_view modelId,
    std::string_view semanticRevision) const {
  const ManifestModelPackage* package = find(modelId, semanticRevision);
  if (package == nullptr) {
    throw std::out_of_range("requested model revision is not installed");
  }
  return *package;
}

const ManifestModelPackage& ModelRegistry::requireUnique(
    std::string_view modelId) const {
  const ManifestModelPackage* result = nullptr;
  for (const ManifestModelPackage& package : packages_) {
    if (package.manifest.modelId != modelId) continue;
    if (result != nullptr) {
      throw std::runtime_error(
          "multiple model revisions are installed; an explicit revision is required");
    }
    result = &package;
  }
  if (result == nullptr) {
    throw std::out_of_range("requested model is not installed");
  }
  return *result;
}

}  // namespace tagger::inference
