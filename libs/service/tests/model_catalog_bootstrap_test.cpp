#include "tagger/service/model_catalog_bootstrap.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "tagger/catalog/catalog_database.hpp"
#include "tagger/core/uuid.hpp"

namespace {
namespace fs = std::filesystem;

void require(bool condition, std::string_view message) {
  if (!condition) throw std::runtime_error(std::string(message));
}

tagger::inference::ManifestModelPackage package(
    std::string modelId, char semanticRevision, char artifactRevision,
    std::string vocabularyId = "shared-vocabulary",
    char vocabularyRevision = 'd') {
  using namespace tagger::inference;
  TagVocabulary vocabulary = TagVocabulary::parseSelectedTagsCsv(
      "tag_id,name,category,count\n42,General_A,0,10\n"
      "9001,character_a,4,5\n",
      "bootstrap-test.csv");
  ModelManifest manifest;
  manifest.schemaVersion = 1;
  manifest.modelId = std::move(modelId);
  manifest.semanticModelRevision = std::string(64, semanticRevision);
  manifest.artifactRevision = std::string(64, artifactRevision);
  manifest.vocabularyId = std::move(vocabularyId);
  manifest.vocabularyRevision = std::string(64, vocabularyRevision);
  manifest.tagCount = vocabulary.size();
  manifest.input = {TensorLayout::nhwc, 448, 448, 3};
  manifest.tensorType = "float32";
  manifest.channelOrder = "bgr";
  manifest.preprocessVersion = 1;
  manifest.orientation = "applyExif";
  manifest.alphaComposite = "white";
  manifest.fit = "containSquare";
  manifest.padding = "center";
  manifest.resize = "bicubic";
  manifest.general = {"general", 0.35F, 64, 8, "topConfidence"};
  manifest.character = {"character", 0.85F, 32, 8, "topConfidence"};
  manifest.rating = {"rating", 0.0F, 1, 1, "argmax"};
  manifest.semanticModelRelativePath = "model.onnx";
  manifest.sourceArtifactRelativePath = "artifact.onnx";
  manifest.vocabularyRelativePath = "selected_tags.csv";

  InferenceModelConfig config;
  config.modelId = manifest.modelId;
  config.preprocessVersion = manifest.preprocessVersion;
  InferenceModelIdentity identity{
      manifest.modelId, manifest.semanticModelRevision, manifest.artifactRevision,
      manifest.vocabularyRevision, manifest.preprocessVersion};
  return {manifest,
          {std::move(config), std::move(identity), std::move(vocabulary)}};
}

std::vector<tagger::catalog::TagSearchResult> allTags(
    const tagger::catalog::CatalogDatabase& database) {
  return database.searchTags("a", 100);
}

std::vector<std::string> sortedUuids(
    std::vector<tagger::catalog::TagSearchResult> tags) {
  std::vector<std::string> result;
  result.reserve(tags.size());
  for (auto& tag : tags) result.push_back(std::move(tag.uuid));
  std::ranges::sort(result);
  return result;
}

}  // namespace

int main() {
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path root = fs::temp_directory_path() /
                        ("tagger-model-bootstrap-" + std::to_string(nonce));
  try {
    fs::create_directories(root);
    {
    std::vector<tagger::inference::ManifestModelPackage> packages;
    packages.push_back(package("model-a", 'a', 'b'));
    packages.push_back(package("model-b", 'e', 'f'));

    auto first = tagger::catalog::CatalogDatabase::open(root / "first.sqlite3");
    const auto initial = tagger::service::bootstrapModelCatalog(first, packages, 1000);
    require(initial.packages == 2 && initial.imported == 2 &&
                initial.reused == 0 && initial.tagCount == 4,
            "initial bootstrap summary is incorrect");

    const auto firstTags = allTags(first);
    require(firstTags.size() == 2, "shared vocabulary tags were not reused");
    for (const auto& tag : firstTags) {
      require(tagger::core::isUuidV7(tag.uuid), "tag identity is not UUIDv7");
    }

    const auto repeated =
        tagger::service::bootstrapModelCatalog(first, packages, 2000);
    require(repeated.packages == 2 && repeated.imported == 0 &&
                repeated.reused == 2 && repeated.tagCount == 4,
            "repeated bootstrap did not safely reuse packages");

    std::ranges::reverse(packages);
    auto second = tagger::catalog::CatalogDatabase::open(root / "second.sqlite3");
    const auto reversed =
        tagger::service::bootstrapModelCatalog(second, packages, 3000);
    require(reversed.imported == 2 && reversed.reused == 0,
            "reversed bootstrap summary is incorrect");
    require(sortedUuids(firstTags) == sortedUuids(allTags(second)),
            "tag identities changed with package order or database restart");

    std::vector<tagger::inference::ManifestModelPackage> conflictingModels;
    conflictingModels.push_back(package("same-model", '1', '2', "vocabulary-one", '3'));
    conflictingModels.push_back(package("same-model", '4', '5', "vocabulary-two", '6'));
    auto third = tagger::catalog::CatalogDatabase::open(root / "third.sqlite3");
    const auto distinct =
        tagger::service::bootstrapModelCatalog(third, conflictingModels, 4000);
    require(distinct.imported == 2 && distinct.reused == 0,
            "different model identities collided");
    require(!third.searchTags("general", 10).empty(),
            "bootstrapped labels were not searchable");
    }

    fs::remove_all(root);
    std::cout << "model catalog bootstrap tests passed\n";
    return 0;
  } catch (const std::exception& error) {
    fs::remove_all(root);
    std::cerr << "model catalog bootstrap test failure: " << error.what() << '\n';
    return 1;
  }
}
