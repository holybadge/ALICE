#include "tagger/inference/model_registry.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

#include "tagger/inference/tensorrt_cache.hpp"

namespace {
using namespace tagger::inference;
namespace fs = std::filesystem;

void require(bool condition, std::string_view message) {
  if (!condition) throw std::runtime_error(std::string(message));
}

template <typename Exception, typename Function>
void requireThrows(Function&& function, std::string_view expectedMessage) {
  try {
    function();
  } catch (const Exception& error) {
    require(std::string_view(error.what()).find(expectedMessage) != std::string_view::npos,
            "exception did not contain the expected message");
    return;
  }
  throw std::runtime_error("expected exception was not thrown");
}

void write(const fs::path& path, std::string_view contents) {
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  file << contents;
  if (!file) throw std::runtime_error("test file write failed");
}

std::string manifestJson(std::string_view modelId, const fs::path& directory) {
  return "{\n"
         "\"schemaVersion\":1,\n"
         "\"id\":\"" + std::string(modelId) + "\",\n"
         "\"revision\":\"sha256:" + sha256File(directory / "semantic.onnx") + "\",\n"
         "\"artifactRevision\":\"sha256:" + sha256File(directory / "artifact.onnx") + "\",\n"
         "\"files\":{\"semanticModel\":\"semantic.onnx\",\"sourceArtifact\":\"artifact.onnx\",\"vocabulary\":\"tags.csv\"},\n"
         "\"vocabulary\":{\"id\":\"test-tags\",\"revision\":\"sha256:" + sha256File(directory / "tags.csv") + "\",\"tagCount\":2},\n"
         "\"input\":{\"width\":2,\"height\":2,\"layout\":\"nhwc\",\"tensorType\":\"float32\",\"channelOrder\":\"bgr\"},\n"
         "\"preprocess\":{\"version\":1,\"orientation\":\"applyExif\",\"alphaComposite\":\"white\",\"fit\":\"containSquare\",\"padding\":\"center\",\"resize\":\"bicubic\",\"acceptedUploadEncodings\":[\"image/webp\",\"image/png\"]},\n"
         "\"categories\":{\"0\":{\"name\":\"general\",\"threshold\":0.35,\"candidateLimit\":64,\"displayLimit\":8,\"selection\":\"topConfidence\"},\"4\":{\"name\":\"character\",\"threshold\":0.85,\"candidateLimit\":32,\"displayLimit\":8,\"selection\":\"topConfidence\"},\"9\":{\"name\":\"rating\",\"candidateLimit\":4,\"displayLimit\":1,\"selection\":\"argmax\"}}\n"
         "}\n";
}

fs::path createPackage(const fs::path& root, std::string_view modelId,
                       std::string_view directoryRevision,
                       std::string_view semanticContents) {
  const fs::path directory = root / modelId / directoryRevision;
  fs::create_directories(directory);
  write(directory / "semantic.onnx", semanticContents);
  write(directory / "artifact.onnx", std::string(semanticContents) + " artifact");
  write(directory / "tags.csv",
        "tag_id,name,category,count\n1,first,0,10\n2,second,4,5\n");
  write(directory / "manifest.json", manifestJson(modelId, directory));
  return directory;
}

void testRootPolicy(const fs::path& fixtureRoot) {
  const fs::path explicitRoot = fs::absolute(fixtureRoot / "explicit/models");
  const fs::path overrideRoot = fs::absolute(fixtureRoot / "override/models");
  const fs::path xdgRoot = fs::absolute(fixtureRoot / "xdg");
  const fs::path homeRoot = fs::absolute(fixtureRoot / "home/test");
  ModelRootEnvironment environment;
  environment.explicitRoot = explicitRoot;
  environment.taggerModelRoot = overrideRoot;
  environment.xdgDataHome = xdgRoot;
  environment.homeDirectory = homeRoot;
  require(resolveModelRoot(DesktopPlatform::linux, environment) == explicitRoot,
          "explicit root did not win");
  environment.explicitRoot.reset();
  require(resolveModelRoot(DesktopPlatform::linux, environment) == overrideRoot,
          "TAGGER_MODEL_ROOT did not win");
  environment.taggerModelRoot.reset();
  require(resolveModelRoot(DesktopPlatform::linux, environment) ==
              xdgRoot / "tagger/models",
          "XDG model root is incorrect");
  environment.xdgDataHome.reset();
  require(resolveModelRoot(DesktopPlatform::linux, environment) ==
              homeRoot / ".local/share/tagger/models",
          "Linux HOME model root is incorrect");

  ModelRootEnvironment windows;
  const fs::path localAppData = fs::absolute(fixtureRoot / "windows/local");
  windows.localAppData = localAppData;
  require(resolveModelRoot(DesktopPlatform::windows, windows) ==
              localAppData / "Tagger/models",
          "Windows model root is incorrect");
  windows.explicitRoot = "relative";
  requireThrows<std::invalid_argument>(
      [&] { static_cast<void>(resolveModelRoot(DesktopPlatform::windows, windows)); },
      "absolute path");
}

}  // namespace

int main() {
  const fs::path root = fs::temp_directory_path() /
                        ("tagger-model-registry-test-" + std::to_string(
                            std::chrono::steady_clock::now().time_since_epoch().count()));
  try {
    testRootPolicy(root / "root-policy");
    fs::create_directories(root);
    const fs::path first = createPackage(root, "alpha-model", "r1", "alpha one");
    const fs::path second = createPackage(root, "alpha-model", "r2", "alpha two");
    createPackage(root, "beta-model", "r1", "beta one");
    // Simulate a process terminated after staging started.  Registry startup
    // must remove only its direct-child staging tree before discovery.
    fs::create_directories(root / ".staging-interrupted" / "alpha-model");
    write(root / ".staging-interrupted" / "alpha-model" / "partial.bin",
          "incomplete model bytes");
    fs::create_directories(root / ".staging-interrupted-second" / "beta-model");
    write(root / ".staging-interrupted-second" / "beta-model" / "partial.bin",
          "incomplete model bytes");
    write(root / ".staging-user-file", "unrelated user file");
#ifndef _WIN32
    const fs::path externalStagingTarget = root / "external-staging-target";
    fs::create_directories(externalStagingTarget);
    write(externalStagingTarget / "keep.bin", "do not remove");
    fs::create_directory_symlink(externalStagingTarget,
                                 root / ".staging-external-link");
#endif

    ModelRegistry registry = ModelRegistry::load(
        root, {InferenceBackend::onnxCuda, InferenceBackend::onnxCpu});
    require(!fs::exists(root / ".staging-interrupted"),
            "registry startup did not clean abandoned model staging");
    require(!fs::exists(root / ".staging-interrupted-second"),
            "registry startup skipped an abandoned model staging entry");
    require(fs::exists(root / ".staging-user-file"),
            "registry startup removed an unrelated staging-named file");
#ifndef _WIN32
    require(!fs::exists(root / ".staging-external-link") &&
                fs::is_regular_file(externalStagingTarget / "keep.bin"),
            "registry staging cleanup followed an external symlink");
#endif
    require(registry.packages().size() == 3, "registry package count is incorrect");
    const auto ids = registry.modelIds();
    require(ids.size() == 2 && ids[0] == "alpha-model" && ids[1] == "beta-model",
            "registry model IDs are not sorted and unique");
    const auto alphaRevisions = registry.revisions("alpha-model");
    require(alphaRevisions.size() == 2 && alphaRevisions[0] < alphaRevisions[1],
            "registry revisions are not sorted");
    const auto& exact = registry.require("alpha-model", sha256File(first / "semantic.onnx"));
    require(exact.manifest.modelId == "alpha-model", "exact registry lookup failed");
    require(registry.find("missing", std::string(64, '0')) == nullptr,
            "missing registry lookup unexpectedly succeeded");
    require(registry.requireUnique("beta-model").manifest.modelId == "beta-model",
            "unique registry lookup failed");
    requireThrows<std::runtime_error>(
        [&] { static_cast<void>(registry.requireUnique("alpha-model")); },
        "multiple model revisions");
    requireThrows<std::out_of_range>(
        [&] { static_cast<void>(registry.require("alpha-model", std::string(64, '0'))); },
        "not installed");

    const fs::path duplicate = root / "alpha-model" / "r3";
    fs::create_directories(duplicate);
    fs::copy_file(first / "semantic.onnx", duplicate / "semantic.onnx");
    fs::copy_file(first / "artifact.onnx", duplicate / "artifact.onnx");
    fs::copy_file(first / "tags.csv", duplicate / "tags.csv");
    write(duplicate / "manifest.json", manifestJson("alpha-model", duplicate));
    requireThrows<std::runtime_error>(
        [&] {
          static_cast<void>(ModelRegistry::load(root, {InferenceBackend::onnxCpu}));
        },
        "duplicate installed model");
    ModelRegistryDiagnostics duplicateDiagnostics;
    ModelRegistry duplicateIsolated = ModelRegistry::loadIsolated(
        root, {InferenceBackend::onnxCpu}, duplicateDiagnostics);
    require(duplicateIsolated.packages().size() == 2 &&
                duplicateIsolated.find(
                    "alpha-model", sha256File(first / "semantic.onnx")) == nullptr &&
                duplicateIsolated.find(
                    "alpha-model", sha256File(second / "semantic.onnx")) != nullptr &&
                duplicateDiagnostics.invalidPackageCount == 2 &&
                duplicateDiagnostics.issues.size() == 1 &&
                duplicateDiagnostics.issues[0].code == "duplicate_identity" &&
                duplicateDiagnostics.issues[0].modelId == "alpha-model",
            "isolated registry did not quarantine every duplicate identity package");
    fs::remove_all(duplicate);

    write(second / "manifest.json", "{ invalid json");
    requireThrows<std::runtime_error>(
        [&] {
          static_cast<void>(ModelRegistry::load(root, {InferenceBackend::onnxCpu}));
        },
        second.string());
    ModelRegistryDiagnostics invalidDiagnostics;
    ModelRegistry invalidIsolated = ModelRegistry::loadIsolated(
        root, {InferenceBackend::onnxCpu}, invalidDiagnostics);
    require(invalidIsolated.packages().size() == 2 &&
                invalidIsolated.find(
                    "alpha-model", sha256File(first / "semantic.onnx")) != nullptr &&
                invalidDiagnostics.invalidPackageCount == 1 &&
                invalidDiagnostics.issues.size() == 1 &&
                invalidDiagnostics.issues[0].code == "manifest_invalid" &&
                !invalidDiagnostics.issues[0].modelId &&
                !invalidDiagnostics.issues[0].revision,
            "isolated registry did not retain valid packages after a bad manifest");

    // Read-only inspection must not create a missing root or delete .staging-* dirs.
    const fs::path missingRoot = root / "does-not-exist";
    ModelRegistryDiagnostics missingDiag;
    const ModelRegistry missingReg = ModelRegistry::inspectReadOnly(
        missingRoot, {InferenceBackend::onnxCpu}, missingDiag);
    require(missingReg.packages().empty() && missingDiag.invalidPackageCount == 0 &&
                !fs::exists(missingRoot),
            "inspectReadOnly must return empty without creating missing root");

    const fs::path stagingDir = root / ".staging-keep-me";
    fs::create_directories(stagingDir);
    write(stagingDir / "marker.txt", "keep");
    ModelRegistryDiagnostics roDiag;
    const ModelRegistry roReg = ModelRegistry::inspectReadOnly(
        root, {InferenceBackend::onnxCpu}, roDiag);
    require(fs::is_directory(stagingDir) && fs::is_regular_file(stagingDir / "marker.txt") &&
                roReg.packages().size() == 2 && roDiag.invalidPackageCount == 1,
            "inspectReadOnly must not delete staging directories while reporting valid/invalid packages");

    fs::remove_all(root);
    std::cout << "model_registry_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::error_code ignored;
    fs::remove_all(root, ignored);
    std::cerr << "model_registry_test failed: " << error.what() << '\n';
    return 1;
  }
}
