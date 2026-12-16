#include "tagger/inference/model_registry.hpp"
#include "tagger/core/portable_path.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

#include "tagger/inference/tensorrt_cache.hpp"

namespace {
using namespace tagger::inference;
namespace fs = std::filesystem;

void require(bool condition, std::string_view message) {
  if (!condition) throw std::runtime_error(std::string(message));
}

template <typename Function>
void requireThrows(Function&& function, std::string_view expectedMessage) {
  try {
    function();
  } catch (const std::exception& error) {
    require(std::string_view(error.what()).find(expectedMessage) !=
                std::string_view::npos,
            "exception did not contain the expected message");
    return;
  }
  throw std::runtime_error("expected exception was not thrown");
}

void write(const fs::path& path, std::string_view contents) {
  fs::create_directories(tagger::core::pathForFilesystem(path.parent_path()));
  std::ofstream file(tagger::core::pathForFilesystem(path),
                     std::ios::binary | std::ios::trunc);
  file << contents;
  if (!file) throw std::runtime_error("test file write failed");
}

std::string manifestJson(const fs::path& directory, std::string_view semanticPath,
                         std::string_view artifactPath,
                         std::string_view vocabularyPath) {
  return "{\n"
         "\"schemaVersion\":1,\n"
         "\"id\":\"install-model\",\n"
         "\"revision\":\"sha256:" +
         sha256File(directory / semanticPath) + "\",\n"
         "\"artifactRevision\":\"sha256:" +
         sha256File(directory / artifactPath) + "\",\n"
         "\"files\":{\"semanticModel\":\"" + std::string(semanticPath) +
         "\",\"sourceArtifact\":\"" + std::string(artifactPath) +
         "\",\"vocabulary\":\"" + std::string(vocabularyPath) + "\"},\n"
         "\"vocabulary\":{\"id\":\"test-tags\",\"revision\":\"sha256:" +
         sha256File(directory / vocabularyPath) +
         "\",\"tagCount\":2},\n"
         "\"input\":{\"width\":2,\"height\":2,\"layout\":\"nhwc\",\"tensorType\":\"float32\",\"channelOrder\":\"bgr\"},\n"
         "\"preprocess\":{\"version\":1,\"orientation\":\"applyExif\",\"alphaComposite\":\"white\",\"fit\":\"containSquare\",\"padding\":\"center\",\"resize\":\"bicubic\",\"acceptedUploadEncodings\":[\"image/webp\",\"image/png\"]},\n"
         "\"categories\":{\"0\":{\"name\":\"general\",\"threshold\":0.35,\"candidateLimit\":64,\"displayLimit\":8,\"selection\":\"topConfidence\"},\"4\":{\"name\":\"character\",\"threshold\":0.85,\"candidateLimit\":32,\"displayLimit\":8,\"selection\":\"topConfidence\"},\"9\":{\"name\":\"rating\",\"candidateLimit\":4,\"displayLimit\":1,\"selection\":\"argmax\"}}\n"
         "}\n";
}

fs::path createSource(const fs::path& root, std::string_view semanticPath,
                      std::string_view artifactPath,
                      std::string_view vocabularyPath) {
  const fs::path directory = root / "install-model" / "source";
  write(directory / semanticPath, "semantic bytes");
  write(directory / artifactPath, "artifact bytes");
  write(directory / vocabularyPath,
        "tag_id,name,category,count\n1,first,0,10\n2,second,4,5\n");
  write(directory / "manifest.json",
        manifestJson(directory, semanticPath, artifactPath, vocabularyPath));
  return directory / "manifest.json";
}

fs::path createEva02Repository(const fs::path& root) {
  const fs::path directory = root / "cloned-eva02";
  write(directory / "model.onnx", "eva02 model bytes");
  write(directory / "selected_tags.csv",
        "tag_id,name,category,count\n"
        "1,general_tag,0,10\n"
        "2,character_tag,4,5\n"
        "3,general,9,4\n"
        "4,sensitive,9,3\n"
        "5,questionable,9,2\n"
        "6,explicit,9,1\n");
  write(directory / "README.md", "untrusted repository documentation");
  return directory;
}

void requireNoStaging(const fs::path& root) {
  const auto ioRoot = tagger::core::pathForDirectoryTraversal(root);
  if (!fs::exists(ioRoot)) return;
  for (const auto& entry : fs::directory_iterator(ioRoot)) {
    require(!entry.path().filename().string().starts_with(".staging-"),
            "staging directory was not cleaned up");
  }
}

#ifdef _WIN32
class ReadOnlySources {
 public:
  void add(const fs::path& path) {
    const DWORD attributes = ::GetFileAttributesW(path.c_str());
    require(attributes != INVALID_FILE_ATTRIBUTES &&
                ::SetFileAttributesW(path.c_str(),
                                     attributes | FILE_ATTRIBUTE_READONLY) != 0,
            "failed to mark Windows source fixture read-only");
    paths_.emplace_back(path, attributes);
  }

  ~ReadOnlySources() {
    for (const auto& [path, attributes] : paths_) {
      ::SetFileAttributesW(path.c_str(), attributes);
    }
  }

 private:
  std::vector<std::pair<fs::path, DWORD>> paths_;
};
#endif

}  // namespace

int main() {
  const fs::path root = fs::temp_directory_path() /
                        ("tagger-model-install-test-" + std::to_string(
                            std::chrono::steady_clock::now()
                                .time_since_epoch()
                                .count()));
  try {
    const fs::path sourceRoot = root / "sources";
    const fs::path modelRoot = fs::absolute(root / "installed");
    const fs::path sourceManifest = createSource(
        sourceRoot, "models/semantic.onnx", "artifacts/source.onnx",
        "vocabulary/tags.csv");
    const std::string revision =
        sha256File(sourceManifest.parent_path() / "models/semantic.onnx");

    InstalledModelPackage installed = installModelPackage(
        modelRoot, sourceManifest, {InferenceBackend::onnxCpu});
    require(!installed.reused, "new package was reported as reused");
    require(installed.directory == modelRoot / "install-model" / revision,
            "installed package target does not use semantic hash");
    require(fs::is_regular_file(installed.directory / "models/semantic.onnx") &&
                fs::is_regular_file(installed.directory /
                                    "artifacts/source.onnx") &&
                fs::is_regular_file(installed.directory /
                                    "vocabulary/tags.csv"),
            "nested package files were not installed");
    require(ModelRegistry::load(modelRoot, {InferenceBackend::onnxCpu})
                .require("install-model", revision)
                .manifest.semanticModelRevision == revision,
            "registry could not load installed package");
    requireNoStaging(modelRoot);

    InstalledModelPackage reused = installModelPackage(
        modelRoot, sourceManifest, {InferenceBackend::onnxCpu});
    require(reused.reused && reused.directory == installed.directory,
            "exact reinstall was not reused");

#ifdef _WIN32
    // Exercise the full package install and registry discovery through a
    // normal logical path whose UTF-16 length exceeds the legacy MAX_PATH
    // boundary. The implementation may use an extended path only at I/O
    // boundaries; returned identities must remain ordinary absolute paths.
    fs::path deepModelRoot = root / "deep-model-root";
    while (deepModelRoot.native().size() < 300) {
      deepModelRoot /= "nested-model-directory-xxxxxxxxxxxxxxxxxxxxxxxx";
    }
    const auto deepInstalled = installModelPackage(
        deepModelRoot, sourceManifest, {InferenceBackend::onnxCpu});
    require(deepInstalled.directory ==
                deepModelRoot / "install-model" / revision,
            "deep model install returned a non-logical path");
    require(deepInstalled.directory.native().find(L"\\\\?\\") ==
                std::wstring::npos,
            "deep model install leaked an extended path prefix");
    const auto deepRegistry =
        ModelRegistry::load(deepModelRoot, {InferenceBackend::onnxCpu});
    const auto& deepPackage = deepRegistry.require("install-model", revision);
    require(deepPackage.modelPackage.config.semanticModelPath ==
                deepInstalled.package.modelPackage.config.semanticModelPath,
            "registry could not rediscover deep model install");
    require(deepPackage.modelPackage.config.semanticModelPath.native().find(
                L"\\\\?\\") == std::wstring::npos,
            "registry leaked an extended model path prefix");
    requireNoStaging(deepModelRoot);
#endif

    const fs::path blockedRoot = fs::absolute(root / "blocked-install");
    write(blockedRoot / "install-model", "preserve existing file");
    requireThrows(
        [&] {
          static_cast<void>(installModelPackage(
              blockedRoot, sourceManifest, {InferenceBackend::onnxCpu}));
        },
        "directory");
    std::ifstream blockedFile(blockedRoot / "install-model");
    std::string blockedContents;
    std::getline(blockedFile, blockedContents);
    blockedFile.close();
    require(blockedContents == "preserve existing file",
            "failed model publication overwrote the obstructing file");
    requireNoStaging(blockedRoot);

#ifdef _WIN32
    {
      const fs::path readonlyManifest = createSource(
          root / "readonly-source", "semantic.onnx", "artifact.onnx", "tags.csv");
      ReadOnlySources readonlySources;
      for (const auto& name : {"manifest.json", "semantic.onnx", "artifact.onnx",
                               "tags.csv"}) {
        readonlySources.add(readonlyManifest.parent_path() / name);
      }
      const fs::path readonlyModelRoot = fs::absolute(root / "readonly-installed");
      const auto readonlyInstall = installModelPackage(
          readonlyModelRoot, readonlyManifest, {InferenceBackend::onnxCpu});
      require(!readonlyInstall.reused &&
                  fs::is_regular_file(readonlyInstall.directory / "semantic.onnx"),
              "read-only Windows model source was not installed");
      const DWORD sourceAttributes = ::GetFileAttributesW(
          (readonlyManifest.parent_path() / "semantic.onnx").c_str());
      require(sourceAttributes != INVALID_FILE_ATTRIBUTES &&
                  (sourceAttributes & FILE_ATTRIBUTE_READONLY) != 0,
              "installation changed the Windows source attributes");
      requireNoStaging(readonlyModelRoot);
    }
#endif

    write(sourceManifest.parent_path() / "models/semantic.onnx", "tampered");
    requireThrows(
        [&] {
          static_cast<void>(installModelPackage(
              modelRoot, sourceManifest, {InferenceBackend::onnxCpu}));
        },
        "revision");
    requireNoStaging(modelRoot);
    write(sourceManifest.parent_path() / "models/semantic.onnx", "semantic bytes");

    write(installed.directory / "artifacts/source.onnx", "corrupt installed");
    requireThrows(
        [&] {
          static_cast<void>(installModelPackage(
              modelRoot, sourceManifest, {InferenceBackend::onnxCpu}));
        },
        "revision");
    std::ifstream corruptedFile(installed.directory / "artifacts/source.onnx");
    std::string corruptedContents;
    std::getline(corruptedFile, corruptedContents);
    corruptedFile.close();
    require(corruptedContents == "corrupt installed",
            "conflicting model reinstallation overwrote the installed file");
    require(installed.directory / "artifacts/source.onnx" !=
                sourceManifest.parent_path() / "artifacts/source.onnx",
            "test paths unexpectedly alias");
    requireNoStaging(modelRoot);

    fs::remove_all(modelRoot);
    const fs::path sharedModelManifest = createSource(
        root / "shared-model", "model.onnx", "model.onnx", "tags.csv");
    const auto sharedInstalled = installModelPackage(
        modelRoot, sharedModelManifest, {InferenceBackend::onnxCpu});
    require(!sharedInstalled.reused &&
                sharedInstalled.package.modelPackage.config.semanticModelPath ==
                    sharedInstalled.package.modelPackage.config.sourceArtifactPath &&
                fs::is_regular_file(sharedInstalled.directory / "model.onnx"),
            "shared model/artifact package did not install as a single file");
    const auto sharedReused = installModelPackage(
        modelRoot, sharedModelManifest, {InferenceBackend::onnxCpu});
    require(sharedReused.reused &&
                sharedReused.directory == sharedInstalled.directory,
            "shared model/artifact package was not reused");

    fs::remove_all(modelRoot);
    const fs::path collisionManifest = createSource(
        root / "collision", "semantic.onnx", "artifact.onnx", "semantic.onnx");
    requireThrows(
        [&] {
          static_cast<void>(installModelPackage(
              modelRoot, collisionManifest, {InferenceBackend::onnxCpu}));
        },
        "distinct");
    require(!fs::exists(modelRoot),
            "bad source package changed destination root");

#ifndef _WIN32
    const fs::path symlinkDirectory = root / "symlink" / "install-model" / "source";
    write(symlinkDirectory / "real/semantic.onnx", "semantic bytes");
    fs::create_directory_symlink(symlinkDirectory / "real",
                                 symlinkDirectory / "linked");
    write(symlinkDirectory / "artifact.onnx", "artifact bytes");
    write(symlinkDirectory / "tags.csv",
          "tag_id,name,category,count\n1,first,0,10\n2,second,4,5\n");
    write(symlinkDirectory / "manifest.json",
          manifestJson(symlinkDirectory, "linked/semantic.onnx",
                       "artifact.onnx", "tags.csv"));
    requireThrows(
        [&] {
          static_cast<void>(installModelPackage(
              modelRoot, symlinkDirectory / "manifest.json",
              {InferenceBackend::onnxCpu}));
        },
        "symlink");
#endif

    write(root / "bad" / "manifest.json", "{ invalid json");
    requireThrows(
        [&] {
          static_cast<void>(installModelPackage(
              modelRoot, root / "bad" / "manifest.json",
              {InferenceBackend::onnxCpu}));
        },
        "JSON");
    require(!fs::exists(modelRoot),
            "invalid manifest changed destination root");

    const fs::path repository = createEva02Repository(root);
    const std::string repositoryRevision = sha256File(repository / "model.onnx");
    const auto importedRepository = installModelRepository(
        modelRoot, repository, kEva02V3RepositoryProfile,
        {InferenceBackend::onnxCpu});
    require(!importedRepository.reused &&
                importedRepository.package.manifest.modelId ==
                    kEva02V3RepositoryProfile &&
                importedRepository.package.manifest.semanticModelRevision ==
                    repositoryRevision &&
                importedRepository.package.manifest.vocabularyId ==
                    "wd-v3-selected-tags" &&
                importedRepository.package.manifest.tagCount == 6,
            "repository import produced the wrong strict identity");
    require(fs::is_regular_file(importedRepository.directory / "model.onnx") &&
                !fs::exists(importedRepository.directory /
                            "model-semantic.onnx") &&
                !fs::exists(importedRepository.directory /
                            "model-artifact.onnx") &&
                fs::is_regular_file(importedRepository.directory /
                                    "selected_tags.csv") &&
                !fs::exists(importedRepository.directory / "README.md"),
            "repository import copied the wrong files");
    const auto reusedRepository = installModelRepository(
        modelRoot, repository, kEva02V3RepositoryProfile,
        {InferenceBackend::onnxCpu});
    require(reusedRepository.reused &&
                reusedRepository.directory == importedRepository.directory,
            "repository reimport was not reused");
    requireNoStaging(modelRoot);

    // Legacy two-file installed directories (model-semantic.onnx + model-artifact.onnx)
    // must remain loadable and be cleanly reused by installModelRepository.
    const fs::path legacyRoot = root / "legacy-model-root";
    const fs::path legacyDir =
        legacyRoot / kEva02V3RepositoryProfile / repositoryRevision;
    fs::create_directories(legacyDir);
    fs::copy_file(repository / "model.onnx", legacyDir / "model-semantic.onnx");
    fs::copy_file(repository / "model.onnx", legacyDir / "model-artifact.onnx");
    fs::copy_file(repository / "selected_tags.csv",
                  legacyDir / "selected_tags.csv");
    const std::string legacyVocabHash =
        sha256File(legacyDir / "selected_tags.csv");
    write(legacyDir / "manifest.json",
          "{\"schemaVersion\":1,\"id\":\"" +
              std::string(kEva02V3RepositoryProfile) +
              "\",\"revision\":\"sha256:" + repositoryRevision +
              "\",\"artifactRevision\":\"sha256:" + repositoryRevision +
              "\",\"files\":{\"semanticModel\":\"model-semantic.onnx\","
              "\"sourceArtifact\":\"model-artifact.onnx\","
              "\"vocabulary\":\"selected_tags.csv\"},"
              "\"vocabulary\":{\"id\":\"wd-v3-selected-tags\","
              "\"revision\":\"sha256:" +
              legacyVocabHash +
              "\",\"tagCount\":6},"
              "\"input\":{\"width\":448,\"height\":448,\"layout\":\"nhwc\","
              "\"tensorType\":\"float32\",\"channelOrder\":\"bgr\"},"
              "\"preprocess\":{\"version\":1,\"orientation\":\"applyExif\","
              "\"alphaComposite\":\"white\",\"fit\":\"containSquare\","
              "\"padding\":\"center\",\"resize\":\"bicubic\","
              "\"acceptedUploadEncodings\":[\"image/webp\",\"image/png\"]},"
              "\"categories\":{\"0\":{\"name\":\"general\",\"threshold\":0.35,"
              "\"candidateLimit\":64,\"displayLimit\":8,\"selection\":\"topConfidence\"},"
              "\"4\":{\"name\":\"character\",\"threshold\":0.85,"
              "\"candidateLimit\":32,\"displayLimit\":8,\"selection\":\"topConfidence\"},"
              "\"9\":{\"name\":\"rating\",\"candidateLimit\":4,"
              "\"displayLimit\":1,\"selection\":\"argmax\"}}}\n");
    const auto legacyReused = installModelRepository(
        legacyRoot, repository, kEva02V3RepositoryProfile,
        {InferenceBackend::onnxCpu});
    require(legacyReused.reused && legacyReused.directory == legacyDir &&
                legacyReused.package.manifest.semanticModelRevision ==
                    repositoryRevision,
            "legacy two-file repository install was not reused");
    requireNoStaging(legacyRoot);

    const fs::path lfsRepository = root / "lfs-repository";
    write(lfsRepository / "model.onnx",
          "version https://git-lfs.github.com/spec/v1\n"
          "oid sha256:abc\nsize 123\n");
    fs::copy_file(repository / "selected_tags.csv",
                  lfsRepository / "selected_tags.csv");
    requireThrows(
        [&] {
          static_cast<void>(installModelRepository(
              modelRoot, lfsRepository, kEva02V3RepositoryProfile,
              {InferenceBackend::onnxCpu}));
        },
        "Git LFS pointer");
    requireThrows(
        [&] {
          static_cast<void>(installModelRepository(
              modelRoot, repository, "unknown-profile",
              {InferenceBackend::onnxCpu}));
        },
        "unsupported");

    fs::remove_all(tagger::core::pathForDirectoryTraversal(root));
    std::cout << "model_install_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::error_code ignored;
    fs::remove_all(tagger::core::pathForDirectoryTraversal(root), ignored);
    std::cerr << "model_install_test failed: " << error.what() << '\n';
    return 1;
  }
}
