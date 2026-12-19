#include "tagger/inference/inference_runtime.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#endif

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

bool tryCreateSymlink(const fs::path& target, const fs::path& link,
                      bool directory = false) {
  try {
    if (directory) {
      fs::create_directory_symlink(target, link);
    } else {
      fs::create_symlink(target, link);
    }
    return true;
  } catch (const fs::filesystem_error& error) {
#ifdef _WIN32
    // Windows runners without Developer Mode or SeCreateSymbolicLinkPrivilege
    // cannot exercise symlink rejection. Keep the non-symlink checks runnable.
    if (error.code().value() == ERROR_PRIVILEGE_NOT_HELD ||
        error.code().default_error_condition() == std::errc::permission_denied) {
      return false;
    }
#endif
    throw;
  }
}

class FakeEngine final : public InferenceEngine {
 public:
  explicit FakeEngine(ModelInfo info) : info_(std::move(info)) {}
  const ModelInfo& modelInfo() const noexcept override { return info_; }
  BatchConfidences predict(std::span<const TensorInput> inputs) override {
    return BatchConfidences(inputs.size(), ImageConfidences(info_.outputCount));
  }

 private:
  ModelInfo info_;
};

InferenceModelConfig config(const fs::path& root) {
  return {
      "test-model",
      root / "semantic.onnx",
      root / "artifact.onnx",
      root / "tags.csv",
      1,
      InputTensorSpec{TensorLayout::nhwc, 2, 2, 3},
      {InferenceBackend::onnxCuda, InferenceBackend::onnxCpu},
  };
}

ModelInfo info() {
  return {"test-model", "test-revision", "input", "output",
          {TensorLayout::nhwc, 2, 2, 3}, 2, 4};
}

std::string manifestJson(const InferenceModelPackage& modelPackage,
                         std::string_view extra = {}) {
  return "{\n"
         "  \"schemaVersion\": 1,\n"
         "  \"id\": \"test-model\",\n"
         "  \"revision\": \"sha256:" +
         modelPackage.identity.semanticModelSha256 + "\",\n"
         "  \"artifactRevision\": \"sha256:" +
         modelPackage.identity.sourceArtifactSha256 + "\",\n"
         "  \"files\": {\"semanticModel\": \"semantic.onnx\", "
         "\"sourceArtifact\": \"artifact.onnx\", \"vocabulary\": \"tags.csv\"},\n"
         "  \"vocabulary\": {\"id\": \"test-tags\", \"revision\": \"sha256:" +
         modelPackage.identity.vocabularySha256 + "\", \"tagCount\": 2},\n"
         "  \"input\": {\"width\": 2, \"height\": 2, \"layout\": \"nhwc\", "
         "\"tensorType\": \"float32\", \"channelOrder\": \"bgr\"},\n"
         "  \"preprocess\": {\"version\": 1, \"orientation\": \"applyExif\", "
         "\"alphaComposite\": \"white\", \"fit\": \"containSquare\", "
         "\"padding\": \"center\", \"resize\": \"bicubic\", "
         "\"acceptedUploadEncodings\": [\"image/webp\", \"image/png\"]},\n"
         "  \"categories\": {\n"
         "    \"0\": {\"name\": \"general\", \"threshold\": 0.35, "
         "\"candidateLimit\": 64, \"displayLimit\": 8, \"selection\": \"topConfidence\"},\n"
         "    \"4\": {\"name\": \"character\", \"threshold\": 0.85, "
         "\"candidateLimit\": 32, \"displayLimit\": 8, \"selection\": \"topConfidence\"},\n"
         "    \"9\": {\"name\": \"rating\", \"candidateLimit\": 4, "
         "\"displayLimit\": 1, \"selection\": \"argmax\"}\n"
         "  }" + std::string(extra) + "\n}\n";
}

}  // namespace

int main() {
  const fs::path root = fs::temp_directory_path() /
                        ("tagger-inference-runtime-test-" + std::to_string(
                            std::chrono::steady_clock::now().time_since_epoch().count()));
  try {
    fs::create_directories(root);
    write(root / "semantic.onnx", "semantic model\n");
    write(root / "artifact.onnx", "runtime artifact\n");
    write(root / "tags.csv",
          "tag_id,name,category,count\n1,first,0,10\n2,second,4,5\n");

    InferenceModelPackage modelPackage = loadInferenceModelPackage(config(root));
    require(modelPackage.identity.modelId == "test-model" &&
                modelPackage.identity.semanticModelSha256.size() == 64 &&
                modelPackage.identity.sourceArtifactSha256.size() == 64 &&
                modelPackage.identity.vocabularySha256.size() == 64 &&
                modelPackage.vocabulary.size() == 2,
            "model package identity or vocabulary is incorrect");
    require(modelPackage.identity.semanticModelSha256 !=
                modelPackage.identity.sourceArtifactSha256,
            "semantic and artifact hashes were conflated");

    const fs::path modelRoot = root / "models";
    const fs::path revisionDirectory = modelRoot / "test-model" / "rev1";
    fs::create_directories(revisionDirectory);
    fs::copy_file(root / "semantic.onnx", revisionDirectory / "semantic.onnx");
    fs::copy_file(root / "artifact.onnx", revisionDirectory / "artifact.onnx");
    fs::copy_file(root / "tags.csv", revisionDirectory / "tags.csv");
    const fs::path manifestPath = revisionDirectory / "manifest.json";
    const std::string validManifest = manifestJson(modelPackage);
    write(manifestPath, validManifest);
    const std::vector<fs::path> discovered = discoverModelManifests(modelRoot);
    require(discovered == std::vector<fs::path>{manifestPath},
            "model manifest discovery is incorrect");
    ManifestModelPackage fromManifest = loadInferenceModelManifest(
        manifestPath, {InferenceBackend::onnxCpu});
    require(fromManifest.modelPackage.identity == modelPackage.identity &&
                fromManifest.manifest.tagCount == 2 &&
                fromManifest.manifest.general.displayLimit == 8 &&
                fromManifest.manifest.rating.selection == "argmax",
            "valid model manifest was not loaded correctly");

    write(manifestPath, manifestJson(modelPackage, ",\n  \"unknown\": true"));
    requireThrows<std::invalid_argument>(
        [&] {
          static_cast<void>(loadInferenceModelManifest(
              manifestPath, {InferenceBackend::onnxCpu}));
        },
        "unknown field");
    write(manifestPath, validManifest);
    std::string duplicateKey = validManifest;
    const std::size_t schemaEnd = duplicateKey.find("\n", duplicateKey.find("schemaVersion"));
    require(schemaEnd != std::string::npos, "test manifest schema line is missing");
    duplicateKey.insert(schemaEnd + 1, "  \"schemaVersion\": 1,\n");
    write(manifestPath, duplicateKey);
    requireThrows<std::invalid_argument>(
        [&] {
          static_cast<void>(loadInferenceModelManifest(
              manifestPath, {InferenceBackend::onnxCpu}));
        },
        "Duplicate key");
    write(manifestPath, validManifest);
    write(revisionDirectory / "semantic.onnx", "tampered semantic\n");
    requireThrows<std::runtime_error>(
        [&] {
          static_cast<void>(loadInferenceModelManifest(
              manifestPath, {InferenceBackend::onnxCpu}));
        },
        "content revision");
    fs::copy_file(root / "semantic.onnx", revisionDirectory / "semantic.onnx",
                  fs::copy_options::overwrite_existing);
    std::string badCount = validManifest;
    const std::size_t countPosition = badCount.find("\"tagCount\": 2");
    require(countPosition != std::string::npos, "test manifest tagCount is missing");
    badCount.replace(countPosition, std::string("\"tagCount\": 2").size(),
                     "\"tagCount\": 3");
    write(manifestPath, badCount);
    requireThrows<std::runtime_error>(
        [&] {
          static_cast<void>(loadInferenceModelManifest(
              manifestPath, {InferenceBackend::onnxCpu}));
        },
        "tagCount");
    std::string escaping = validManifest;
    const std::size_t pathPosition = escaping.find("\"semantic.onnx\"");
    require(pathPosition != std::string::npos, "test manifest path is missing");
    escaping.replace(pathPosition, std::string("\"semantic.onnx\"").size(),
                     "\"../semantic.onnx\"");
    write(manifestPath, escaping);
    requireThrows<std::invalid_argument>(
        [&] {
          static_cast<void>(loadInferenceModelManifest(
              manifestPath, {InferenceBackend::onnxCpu}));
        },
        "unsafe path component");
    write(manifestPath, validManifest);
    fs::remove(revisionDirectory / "semantic.onnx");
    const bool symlinkTestsAvailable = tryCreateSymlink(
        root / "semantic.onnx", revisionDirectory / "semantic.onnx");
    if (symlinkTestsAvailable) {
      requireThrows<std::invalid_argument>(
          [&] {
            static_cast<void>(loadInferenceModelManifest(
                manifestPath, {InferenceBackend::onnxCpu}));
          },
          "must not be a symlink");
      fs::remove(revisionDirectory / "semantic.onnx");
      fs::copy_file(root / "semantic.onnx", revisionDirectory / "semantic.onnx");
      require(tryCreateSymlink(modelRoot / "test-model",
                                modelRoot / "linked-model", true),
              "directory symlink creation changed during the test");
      require(discoverModelManifests(modelRoot) ==
                  std::vector<fs::path>{manifestPath},
              "manifest discovery followed a symlink model directory");
    } else {
      fs::copy_file(root / "semantic.onnx", revisionDirectory / "semantic.onnx");
      std::cout << "symlink rejection checks skipped: Windows privilege unavailable\n";
    }

    // Verify PixAI Tagger v0.9-style NCHW + RGB + preprocess v2 + sigmoid manifest.
    {
      const std::string& semanticHash = modelPackage.identity.semanticModelSha256;
      const std::string& vocabularyHash = modelPackage.identity.vocabularySha256;
      const fs::path pixaiDir = modelRoot / "pixai-tagger-v0.9" / semanticHash;
      fs::create_directories(pixaiDir);
      fs::copy_file(modelPackage.config.semanticModelPath, pixaiDir / "model.onnx");
      fs::copy_file(modelPackage.config.vocabularyPath, pixaiDir / "selected_tags.csv");
      const fs::path pixaiManifest = pixaiDir / "manifest.json";
      const std::string manifestText =
          "{"
          "\"schemaVersion\":1,"
          "\"id\":\"pixai-tagger-v0.9\","
          "\"revision\":\"sha256:" + semanticHash + "\","
          "\"artifactRevision\":\"sha256:" + semanticHash + "\","
          "\"files\":{\"semanticModel\":\"model.onnx\",\"sourceArtifact\":\"model.onnx\",\"vocabulary\":\"selected_tags.csv\"},"
          "\"vocabulary\":{\"id\":\"pixai-v0.9-vocab\",\"revision\":\"sha256:" + vocabularyHash + "\",\"tagCount\":2},"
          "\"input\":{\"width\":448,\"height\":448,\"layout\":\"nchw\",\"tensorType\":\"float32\",\"channelOrder\":\"rgb\"},"
          "\"preprocess\":{\"version\":2,\"orientation\":\"applyExif\",\"alphaComposite\":\"white\",\"fit\":\"stretch\",\"padding\":\"none\",\"resize\":\"bicubic\",\"rescale\":0.00392156862745098,\"mean\":[0.5,0.5,0.5],\"std\":[0.5,0.5,0.5],\"acceptedUploadEncodings\":[\"image/webp\",\"image/png\"]},"
          "\"output\":{\"activation\":\"sigmoid\"},"
          "\"categories\":{"
          "\"0\":{\"name\":\"general\",\"threshold\":0.30,\"candidateLimit\":64,\"displayLimit\":8,\"selection\":\"topConfidence\"},"
          "\"4\":{\"name\":\"character\",\"threshold\":0.85,\"candidateLimit\":32,\"displayLimit\":8,\"selection\":\"topConfidence\"},"
          "\"9\":{\"name\":\"rating\",\"candidateLimit\":4,\"displayLimit\":1,\"selection\":\"argmax\"}"
          "}"
          "}";
      write(pixaiManifest, manifestText);
      const auto pixaiLoaded =
          loadInferenceModelManifest(pixaiManifest, {InferenceBackend::onnxCpu});
      require(pixaiLoaded.manifest.input.layout == TensorLayout::nchw &&
                  pixaiLoaded.manifest.channelOrder == "rgb" &&
                  pixaiLoaded.manifest.preprocessVersion == 2 &&
                  pixaiLoaded.manifest.outputActivation == "sigmoid" &&
                  pixaiLoaded.manifest.mean.has_value() &&
                  pixaiLoaded.manifest.std.has_value(),
              "PixAI v0.9 NCHW/RGB/sigmoid manifest did not load cleanly");
      std::string invalidPadding = manifestText;
      invalidPadding.replace(invalidPadding.find("\"padding\":\"none\""),
                             std::string_view("\"padding\":\"none\"").size(),
                             "\"padding\":\"center\"");
      write(pixaiManifest, invalidPadding);
      requireThrows<std::invalid_argument>(
          [&] { static_cast<void>(loadInferenceModelManifest(pixaiManifest, {InferenceBackend::onnxCpu})); },
          "preprocessing is unsupported");
    }

    EngineRegistry registry;
    registry.registerFactory(InferenceBackend::onnxCpu, [] {
      return std::make_unique<FakeEngine>(info());
    });
    InferenceRuntime runtime = createInferenceRuntime(std::move(modelPackage), registry);
    require(runtime.backend() == InferenceBackend::onnxCpu &&
                runtime.selectedEngine.unavailableBackends.size() == 1 &&
                runtime.engine().modelInfo().outputCount == 2,
            "runtime did not preserve selected backend and fallback diagnostics");

    InferenceModelConfig invalid = config(root);
    invalid.preprocessVersion = 0;
    requireThrows<std::invalid_argument>(
        [&] { static_cast<void>(loadInferenceModelPackage(invalid)); },
        "preprocess version");
    invalid = config(root);
    invalid.backendPreference.clear();
    requireThrows<std::invalid_argument>(
        [&] { static_cast<void>(loadInferenceModelPackage(invalid)); },
        "backend preference");

    const fs::path modelLink = root / "semantic-link.onnx";
    if (symlinkTestsAvailable) {
      require(tryCreateSymlink(root / "semantic.onnx", modelLink),
              "file symlink creation changed during the test");
      invalid = config(root);
      invalid.semanticModelPath = modelLink;
      requireThrows<std::invalid_argument>(
          [&] { static_cast<void>(loadInferenceModelPackage(invalid)); },
          "non-symlink");
    }

    const auto mismatch = [&](ModelInfo badInfo, std::string_view message) {
      EngineRegistry badRegistry;
      badRegistry.registerFactory(InferenceBackend::onnxCpu,
                                  [badInfo = std::move(badInfo)] {
                                    return std::make_unique<FakeEngine>(badInfo);
                                  });
      InferenceModelConfig single = config(root);
      single.backendPreference = {InferenceBackend::onnxCpu};
      requireThrows<std::runtime_error>(
          [&] {
            static_cast<void>(createInferenceRuntime(
                loadInferenceModelPackage(std::move(single)), badRegistry));
          },
          message);
    };
    ModelInfo bad = info();
    bad.modelId = "other-model";
    mismatch(std::move(bad), "model ID");
    bad = info();
    bad.outputCount = 3;
    mismatch(std::move(bad), "output dimension");
    bad = info();
    bad.input.width = 3;
    mismatch(std::move(bad), "input tensor");

    fs::remove_all(root);
    std::cout << "inference_runtime_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::error_code ignored;
    fs::remove_all(root, ignored);
    std::cerr << "inference_runtime_test failed: " << error.what() << '\n';
    return 1;
  }
}
