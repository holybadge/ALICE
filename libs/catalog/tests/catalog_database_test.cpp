#include "tagger/catalog/catalog_database.hpp"
#include "tagger/core/portable_path.hpp"

#include <sqlite3.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace tagger::catalog;
namespace fs = std::filesystem;

// Historical byte hashes are fixtures: do not regenerate them from the code
// under test. Editing an applied migration requires a new migration version.
constexpr const char* kLfMigrationChecksums[] = {
    "18bcacab2f1a11dacd7dcdd97137703cb6f0e8c05875d66e9c1846223f50d8b8",
    "adb4743504af70199d367552e129e7c7d1f347650963849b5fc4f39bf1a50241",
    "801828e2e29084b2a24da658df9dca68123404da88f5fe1a0c3965eef4f21861",
    "015a7d456c8439aa42063cebe9934328f46c0551c0bd3bfdde08c85d548b68a1",
    "b6adfdef98b6e2ec059220475f31ae6de947b2d0f8ab53bcb540909d7ac94adb",
    "5934b273142b7073a2839f9a587643564bd3999dabfbaf59570719579adb2bb1",
    "098f3bccb2ee5d97b4e58b5ba38b43f3d5fa2604adae4b31112769bdd7004577",
    "880ad0686ae9431872b2248649d1d75171023fac03a485060f5b2af89078cad2",
    "39b4a06b92c5d1d42bcf3056e4086d7be7b4e3dd0d38a1ce093c0b58e2e30526",
    "f8fdd3f1d1d654b2f10fb8f23447d95f5e8646f5d52f036ffd29d00d1fa3516f"};
constexpr const char* kCrlfMigrationChecksums[] = {
    "c0592ab622ad0a40e8e6a0bdc3b20ec5af236f50b9e90985e6d0632f928065fb",
    "a4ee33aded7410fe4ebb140b44ac7b87be799229b736be0dd09b933479ae198d",
    "82864081f7a575c19da58a1475eb7a9100c01a3083bfb8e4fc7bfb07b7cda025",
    "5df7cd79d9fc9a476776efc633e526fecf96f2b480af08b37afcb41090915882",
    "ccd6a47cf440a8b438abc24d5b7eea1a5dafc92db4ed26f425a0db28c13600cf",
    "d14106420ed41aff61ae6071d6187a51be394e342e380fe98fe7895a76cd18de",
    "2878159c568c2c37fee62e589e8d10c37240f6e2ed4ab50064c18ab3ffb92655",
    "bd25b71c6accf673a41439c268646d018612880a70cb54c23bc0a02d9cc7e3a4",
    "f1929609e2f491d9a292a8d1ca36beee96ed9a96a4a43853c2b5481eab49d65d",
    "8028f297b36010f19d2aaf6485be2359bfed320525ef615d5e6f483a363527fc"};

constexpr std::string_view kCollectionUuid =
    "018f0000-0000-7000-8000-000000000001";
constexpr std::string_view kImageUuid =
    "018f0000-0000-7000-8000-000000000002";
constexpr std::string_view kAssetUuid =
    "018f0000-0000-7000-8000-000000000003";
constexpr std::string_view kVocabularyUuid =
    "018f0000-0000-7000-8000-000000000010";
constexpr std::string_view kModelUuid =
    "018f0000-0000-7000-8000-000000000011";

void require(bool condition, std::string_view message) {
  if (!condition) throw std::runtime_error(std::string(message));
}

template <typename Function>
void requireThrows(Function&& function, std::string_view expected) {
  try {
    function();
  } catch (const std::exception& error) {
    if (std::string_view(error.what()).find(expected) == std::string_view::npos) {
      throw std::runtime_error("expected exception containing '" +
                               std::string(expected) + "', got: " + error.what());
    }
    return;
  }
  throw std::runtime_error("expected exception was not thrown");
}

std::int64_t scalarRaw(const fs::path& path, const char* sql) {
  sqlite3* database = nullptr;
  const std::string portablePath = tagger::core::pathToPortableUtf8(path);
  if (sqlite3_open(portablePath.c_str(), &database) != SQLITE_OK) {
    throw std::runtime_error("failed to open raw test database");
  }
  sqlite3_stmt* statement = nullptr;
  if (sqlite3_prepare_v2(database, sql, -1, &statement, nullptr) != SQLITE_OK ||
      sqlite3_step(statement) != SQLITE_ROW) {
    sqlite3_finalize(statement);
    sqlite3_close(database);
    throw std::runtime_error("raw scalar query failed");
  }
  const std::int64_t result = sqlite3_column_int64(statement, 0);
  sqlite3_finalize(statement);
  sqlite3_close(database);
  return result;
}

void executeRaw(const fs::path& path, const char* sql) {
  sqlite3* database = nullptr;
  const std::string portablePath = tagger::core::pathToPortableUtf8(path);
  if (sqlite3_open(portablePath.c_str(), &database) != SQLITE_OK) {
    throw std::runtime_error("failed to open raw test database");
  }
  char* message = nullptr;
  const int result = sqlite3_exec(database, sql, nullptr, nullptr, &message);
  const std::string detail = message == nullptr ? "" : message;
  sqlite3_free(message);
  sqlite3_close(database);
  if (result != SQLITE_OK) throw std::runtime_error("raw SQL failed: " + detail);
}

tagger::inference::ManifestModelPackage testModelPackage(
    std::string vocabularyId = "wd-v3-selected-tags",
    std::string vocabularyRevision = std::string(64, 'a'),
    std::string artifactRevision = std::string(64, 'c')) {
  using namespace tagger::inference;
  TagVocabulary vocabulary = TagVocabulary::parseSelectedTagsCsv(
      "tag_id,name,category,count\n42,General_A,0,10\n9001,character_a,4,5\n",
      "catalog-test.csv");
  ModelManifest manifest;
  manifest.schemaVersion = 1;
  manifest.modelId = "wd-eva02-large-tagger-v3";
  manifest.semanticModelRevision = std::string(64, 'b');
  manifest.artifactRevision = std::move(artifactRevision);
  manifest.vocabularyId = std::move(vocabularyId);
  manifest.vocabularyRevision = std::move(vocabularyRevision);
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
  manifest.acceptedUploadEncodings = {"image/webp", "image/png"};
  manifest.general = {"general", 0.35F, 64, 8, "topConfidence"};
  manifest.character = {"character", 0.85F, 32, 8, "topConfidence"};
  manifest.rating = {"rating", 0.0F, 1, 1, "argmax"};
  manifest.semanticModelRelativePath = "model.onnx";
  manifest.sourceArtifactRelativePath = "model-fp16.onnx";
  manifest.vocabularyRelativePath = "selected_tags.csv";

  InferenceModelConfig config;
  config.modelId = manifest.modelId;
  config.preprocessVersion = manifest.preprocessVersion;
  InferenceModelIdentity modelIdentity{
      manifest.modelId, manifest.semanticModelRevision, manifest.artifactRevision,
      manifest.vocabularyRevision, manifest.preprocessVersion};
  return {manifest, {std::move(config), std::move(modelIdentity),
                     std::move(vocabulary)}};
}

ModelImportIdentity testImportIdentity() {
  return {std::string(kVocabularyUuid),
          std::string(kModelUuid),
          {"018f0000-0000-7000-8000-000000000012",
           "018f0000-0000-7000-8000-000000000013"},
          "float16",
          1300};
}

SuccessfulInferenceResult testInference(
    std::string runUuid,
    std::vector<tagger::inference::Prediction> general,
    std::vector<std::string> observationUuids,
    std::int64_t completedAt) {
  SuccessfulInferenceResult result;
  result.runUuid = std::move(runUuid);
  result.imageUuid = std::string(kImageUuid);
  result.modelUuid = std::string(kModelUuid);
  result.backend = catalogBackend(tagger::inference::InferenceBackend::onnxCuda);
  result.observationUuids = std::move(observationUuids);
  result.predictions.generalCandidates = std::move(general);
  result.startedAt = completedAt - 10;
  result.completedAt = completedAt;
  result.createdAt = completedAt - 10;
  return result;
}

fs::path testImagePath(const fs::path& root, std::string_view relativePath) {
  return fs::absolute(root / tagger::core::pathFromPortableUtf8(relativePath));
}

NewImageAsset testImage(const fs::path& root,
                        std::string imageUuid = std::string(kImageUuid),
                        std::string assetUuid = std::string(kAssetUuid)) {
  NewImageAsset image;
  image.imageUuid = std::move(imageUuid);
  image.assetUuid = std::move(assetUuid);
  image.providerAssetId = "/pictures/\xe5\x9b\xbe\xe5\xba\x93/Example.png";
  image.normalizedPath = testImagePath(
      root, "pictures/\xe5\x9b\xbe\xe5\xba\x93/Example.png");
  image.displayName = "Example.png";
  image.normalizedName = "example.png";
  image.extension = "png";
  image.mimeType = "image/png";
  image.fileSize = 1234;
  image.width = 640;
  image.height = 480;
  image.importedAt = 1000;
  // Ranked visual dominant colors replace the historical single average.
  image.primaryOklabL = 0.62;
  image.primaryOklabA = 0.01;
  image.primaryOklabB = 0.05;
  image.hue = 210.0;
  image.saturation = 0.45;
  image.lightness = 0.62;
  image.colorBucket = 7;
  image.dominantColors = {
      ColorSwatch{0, 0.55, 0.62, 0.01, 0.05, 7, 0x5a86b0},
      ColorSwatch{1, 0.30, 0.84, 0.0, 0.03, 12, 0xd8cfc4},
      ColorSwatch{2, 0.15, 0.22, 0.0, 0.0, 12, 0x3a3f46},
  };
  return image;
}

void testDesktopAvailability(const fs::path& root) {
  const fs::path path = fs::absolute(root / "availability.sqlite3");
  auto database = CatalogDatabase::open(path);
  static_cast<void>(database.addDesktopImageAsset(testImage(root)));
  executeRaw(path,
      "INSERT INTO image_assets(uuid,image_id,provider,provider_asset_id,"
      "display_name,normalized_name,availability,created_at,updated_at) "
      "SELECT '018f0000-0000-7000-8000-000000000004',id,'desktop_path',"
      "'other-desktop','Other.png','other.png','available',1000,1000 FROM images;"
      "INSERT INTO image_assets(uuid,image_id,provider,provider_asset_id,"
      "display_name,normalized_name,availability,created_at,updated_at) "
      "SELECT '018f0000-0000-7000-8000-000000000005',id,'app_private',"
      "'private-copy','Private.png','private.png','missing',1000,1000 FROM images;");

  const auto requireState = [&](std::string_view availability,
                                std::int64_t updatedAt) {
    const std::string condition = "availability='" + std::string(availability) +
        "' AND updated_at=" + std::to_string(updatedAt);
    require(scalarRaw(path, ("SELECT COUNT(*) FROM images WHERE " +
                            condition).c_str()) == 1 &&
                scalarRaw(path, ("SELECT COUNT(*) FROM image_assets WHERE "
                                "provider='desktop_path' AND " +
                                condition).c_str()) == 2,
            "availability and timestamps are not consistent across desktop assets");
    require(scalarRaw(path,
                "SELECT COUNT(*) FROM image_assets WHERE provider='app_private' "
                "AND availability='missing' AND updated_at=1000") == 1,
            "desktop availability update changed a non-desktop asset");
  };
  const auto requireNoWrite = [&](std::string_view availability,
                                  std::int64_t updatedAt) {
    sqlite3* raw = nullptr;
    const int opened = sqlite3_open(
        tagger::core::pathToPortableUtf8(path).c_str(), &raw);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> writer(raw, sqlite3_close);
    require(opened == SQLITE_OK, "failed to open competing writer");
    require(sqlite3_exec(writer.get(), "BEGIN IMMEDIATE", nullptr, nullptr,
                         nullptr) == SQLITE_OK,
            "failed to reserve the database write lock");
    // A read-only no-op can complete while another connection owns the write
    // lock. Even an empty BEGIN IMMEDIATE/COMMIT would fail this regression.
    database.updateDesktopImageAvailability(kImageUuid, availability,
                                             updatedAt + 50);
    requireState(availability, updatedAt);
    require(sqlite3_exec(writer.get(), "ROLLBACK", nullptr, nullptr, nullptr) ==
                SQLITE_OK,
            "failed to release competing writer");
  };

  requireNoWrite("available", 1000);
  std::int64_t updatedAt = 1000;
  for (const auto availability : {"missing", "permission_denied", "available"}) {
    updatedAt += 100;
    database.updateDesktopImageAvailability(kImageUuid, availability, updatedAt);
    requireState(availability, updatedAt);
    requireNoWrite(availability, updatedAt);
  }

  // An already matching image must not hide a divergent secondary asset.
  executeRaw(path,
      "UPDATE image_assets SET availability='permission_denied',updated_at=1350 "
      "WHERE uuid='018f0000-0000-7000-8000-000000000004'");
  database.updateDesktopImageAvailability(kImageUuid, "available", 1400);
  requireState("available", 1400);
  executeRaw(path, "UPDATE images SET availability='missing',updated_at=1450");
  database.updateDesktopImageAvailability(kImageUuid, "available", 1500);
  requireState("available", 1500);

  executeRaw(path,
      "CREATE TRIGGER reject_desktop_availability BEFORE UPDATE ON image_assets "
      "WHEN NEW.provider='desktop_path' BEGIN "
      "SELECT RAISE(ABORT,'availability test rejection'); END");
  requireThrows([&] {
    database.updateDesktopImageAvailability(kImageUuid, "missing", 1600);
  }, "availability test rejection");
  requireState("available", 1500);
  executeRaw(path, "DROP TRIGGER reject_desktop_availability");

  bool missingImageRejected = false;
  try {
    database.updateDesktopImageAvailability(
        "018f0000-0000-7000-8000-000000000099", "available", 1700);
  } catch (const std::out_of_range&) {
    missingImageRejected = true;
  }
  require(missingImageRejected, "missing availability image UUID was not rejected");
  requireThrows([&] {
    database.updateDesktopImageAvailability(kImageUuid, "corrupt", 1700);
  }, "availability is invalid");
  requireState("available", 1500);
}

}  // namespace

int main() {
  const fs::path root =
      fs::temp_directory_path() /
      tagger::core::pathFromPortableUtf8(
          "ALICE-\xe5\x9b\xbe\xe5\xba\x93-caf\xc3\xa9-\xf0\x9f\x93\x81-" +
          std::to_string(
              std::chrono::steady_clock::now().time_since_epoch().count()));
  try {
    fs::create_directories(root);
    testDesktopAvailability(root);
    {
      auto colorDatabase = CatalogDatabase::open(fs::absolute(root / "colors.sqlite3"));
      auto redBlue = testImage(root);
      redBlue.dominantColors = {
          {0, 0.8, 0.627955, 0.224863, 0.125846, 0, 0xff0000},
          {1, 0.2, 0.452014, -0.032457, -0.311528, 8, 0x0000ff}};
      static_cast<void>(colorDatabase.addDesktopImageAsset(redBlue));
      auto green = testImage(root,
          "018f0000-0000-7000-8000-000000000004",
          "018f0000-0000-7000-8000-000000000005");
      green.providerAssetId = "/pictures/green.png";
      green.normalizedPath = testImagePath(root, "pictures/green.png");
      green.dominantColors = {
          {0, 1.0, 0.866440, -0.233888, 0.179499, 4, 0x00ff00}};
      static_cast<void>(colorDatabase.addDesktopImageAsset(green));

      CatalogImageQuery similarColor;
      similarColor.colorSimilarity = ColorSimilarityFilter{0x0000ff, 0.01};
      const auto secondaryPage = colorDatabase.queryImages(similarColor);
      require(secondaryPage.items.size() == 1 &&
                  secondaryPage.items[0].uuid == redBlue.imageUuid,
              "color similarity did not match a secondary dominant swatch");
      similarColor.colorSimilarity = ColorSimilarityFilter{0x101010, 0.01};
      require(colorDatabase.queryImages(similarColor).items.empty(),
              "color similarity matched a distant color");
      similarColor.colorSimilarity = ColorSimilarityFilter{0x0000ff, 0.01};
      similarColor.colorBuckets = {0};
      require(colorDatabase.queryImages(similarColor).items.size() == 1,
              "bucket and similarity should match different swatches of the same image");
      similarColor.colorBuckets = {4};
      require(colorDatabase.queryImages(similarColor).items.empty(),
              "color bucket and color similarity filters did not compose with AND");
      requireThrows(
          [&] {
            similarColor.colorSimilarity = ColorSimilarityFilter{0x1000000, 0.1};
            static_cast<void>(colorDatabase.queryImages(similarColor));
          },
          "RGB");
      for (const double tolerance : {-0.1, 1.1,
                                    std::numeric_limits<double>::quiet_NaN()}) {
        requireThrows(
            [&] {
              similarColor.colorSimilarity = ColorSimilarityFilter{0, tolerance};
              static_cast<void>(colorDatabase.queryImages(similarColor));
            },
            "tolerance");
      }

      CatalogImageQuery grouped;
      const DominantColorTerm red{0, std::nullopt};
      const DominantColorTerm blue{8, std::nullopt};
      const DominantColorTerm greenTerm{4, std::nullopt};
      grouped.colors.all = {red, blue};
      require(colorDatabase.queryImages(grouped).items.size() == 1,
              "all colors should match different swatches of one image");
      grouped.colors.any = {greenTerm};
      require(colorDatabase.queryImages(grouped).items.empty(),
              "any group should compose with all group using AND");
      grouped.colors.any = {blue, greenTerm};
      require(colorDatabase.queryImages(grouped).items.size() == 1,
              "any color group should require only one match");
      grouped.colors.none = {{std::nullopt, 0x0000ff, 0.01}};
      require(colorDatabase.queryImages(grouped).items.empty(),
              "excluded custom color must veto positive matches");
      grouped.colors = {};
      grouped.colors.none = {red};
      const auto excluded = colorDatabase.queryImages(grouped);
      require(excluded.items.size() == 1 && excluded.items[0].uuid == green.imageUuid,
              "none-only color query should include nonmatching images");

      // A nearby red with a higher area fraction separates similarity from area.
      auto nearRed = testImage(root,
          "018f0000-0000-7000-8000-000000000006",
          "018f0000-0000-7000-8000-000000000007");
      nearRed.providerAssetId = "/pictures/near-red.png";
      nearRed.normalizedPath = testImagePath(root, "pictures/near-red.png");
      nearRed.dominantColors = {{0, 1.0, 0.607955, 0.224863, 0.125846, 0, 0xf40000}};
      static_cast<void>(colorDatabase.addDesktopImageAsset(nearRed));
      grouped.colors = {};
      grouped.colors.all = {{std::nullopt, 0xff0000, 0.1}};
      grouped.sortField = CatalogSortField::colorSimilarity;
      grouped.sortDirection = SortDirection::descending;
      grouped.limit = 1;
      const auto nearest = colorDatabase.queryImages(grouped);
      require(nearest.items.size() == 1 && nearest.items[0].uuid == redBlue.imageUuid &&
                  nearest.nextCursor && nearest.nextCursor->realSortValue,
              "similarity order must prefer nearer RGB over greater area");
      const auto secondNearest = colorDatabase.queryImages(grouped, nearest.nextCursor);
      require(secondNearest.items.size() == 1 && secondNearest.items[0].uuid == nearRed.imageUuid &&
                  !secondNearest.nextCursor,
              "color similarity keyset pagination skipped or repeated an image");
      grouped.sortField = CatalogSortField::colorWeight;
      require(colorDatabase.queryImages(grouped).items[0].uuid == nearRed.imageUuid,
              "color weight order must prefer greater matched area");
      grouped.sortDirection = SortDirection::ascending;
      require(colorDatabase.queryImages(grouped).items[0].uuid == redBlue.imageUuid,
              "color weight ascending order is incorrect");
      grouped.colors.any = {red}; // same swatch satisfies both terms; do not double count
      const auto coverage = colorDatabase.queryImages(grouped);
      require(coverage.nextCursor && coverage.nextCursor->realSortValue &&
                  std::abs(*coverage.nextCursor->realSortValue - 0.8) < 1e-9,
              "overlapping color terms double-counted swatch weights");
      grouped.colors = {};
      requireThrows([&] { static_cast<void>(colorDatabase.queryImages(grouped)); }, "positive");
      grouped.sortField = CatalogSortField::importedAt;
      grouped.colors.all = {{0, 0xff0000, 0.1}};
      requireThrows([&] { static_cast<void>(colorDatabase.queryImages(grouped)); }, "invalid");
      grouped.colors.all.assign(25, red);
      requireThrows([&] { static_cast<void>(colorDatabase.queryImages(grouped)); }, "24");
    }
    for (bool legacyFirst : {true, false}) {
      auto database = CatalogDatabase::open(
          root / (legacyFirst ? "legacy.sqlite3" : "shared.sqlite3"));
      auto legacy = testModelPackage();
      auto& manifest = legacy.manifest;
      manifest.artifactRevision = manifest.semanticModelRevision;
      legacy.modelPackage.identity.sourceArtifactSha256 = manifest.artifactRevision;
      manifest.semanticModelRelativePath = "model-semantic.onnx";
      manifest.sourceArtifactRelativePath = "model-artifact.onnx";
      auto shared = legacy;
      shared.manifest.semanticModelRelativePath = "model.onnx";
      shared.manifest.sourceArtifactRelativePath = "model.onnx";
      const auto identity = testImportIdentity();
      const auto initial = database.importModelPackage(legacyFirst ? legacy : shared, identity);
      auto& replacement = legacyFirst ? shared : legacy;
      const auto reused = database.importModelPackage(replacement, identity);
      require(reused.reused && reused.modelId == initial.modelId,
              "switching ONNX file layouts did not reuse the model");
      replacement.manifest.general.threshold = 0.5F;
      requireThrows(
          [&] { static_cast<void>(database.importModelPackage(replacement, identity)); },
          "model identity conflicts");
    }
    const fs::path databasePath = fs::absolute(root / "catalog.sqlite3");
    {
      CatalogDatabase database = CatalogDatabase::open(databasePath);
      require(database.schemaVersion() == 10, "schema version is incorrect");
      for (int version = 1; version <= 10; ++version) {
        const auto sql = "SELECT COUNT(*) FROM schema_migrations WHERE version=" +
            std::to_string(version) + " AND checksum='" +
            kLfMigrationChecksums[version - 1] + "'";
        require(scalarRaw(databasePath, sql.c_str()) == 1,
                "new databases must use checkout-independent LF checksums");
      }
      require(scalarRaw(databasePath,
                        "SELECT COUNT(*) FROM sqlite_master WHERE type='table' "
                        "AND name NOT LIKE 'sqlite_%' "
                        "AND name NOT LIKE 'image_search_fts_%'") == 24,
              "complete catalog schema was not migrated");
      require(database.journalMode() == "wal", "WAL mode is not enabled");
      require(database.foreignKeysEnabled(), "foreign keys are not enabled");

      NewInferenceExecution execution;
      execution.uuid = "018f0000-0000-7000-8000-000000000020";
      execution.ownerId = "catalog-loopback";
      execution.requestUuid = "018f0000-0000-7000-8000-000000000021";
      execution.requestHash = "sha256:request-a";
      execution.model = {"test-model", std::string(64, 'a'),
                         std::string(64, 'b'), std::string(64, 'c'), 1};
      execution.items = {
          {"018f0000-0000-7000-8000-000000000022",
           InferenceExecutionInputKind::catalog, "", 0, "",
           "018f0000-0000-7000-8000-000000000030", "asset-a",
           InferenceExecutionItemStatus::ready},
          {"018f0000-0000-7000-8000-000000000023",
           InferenceExecutionInputKind::catalog, "", 0, "",
           "018f0000-0000-7000-8000-000000000031", "asset-b",
           InferenceExecutionItemStatus::ready},
      };
      execution.createdAt = 800;
      execution.expiresAt = 86'400'800;
      const auto createdExecution = database.createInferenceExecution(execution, 2);
      require(!createdExecution.reused && createdExecution.items.size() == 2 &&
                  createdExecution.items[0].ordinal == 0 &&
                  createdExecution.items[0].input.inputKind ==
                      InferenceExecutionInputKind::catalog &&
                  createdExecution.items[0].input.encoding.empty() &&
                  createdExecution.items[0].input.byteLength == 0 &&
                  createdExecution.items[0].input.sha256.empty() &&
                  createdExecution.items[0].input.sourceKey ==
                      "018f0000-0000-7000-8000-000000000030" &&
                  createdExecution.items[1].ordinal == 1 &&
                  createdExecution.items[1].input.sourceKey ==
                      "018f0000-0000-7000-8000-000000000031",
              "inference execution item order was not persisted");
      const auto reusedExecution = database.createInferenceExecution(execution, 2);
      require(reusedExecution.reused && reusedExecution.id == createdExecution.id,
              "equivalent inference execution was not reused");
      const Job committedJob = database.commitCatalogInferenceExecution(
          execution.ownerId, execution.requestUuid, 900);
      require(committedJob.uuid == execution.uuid &&
                  committedJob.type == "inference" &&
                  committedJob.status == JobStatus::queued &&
                  committedJob.total == 2 && committedJob.payloadVersion == 1 &&
                  committedJob.payloadJson.find(
                      "018f0000-0000-7000-8000-000000000030") <
                      committedJob.payloadJson.find(
                          "018f0000-0000-7000-8000-000000000031") &&
                  committedJob.payloadJson.find("\"modelId\":\"test-model\"") !=
                      std::string::npos &&
                  committedJob.payloadJson.find(
                      "\"revision\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"") !=
                      std::string::npos,
              "inference execution commit payload is incorrect");
      const Job reusedCommit = database.commitCatalogInferenceExecution(
          execution.ownerId, execution.requestUuid, 901);
      require(reusedCommit.id == committedJob.id &&
                  reusedCommit.updatedAt == committedJob.updatedAt,
              "equivalent inference execution commit was not reused");
      const auto queuedExecution = database.findInferenceExecution(
          execution.ownerId, execution.requestUuid);
      require(queuedExecution &&
                  queuedExecution->status == InferenceExecutionStatus::queued &&
                  queuedExecution->updatedAt == 900,
              "committed inference execution was not queued atomically");
      const auto cancelledCommit = database.cancelCatalogInferenceExecution(
          execution.ownerId, execution.requestUuid, 902);
      require(cancelledCommit && cancelledCommit->status == JobStatus::cancelled,
              "committed inference execution was not cancelled atomically");
      NewInferenceExecution conflictingExecution = execution;
      conflictingExecution.uuid = "018f0000-0000-7000-8000-000000000024";
      conflictingExecution.requestHash = "sha256:request-b";
      requireThrows(
          [&] { static_cast<void>(database.createInferenceExecution(conflictingExecution, 2)); },
          "idempotency conflict");

      const Collection collection = database.createCollection(
          std::string(kCollectionUuid), "Test Gallery", 900);
      require(collection.id > 0 && collection.imageCount == 0,
              "collection creation failed");
      const std::string savedQueryUuid =
          "018f0000-0000-7000-8000-00000000000b";
      const SavedQuery savedQuery = database.createSavedQuery(
          savedQueryUuid, "Large images", 1, R"({"minimumWidth":1024})", 905);
      require(savedQuery.id > 0 && savedQuery.queryVersion == 1 &&
                  database.listSavedQueries().size() == 1,
              "saved query creation/list failed");
      const SavedQuery renamedSavedQuery = database.renameSavedQuery(
          savedQueryUuid, "Large landscape", 906);
      require(renamedSavedQuery.name == "Large landscape" &&
                  renamedSavedQuery.queryJson == savedQuery.queryJson &&
                  renamedSavedQuery.updatedAt == 906,
              "saved query rename lost its payload");
      database.deleteSavedQuery(savedQueryUuid);
      require(database.listSavedQueries().empty(),
              "saved query deletion failed");
      requireThrows([&] { database.deleteSavedQuery(savedQueryUuid); },
                    "not found");
      const std::int64_t imageId = database.addDesktopImageAsset(
          testImage(root), kCollectionUuid);
      require(imageId > 0 && database.imageExists(kImageUuid),
              "image and asset creation failed");
      const auto summaries = database.findImageSummaries({std::string(kImageUuid)});
      require(summaries.size() == 1 && summaries[0].uuid == kImageUuid &&
                  summaries[0].displayName == "Example.png" &&
                  summaries[0].normalizedPath == testImagePath(
                      root, "pictures/\xe5\x9b\xbe\xe5\xba\x93/Example.png") &&
                  summaries[0].width == 640 && summaries[0].height == 480,
              "ordered image summary lookup is incorrect");
      require(summaries[0].dominantColors.size() == 3 &&
                  summaries[0].dominantColors[0].rank == 0 &&
                  summaries[0].dominantColors[0].weight == 0.55 &&
                  summaries[0].dominantColors[0].rgb == 0x5a86b0 &&
                  summaries[0].dominantColors[0].colorBucket == 7 &&
                  summaries[0].dominantColors[1].rank == 1 &&
                  summaries[0].dominantColors[2].rank == 2 &&
                  summaries[0].primaryRgb == 0x5a86b0,
              "dominant color palette round trip is incorrect");
      const auto attributes = database.updateImageUserAttributes(
          kImageUuid, true, 4, "composition reference", 1210);
      require(attributes.favorite && attributes.rating == 4 &&
                  attributes.note == "composition reference",
              "image user attributes update is incorrect");
      const auto attributedSummary =
          database.findImageSummaries({std::string(kImageUuid)}).front();
      require(attributedSummary.favorite && attributedSummary.rating == 4 &&
                  attributedSummary.note == "composition reference",
              "image user attributes were not returned in summaries");
      requireThrows(
          [&] {
            static_cast<void>(database.updateImageUserAttributes(
                kImageUuid, false, 6, "", 1211));
          },
          "rating");
      requireThrows(
          [&] { static_cast<void>(database.findImageSummaries(
              {std::string(kImageUuid), std::string(kImageUuid)})); },
          "unique");
      require(database.collectionImageCount(kCollectionUuid) == 1,
              "collection membership was not created");
      const auto collections = database.listCollections();
      require(collections.size() == 1 && collections[0].imageCount == 1 &&
                  collections[0].coverImageUuid == kImageUuid,
              "collection listing count or cover is incorrect");
      const Collection explicitCover = database.setCollectionCover(
          kCollectionUuid, std::string_view(kImageUuid), 1040);
      require(explicitCover.coverImageUuid == kImageUuid &&
                  explicitCover.updatedAt == 1040,
              "explicit collection cover was not persisted");
      const Collection renamed = database.renameCollection(
          kCollectionUuid, "Renamed Gallery", 1050);
      require(renamed.name == "Renamed Gallery" && renamed.updatedAt == 1050 &&
                  renamed.imageCount == 1 &&
                  renamed.coverImageUuid == kImageUuid &&
                  database.listCollections()[0].name == "Renamed Gallery",
              "collection rename did not preserve metadata or membership");

      database.removeImageFromCollection(kCollectionUuid, kImageUuid);
      require(database.collectionImageCount(kCollectionUuid) == 0,
              "image was not removed from collection");
      require(!database.listCollections()[0].coverImageUuid,
              "empty collection retained a cover image");
      require(database.imageExists(kImageUuid),
              "removing from collection deleted the image record");
      requireThrows(
          [&] {
            static_cast<void>(database.addImagesToCollection(
                kCollectionUuid,
                {std::string(kImageUuid),
                 "018f0000-0000-7000-8000-000000000099"},
                1090));
          },
          "not found");
      require(database.collectionImageCount(kCollectionUuid) == 0,
              "failed batch collection addition changed membership");
      require(database.addImagesToCollection(
                  kCollectionUuid, {std::string(kImageUuid)}, 1095) == 1 &&
                  database.addImagesToCollection(
                      kCollectionUuid, {std::string(kImageUuid)}, 1096) == 0,
              "batch collection addition is not idempotent");
      database.addImageToCollection(kCollectionUuid, kImageUuid, 1100);
      database.addImageToCollection(kCollectionUuid, kImageUuid, 1200);
      require(database.collectionImageCount(kCollectionUuid) == 1,
              "idempotent membership insert created duplicates");
      requireThrows(
          [&] {
            static_cast<void>(database.removeImagesFromCollection(
                kCollectionUuid,
                {std::string(kImageUuid),
                 "018f0000-0000-7000-8000-000000000099"}));
          },
          "not found");
      require(database.collectionImageCount(kCollectionUuid) == 1,
              "failed batch collection removal changed membership");
      require(database.removeImagesFromCollection(
                  kCollectionUuid, {std::string(kImageUuid)}) == 1 &&
                  database.collectionImageCount(kCollectionUuid) == 0 &&
                  database.imageExists(kImageUuid),
              "batch collection removal deleted an image or missed membership");
      database.addImageToCollection(kCollectionUuid, kImageUuid, 1204);

      constexpr std::string_view deletedCollectionUuid =
          "018f0000-0000-7000-8000-000000000005";
      static_cast<void>(database.createCollection(
          std::string(deletedCollectionUuid), "Temporary", 1205));
      database.addImageToCollection(deletedCollectionUuid, kImageUuid, 1206);
      const std::string linkedSavedQueryUuid =
          "018f0000-0000-7000-8000-00000000000c";
      const std::string retainedSavedQueryUuid =
          "018f0000-0000-7000-8000-00000000000d";
      static_cast<void>(database.createSavedQuery(
          linkedSavedQueryUuid, "Temporary query", 1,
          "{\"collectionId\":\"" + std::string(deletedCollectionUuid) +
              "\",\"draft\":{}}",
          1207));
      static_cast<void>(database.createSavedQuery(
          retainedSavedQueryUuid, "All images", 1,
          R"({"collectionId":null,"draft":{}})", 1208));
      const CollectionDeletionResult deletion =
          database.deleteCollection(deletedCollectionUuid);
      require(deletion.removedImageCount == 1 &&
                  deletion.deletedSavedQueryCount == 1 &&
                  deletion.deletedImageCount == 0 &&
                  database.listCollections().size() == 1 &&
                  database.imageExists(kImageUuid) &&
                  database.listSavedQueries().size() == 1 &&
                  database.listSavedQueries()[0].uuid == retainedSavedQueryUuid,
              "collection deletion did not atomically clean linked saved queries");
      requireThrows(
          [&] {
            static_cast<void>(database.deleteCollection(deletedCollectionUuid));
          },
          "not found");



      const auto package = testModelPackage();
      const ModelImportIdentity importIdentity = testImportIdentity();
      const ImportedModel imported =
          database.importModelPackage(package, importIdentity);
      require(imported.vocabularyId > 0 && imported.modelId > 0 &&
                  imported.tagCount == 2 && !imported.reused,
              "model package import failed");
      require(scalarRaw(databasePath, "SELECT COUNT(*) FROM tag_vocabularies") == 1 &&
                  scalarRaw(databasePath, "SELECT COUNT(*) FROM tags") == 2 &&
                  scalarRaw(databasePath, "SELECT COUNT(*) FROM models") == 1,
              "model package rows are incomplete");
      require(scalarRaw(databasePath,
                        "SELECT external_tag_id FROM tags WHERE tag_index=0") == 42,
              "external tag ID was not preserved separately from tag index");
      require(scalarRaw(databasePath,
                        "SELECT source_count FROM tags WHERE tag_index=0") == 10,
              "tag source count was not preserved");
      require(scalarRaw(databasePath,
                        "SELECT COUNT(*) FROM tags WHERE tag_index=0 AND "
                        "normalized_name='general_a'") == 1,
              "tag normalized name is incorrect");
      const ImportedModel reused =
          database.importModelPackage(package, importIdentity);
      require(reused.reused && reused.vocabularyId == imported.vocabularyId &&
                  reused.modelId == imported.modelId,
              "exact model package reimport was not idempotent");
      require(scalarRaw(databasePath, "SELECT COUNT(*) FROM tags") == 2,
              "exact model package reimport duplicated tags");


      const auto exactTags = database.searchTags("  GENERAL_A\t", 10);
      require(exactTags.size() == 1 &&
                  exactTags[0].uuid == importIdentity.tagUuids[0] &&
                  exactTags[0].name == "General_A" &&
                  exactTags[0].category == 0 && exactTags[0].sourceCount == 10,
              "normalized exact tag search is incorrect");
      const auto substringTags = database.searchTags("a", 2);
      require(substringTags.size() == 2 &&
                  substringTags[0].uuid == importIdentity.tagUuids[0] &&
                  substringTags[1].uuid == importIdentity.tagUuids[1],
              "tag substring search ordering is incorrect");
      const auto byNames =
          database.findTagsByNames({"  CHARACTER_A ", "general_a", "missing_tag"});
      require(byNames.size() == 2 &&
                  byNames[0].uuid == importIdentity.tagUuids[1] &&
                  byNames[1].uuid == importIdentity.tagUuids[0],
              "tag name lookup did not preserve requested order");
      requireThrows([&] { static_cast<void>(database.findTagsByNames({})); },
                    "1 to 100");
      requireThrows(
          [&] { static_cast<void>(database.searchTags(" \t", 10)); },
          "must not be empty");
      requireThrows(
          [&] { static_cast<void>(database.searchTags("a", 0)); },
          "within [1, 100]");
      requireThrows(
          [&] { static_cast<void>(database.searchTags("a", 101)); },
          "within [1, 100]");

      const PersistedInferenceResult firstInference =
          database.persistSuccessfulInference(testInference(
              "018f0000-0000-7000-8000-000000000020",
              {{0, 0.9F}, {1, 0.8F}},
              {"018f0000-0000-7000-8000-000000000021",
               "018f0000-0000-7000-8000-000000000022"},
              1400));
      require(firstInference.runId > 0 && firstInference.observationCount == 2,
              "successful inference was not persisted");
      require(scalarRaw(databasePath,
                        "SELECT COUNT(*) FROM inference_runs WHERE backend='onnx_cuda' "
                        "AND status='succeeded'") == 1 &&
                  scalarRaw(databasePath,
                            "SELECT COUNT(*) FROM tag_observations") == 2 &&
                  scalarRaw(databasePath,
                            "SELECT COUNT(*) FROM effective_image_tags") == 2,
              "first inference persistence rows are incomplete");

      const PersistedInferenceResult secondInference =
          database.persistSuccessfulInference(testInference(
              "018f0000-0000-7000-8000-000000000023", {{1, 0.7F}},
              {"018f0000-0000-7000-8000-000000000024"}, 1500));
      require(secondInference.observationCount == 1 &&
                  scalarRaw(databasePath,
                            "SELECT COUNT(*) FROM tag_observations") == 3,
              "new inference did not preserve immutable observations");
      require(scalarRaw(databasePath,
                        "SELECT COUNT(*) FROM effective_image_tags") == 1 &&
                  scalarRaw(databasePath,
                            "SELECT inference_run_id FROM effective_image_tags") ==
                      secondInference.runId,
              "new inference did not atomically switch effective model tags");

      executeRaw(
          databasePath,
          "INSERT INTO tag_observations(uuid,image_id,tag_id,source,created_at) "
          "SELECT '018f0000-0000-7000-8000-000000000025',i.id,t.id,'imported',1501 "
          "FROM images i,tags t WHERE i.uuid="
          "'018f0000-0000-7000-8000-000000000002' AND t.tag_index=0;"
          "INSERT INTO manual_tag_decisions(image_id,tag_id,state,updated_at) "
          "SELECT i.id,t.id,'accepted',1502 FROM images i,tags t WHERE i.uuid="
          "'018f0000-0000-7000-8000-000000000002' AND t.tag_index=0;"
          "INSERT INTO manual_tag_decisions(image_id,tag_id,state,updated_at) "
          "SELECT i.id,t.id,'rejected',1502 FROM images i,tags t WHERE i.uuid="
          "'018f0000-0000-7000-8000-000000000002' AND t.tag_index=1;");
      static_cast<void>(database.persistSuccessfulInference(testInference(
          "018f0000-0000-7000-8000-000000000026",
          {{0, 0.6F}, {1, 0.95F}},
          {"018f0000-0000-7000-8000-000000000027",
           "018f0000-0000-7000-8000-000000000028"},
          1600)));
      require(scalarRaw(databasePath,
                        "SELECT COUNT(*) FROM effective_image_tags WHERE "
                        "source='manual' AND confidence IS NULL") == 1 &&
                  scalarRaw(databasePath,
                            "SELECT t.tag_index FROM effective_image_tags e "
                            "JOIN tags t ON t.id=e.tag_id") == 0,
              "manual accepted/rejected decisions did not override model/imported tags");
      require(scalarRaw(databasePath,
                        "SELECT COUNT(*) FROM tag_observations") == 6,
              "precedence rebuild discarded observation history");
      const ImageTagDetails tagDetails = database.imageTagDetails(kImageUuid);
      require(tagDetails.imageUuid == kImageUuid &&
                  tagDetails.pixelFormat == "RGB24" &&
                  tagDetails.collections.size() == 1 &&
                  tagDetails.collections[0].uuid == kCollectionUuid &&
                  tagDetails.collections[0].name == "Renamed Gallery" &&
                  tagDetails.effectiveTags.size() == 1 &&
                  tagDetails.effectiveTags[0].uuid == importIdentity.tagUuids[0] &&
                  tagDetails.effectiveTags[0].name == "General_A" &&
                  tagDetails.effectiveTags[0].category == 0 &&
                  !tagDetails.effectiveTags[0].confidence &&
                  tagDetails.effectiveTags[0].source == "manual" &&
                  tagDetails.manualDecisions.size() == 2 &&
                  tagDetails.manualDecisions[0].uuid == importIdentity.tagUuids[0] &&
                  tagDetails.manualDecisions[0].state ==
                      ManualTagDecision::accepted &&
                  tagDetails.manualDecisions[1].uuid == importIdentity.tagUuids[1] &&
                  tagDetails.manualDecisions[1].state ==
                      ManualTagDecision::rejected,
              "image tag details do not preserve metadata/effective/manual semantics");
      requireThrows(
          [&] { static_cast<void>(database.imageTagDetails("not-a-uuid")); },
          "UUIDv7");
      requireThrows(
          [&] {
            static_cast<void>(database.imageTagDetails(
                "018f0000-0000-7000-8000-000000000099"));
          },
          "images UUID was not found");

      SuccessfulInferenceResult badInference = testInference(
          "018f0000-0000-7000-8000-000000000029", {{99, 0.5F}},
          {"018f0000-0000-7000-8000-00000000002a"}, 1700);
      requireThrows(
          [&] {
            static_cast<void>(database.persistSuccessfulInference(badInference));
          },
          "tag index was not found");
      require(scalarRaw(databasePath,
                        "SELECT COUNT(*) FROM inference_runs") == 3 &&
                  scalarRaw(databasePath,
                            "SELECT COUNT(*) FROM tag_observations") == 6 &&
                  scalarRaw(databasePath,
                            "SELECT COUNT(*) FROM effective_image_tags WHERE "
                            "source='manual'") == 1,
              "failed inference persistence was not fully rolled back");

      SuccessfulInferenceResult remoteInference = testInference(
          "018f0000-0000-7000-8000-00000000002b", {}, {}, 1800);
      remoteInference.backend = CatalogInferenceBackend::remote;
      requireThrows(
          [&] {
            static_cast<void>(database.persistSuccessfulInference(remoteInference));
          },
          "remote request ID");

      const ManualTagBatchResult removedDecisions = database.applyManualTagBatch(
          {{std::string(kImageUuid)}, importIdentity.tagUuids,
           ManualTagDecision::remove, 1800});
      require(removedDecisions.imageCount == 1 && removedDecisions.tagCount == 2 &&
                  removedDecisions.pairCount == 2,
              "manual decision removal result is incorrect");
      require(scalarRaw(databasePath,
                        "SELECT COUNT(*) FROM manual_tag_decisions") == 0 &&
                  scalarRaw(databasePath,
                            "SELECT COUNT(*) FROM effective_image_tags WHERE "
                            "source='model'") == 2,
              "removing manual decisions did not restore active model tags");

      static_cast<void>(database.applyManualTagBatch(
          {{std::string(kImageUuid)}, importIdentity.tagUuids,
           ManualTagDecision::rejected, 1810}));
      require(scalarRaw(databasePath,
                        "SELECT COUNT(*) FROM effective_image_tags") == 0 &&
                  scalarRaw(databasePath,
                            "SELECT active_inference_run_id FROM images WHERE uuid="
                            "'018f0000-0000-7000-8000-000000000002'") > 0,
              "rejecting every model tag lost or exposed the active result");
      static_cast<void>(database.applyManualTagBatch(
          {{std::string(kImageUuid)}, importIdentity.tagUuids,
           ManualTagDecision::remove, 1820}));
      require(scalarRaw(databasePath,
                        "SELECT COUNT(*) FROM effective_image_tags WHERE "
                        "source='model'") == 2,
              "removing all rejections did not restore the explicit active run");
      static_cast<void>(database.applyManualTagBatch(
          {{std::string(kImageUuid)}, importIdentity.tagUuids,
           ManualTagDecision::remove, 1821}));
      require(scalarRaw(databasePath,
                        "SELECT COUNT(*) FROM effective_image_tags WHERE "
                        "source='model'") == 2,
              "removing absent manual decisions is not idempotent");

      NewImageAsset secondImage = testImage(
          root,
          "018f0000-0000-7000-8000-000000000040",
          "018f0000-0000-7000-8000-000000000041");
      secondImage.providerAssetId = "/pictures/second.png";
      secondImage.normalizedPath = testImagePath(root, "pictures/second.png");
      secondImage.displayName = "second.png";
      secondImage.normalizedName = "second.png";
      secondImage.importedAt = 1830;
      static_cast<void>(database.addDesktopImageAsset(secondImage));
      const ManualTagBatchResult batchAccepted = database.applyManualTagBatch(
          {{std::string(kImageUuid), secondImage.imageUuid},
           {importIdentity.tagUuids[0]}, ManualTagDecision::accepted, 1840});
      require(batchAccepted.imageCount == 2 && batchAccepted.tagCount == 1 &&
                  batchAccepted.pairCount == 2 &&
                  scalarRaw(databasePath,
                            "SELECT COUNT(*) FROM manual_tag_decisions WHERE "
                            "state='accepted'") == 2 &&
                  scalarRaw(databasePath,
                            "SELECT COUNT(*) FROM effective_image_tags WHERE "
                            "source='manual'") == 2,
              "multi-image manual accept did not update every image");

      static_cast<void>(database.applyManualTagBatch(
          {{secondImage.imageUuid}, {importIdentity.tagUuids[0]},
           ManualTagDecision::rejected, 1850}));
      require(scalarRaw(databasePath,
                        "SELECT COUNT(*) FROM effective_image_tags e JOIN images i "
                        "ON i.id=e.image_id WHERE i.uuid="
                        "'018f0000-0000-7000-8000-000000000040'") == 0,
              "accepted to rejected transition did not rebuild effective tags");

      const std::int64_t decisionsBeforeRollback = scalarRaw(
          databasePath, "SELECT COUNT(*) FROM manual_tag_decisions");
      requireThrows(
          [&] {
            static_cast<void>(database.applyManualTagBatch(
                {{std::string(kImageUuid),
                  "018f0000-0000-7000-8000-000000000099"},
                 {importIdentity.tagUuids[1]}, ManualTagDecision::accepted,
                 1860}));
          },
          "images UUID was not found");
      require(scalarRaw(databasePath,
                        "SELECT COUNT(*) FROM manual_tag_decisions") ==
                  decisionsBeforeRollback,
              "failed manual batch left partial decisions behind");


      NewImageAsset thirdImage = testImage(
          root,
          "018f0000-0000-7000-8000-000000000042",
          "018f0000-0000-7000-8000-000000000043");
      thirdImage.providerAssetId = "/pictures/Gamma.webp";
      thirdImage.normalizedPath = testImagePath(root, "pictures/Gamma.webp");
      thirdImage.displayName = "Gamma.webp";
      thirdImage.normalizedName = "gamma.webp";
      thirdImage.extension = "webp";
      thirdImage.mimeType = "image/webp";
      thirdImage.fileSize = 9000;
      thirdImage.width = 1920;
      thirdImage.height = 1080;
      thirdImage.importedAt = 1900;
      static_cast<void>(database.addDesktopImageAsset(thirdImage, kCollectionUuid));
      SuccessfulInferenceResult thirdInference = testInference(
          "018f0000-0000-7000-8000-000000000046", {{1, 0.55F}},
          {"018f0000-0000-7000-8000-000000000047"}, 1901);
      thirdInference.imageUuid = thirdImage.imageUuid;
      static_cast<void>(database.persistSuccessfulInference(thirdInference));
      executeRaw(
          databasePath,
          "UPDATE images SET modified_at=1700,color_bucket=7,lightness=0.7 "
          "WHERE uuid='018f0000-0000-7000-8000-000000000002';"
          "INSERT INTO image_color_swatches(image_id,rank,weight,oklab_l,"
          "oklab_a,oklab_b,color_bucket,rgb) "
          "SELECT id,3,0.4,0.7,0.0,0.0,7,0x4a6d8c FROM images "
          "WHERE uuid='018f0000-0000-7000-8000-000000000002';"
          "UPDATE images SET modified_at=1800,color_bucket=3,lightness=0.3 "
          "WHERE uuid='018f0000-0000-7000-8000-000000000040';"
          "UPDATE image_color_swatches SET color_bucket=3,rgb=0x8c6d4a,"
          "oklab_l=0.3 WHERE image_id=(SELECT id FROM images "
          "WHERE uuid='018f0000-0000-7000-8000-000000000040') AND rank=0;"
          "UPDATE images SET modified_at=1900,color_bucket=7,lightness=0.8,"
          "has_alpha=1,frame_count=2 "
          "WHERE uuid='018f0000-0000-7000-8000-000000000042';"
          "UPDATE image_color_swatches SET color_bucket=7,rgb=0x7d9cb8,"
          "oklab_l=0.8 WHERE image_id=(SELECT id FROM images "
          "WHERE uuid='018f0000-0000-7000-8000-000000000042') AND rank=0;");

      CatalogImageQuery filenameQuery;
      filenameQuery.filename =
          FilenameFilter{FilenameMatch::substring, "amp", {"png"}};
      const CatalogImagePage filenamePage = database.queryImages(filenameQuery);
      require(filenamePage.items.size() == 1 &&
                  filenamePage.items[0].uuid == kImageUuid,
              "filename substring and extension filter is incorrect");
      filenameQuery.filename =
          FilenameFilter{FilenameMatch::prefix, "gam", {"webp"}};
      require(database.queryImages(filenameQuery).items.size() == 1 &&
                  database.queryImages(filenameQuery).items[0].uuid ==
                      thirdImage.imageUuid,
              "filename prefix filter is incorrect");
      filenameQuery.filename =
          FilenameFilter{FilenameMatch::exact, "second.png", {}};
      require(database.queryImages(filenameQuery).items.size() == 1 &&
                  database.queryImages(filenameQuery).items[0].uuid ==
                      secondImage.imageUuid,
              "filename exact filter is incorrect");

      CatalogImageQuery tagsQuery;
      tagsQuery.tags.all = importIdentity.tagUuids;
      tagsQuery.tags.minimumConfidence = 0.9;
      tagsQuery.tags.sources = {"manual", "model"};
      const CatalogImagePage tagsPage = database.queryImages(tagsQuery);
      require(tagsPage.items.size() == 1 && tagsPage.items[0].uuid == kImageUuid,
              "tag AND/source/confidence query is incorrect");

      CatalogImageQuery confidenceQuery;
      confidenceQuery.limit = 1;
      confidenceQuery.sortField = CatalogSortField::tagConfidence;
      confidenceQuery.sortTagUuid = importIdentity.tagUuids[1];
      confidenceQuery.sortDirection = SortDirection::descending;
      const CatalogImagePage confidenceFirst =
          database.queryImages(confidenceQuery);
      require(confidenceFirst.items.size() == 1 &&
                  confidenceFirst.items[0].uuid == kImageUuid &&
                  confidenceFirst.items[0].tagConfidence &&
                  *confidenceFirst.items[0].tagConfidence > 0.9 &&
                  confidenceFirst.nextCursor,
              "tag confidence first page is incorrect");
      const CatalogImagePage confidenceSecond =
          database.queryImages(confidenceQuery, confidenceFirst.nextCursor);
      require(confidenceSecond.items.size() == 1 &&
                  confidenceSecond.items[0].uuid == thirdImage.imageUuid &&
                  confidenceSecond.items[0].tagConfidence &&
                  *confidenceSecond.items[0].tagConfidence > 0.5,
              "tag confidence cursor page is incorrect");
      tagsQuery.tags = {};
      tagsQuery.tags.any = {importIdentity.tagUuids[0]};
      tagsQuery.tags.none = {importIdentity.tagUuids[1]};
      require(database.queryImages(tagsQuery).items.empty(),
              "tag OR and NOT query did not compose correctly");

      CatalogImageQuery metadataQuery;
      metadataQuery.collectionUuid = std::string(kCollectionUuid);
      metadataQuery.minimumWidth = 1000;
      metadataQuery.minimumHeight = 1000;
      metadataQuery.orientation = ImageOrientation::landscape;
      metadataQuery.colorBuckets = {7};
      metadataQuery.minimumLightness = 0.75;
      metadataQuery.modifiedAfter = 1800;
      metadataQuery.hasAlpha = true;
      metadataQuery.animated = true;
      metadataQuery.availability = {"available"};
      const CatalogImagePage metadataPage = database.queryImages(metadataQuery);
      require(metadataPage.items.size() == 1 &&
                  metadataPage.items[0].uuid == thirdImage.imageUuid,
              "collection/metadata/dimension/color query is incorrect");

      CatalogImageQuery pagedQuery;
      pagedQuery.limit = 1;
      pagedQuery.sortField = CatalogSortField::importedAt;
      pagedQuery.sortDirection = SortDirection::descending;
      const CatalogImagePage firstPage = database.queryImages(pagedQuery);
      require(firstPage.items.size() == 1 && firstPage.nextCursor &&
                  firstPage.items[0].uuid == thirdImage.imageUuid,
              "first keyset page is incorrect");
      NewImageAsset laterImage = testImage(
          root,
          "018f0000-0000-7000-8000-000000000044",
          "018f0000-0000-7000-8000-000000000045");
      laterImage.providerAssetId = "/pictures/later.png";
      laterImage.normalizedPath = testImagePath(root, "pictures/later.png");
      laterImage.displayName = "later.png";
      laterImage.normalizedName = "later.png";
      laterImage.importedAt = 1750;
      static_cast<void>(database.addDesktopImageAsset(laterImage));
      const CatalogImagePage secondPage =
          database.queryImages(pagedQuery, firstPage.nextCursor);
      require(secondPage.items.size() == 1 && secondPage.nextCursor &&
                  secondPage.items[0].uuid == secondImage.imageUuid &&
                  secondPage.snapshotImportedAt == firstPage.snapshotImportedAt,
              "keyset cursor or import snapshot is incorrect");
      const CatalogImagePage freshPage = database.queryImages(pagedQuery);
      require(freshPage.items.size() == 1 &&
                  freshPage.items[0].uuid == thirdImage.imageUuid &&
                  freshPage.snapshotImageId > firstPage.snapshotImageId,
              "fresh query did not advance its insertion snapshot");

      CatalogImageQuery filenameSort;
      filenameSort.limit = 2;
      filenameSort.sortField = CatalogSortField::filename;
      filenameSort.sortDirection = SortDirection::ascending;
      const CatalogImagePage filenameSortFirst = database.queryImages(filenameSort);
      require(filenameSortFirst.items.size() == 2 &&
                  filenameSortFirst.nextCursor &&
                  filenameSortFirst.items[0].normalizedName == "example.png" &&
                  filenameSortFirst.items[1].normalizedName == "gamma.webp",
              "filename keyset first page is incorrect");
      const CatalogImagePage filenameSortSecond =
          database.queryImages(filenameSort, filenameSortFirst.nextCursor);
      require(filenameSortSecond.items.size() == 2 &&
                  filenameSortSecond.items[0].normalizedName == "later.png" &&
                  filenameSortSecond.items[1].normalizedName == "second.png",
              "filename keyset second page is incorrect");

      requireThrows(
          [&] {
            CatalogImageQuery invalid;
            invalid.limit = 0;
            static_cast<void>(database.queryImages(invalid));
          },
          "limit");

      auto vocabularyConflict =
          testModelPackage("conflicting-vocabulary", std::string(64, 'd'));
      ModelImportIdentity vocabularyConflictIdentity = importIdentity;
      vocabularyConflictIdentity.modelUuid =
          "018f0000-0000-7000-8000-000000000014";
      requireThrows(
          [&] {
            static_cast<void>(database.importModelPackage(
                vocabularyConflict, vocabularyConflictIdentity));
          },
          "vocabulary identity conflicts");

      auto modelConflict = testModelPackage(
          "wd-v3-selected-tags", std::string(64, 'a'), std::string(64, 'e'));
      requireThrows(
          [&] {
            static_cast<void>(database.importModelPackage(modelConflict,
                                                          importIdentity));
          },
          "model identity conflicts");

      auto rollbackPackage =
          testModelPackage("rollback-vocabulary", std::string(64, 'f'),
                           std::string(64, 'e'));
      ModelImportIdentity rollbackImport = importIdentity;
      rollbackImport.vocabularyUuid =
          "018f0000-0000-7000-8000-000000000015";
      rollbackImport.tagUuids = {
          "018f0000-0000-7000-8000-000000000016",
          "018f0000-0000-7000-8000-000000000017"};
      requireThrows(
          [&] {
            static_cast<void>(database.importModelPackage(rollbackPackage,
                                                          rollbackImport));
          },
          "model identity conflicts");
      require(scalarRaw(databasePath, "SELECT COUNT(*) FROM tag_vocabularies") == 1 &&
                  scalarRaw(databasePath, "SELECT COUNT(*) FROM tags") == 2,
              "failed model import did not roll back vocabulary and tags");

      const std::string rollbackImage =
          "018f0000-0000-7000-8000-000000000004";
      requireThrows(
          [&] {
            NewImageAsset rollback = testImage(
                root,
                rollbackImage,
                "018f0000-0000-7000-8000-000000000005");
            rollback.providerAssetId = "/pictures/rollback.png";
            rollback.normalizedPath =
                testImagePath(root, "pictures/rollback.png");
            rollback.displayName = "rollback.png";
            rollback.normalizedName = "rollback.png";
            static_cast<void>(database.addDesktopImageAsset(
                rollback, "018f0000-0000-7000-8000-000000000099"));
          },
          "not found");
      require(!database.imageExists(rollbackImage),
              "failed asset transaction left an image behind");

      const std::string importedCollection =
          "018f0000-0000-7000-8000-000000000006";
      static_cast<void>(database.createCollection(importedCollection,
                                                  "Imported", 1210));
      NewImageAsset importedAsset = testImage(
          root,
          "018f0000-0000-7000-8000-000000000007",
          "018f0000-0000-7000-8000-000000000008");
      importedAsset.providerAssetId = "/pictures/imported.png";
      importedAsset.normalizedPath =
          testImagePath(root, "pictures/imported.png");
      importedAsset.displayName = "Imported.PNG";
      importedAsset.normalizedName = "imported.png";
      importedAsset.modifiedAt = 1190;
      importedAsset.orientation = 6;
      importedAsset.hasAlpha = true;
      importedAsset.animated = true;
      importedAsset.importedAt = 1220;
      const DesktopImageImportResult firstImport =
          database.importDesktopImageAsset(importedAsset);
      require(firstImport.created && !firstImport.membershipAdded &&
                  firstImport.imageUuid == importedAsset.imageUuid,
              "first idempotent desktop import is incorrect");
      importedAsset.imageUuid = "018f0000-0000-7000-8000-000000000009";
      importedAsset.assetUuid = "018f0000-0000-7000-8000-00000000000a";
      const DesktopImageImportResult secondImport =
          database.importDesktopImageAsset(importedAsset, importedCollection);
      require(!secondImport.created && secondImport.membershipAdded &&
                  secondImport.imageUuid == firstImport.imageUuid &&
                  database.collectionImageCount(importedCollection) == 1,
              "repeated desktop path did not reuse image and add membership");
      const DesktopImageImportResult thirdImport =
          database.importDesktopImageAsset(importedAsset, importedCollection);
      require(!thirdImport.created && !thirdImport.membershipAdded &&
                  scalarRaw(databasePath,
                            "SELECT COUNT(*) FROM image_assets WHERE "
                            "provider_asset_id='/pictures/imported.png'") == 1 &&
                  scalarRaw(databasePath,
                            "SELECT modified_at FROM images WHERE "
                            "uuid='018f0000-0000-7000-8000-000000000007'") == 1190 &&
                  scalarRaw(databasePath,
                            "SELECT has_alpha FROM images WHERE "
                            "uuid='018f0000-0000-7000-8000-000000000007'") == 1 &&
                  scalarRaw(databasePath,
                            "SELECT frame_count FROM images WHERE "
                            "uuid='018f0000-0000-7000-8000-000000000007'") == 2,
              "repeated desktop membership or imported metadata is incorrect");

      NewImageAsset batchAsset = testImage(
          root,
          "018f0000-0000-7000-8000-000000000011",
          "018f0000-0000-7000-8000-000000000012");
      batchAsset.providerAssetId = "/pictures/batch.png";
      batchAsset.normalizedPath = testImagePath(root, "pictures/batch.png");
      batchAsset.displayName = "batch.png";
      batchAsset.normalizedName = "batch.png";
      batchAsset.importedAt = 1230;
      NewImageAsset repeatedBatchAsset = batchAsset;
      repeatedBatchAsset.imageUuid =
          "018f0000-0000-7000-8000-000000000013";
      repeatedBatchAsset.assetUuid =
          "018f0000-0000-7000-8000-000000000014";
      const auto batchImports = database.importDesktopImageAssets(
          {batchAsset, repeatedBatchAsset}, importedCollection);
      require(batchImports.size() == 2 && batchImports[0].created &&
                  batchImports[0].membershipAdded &&
                  !batchImports[1].created &&
                  !batchImports[1].membershipAdded &&
                  batchImports[1].imageUuid == batchImports[0].imageUuid &&
                  database.collectionImageCount(importedCollection) == 2,
              "batched desktop import lost idempotent membership semantics");

      NewImageAsset rollbackBatchAsset = testImage(
          root,
          "018f0000-0000-7000-8000-000000000015",
          "018f0000-0000-7000-8000-000000000016");
      rollbackBatchAsset.providerAssetId = "/pictures/batch-rollback.png";
      rollbackBatchAsset.normalizedPath =
          testImagePath(root, "pictures/batch-rollback.png");
      rollbackBatchAsset.displayName = "batch-rollback.png";
      rollbackBatchAsset.normalizedName = "batch-rollback.png";
      NewImageAsset invalidBatchAsset = rollbackBatchAsset;
      invalidBatchAsset.providerAssetId = "/pictures/batch-invalid.png";
      invalidBatchAsset.normalizedPath =
          testImagePath(root, "pictures/batch-invalid.png");
      invalidBatchAsset.imageUuid = "not-a-uuid";
      requireThrows(
          [&] {
            static_cast<void>(database.importDesktopImageAssets(
                {rollbackBatchAsset, invalidBatchAsset}));
          },
          "UUID");
      require(!database.imageExists(rollbackBatchAsset.imageUuid),
              "failed desktop import batch was not rolled back atomically");
      requireThrows(
          [&] {
            static_cast<void>(database.importDesktopImageAssets({}));
          },
          "must not be empty");
      requireThrows(
          [&] {
            static_cast<void>(database.importDesktopImageAssets(
                std::vector<NewImageAsset>(33, batchAsset)));
          },
          "must not exceed 32");

      NewImageAsset relativeAsset = importedAsset;
      relativeAsset.providerAssetId = "relative.png";
      relativeAsset.normalizedPath = "relative.png";
      requireThrows(
          [&] { static_cast<void>(database.importDesktopImageAsset(relativeAsset)); },
          "absolute");
      const CollectionDeletionResult importedDeletion =
          database.deleteCollection(importedCollection);
      require(importedDeletion.removedImageCount == 2 &&
                  importedDeletion.deletedImageCount == 2 &&
                  !database.imageExists(firstImport.imageUuid),
              "collection deletion did not remove its orphaned catalog image");

      NewInferenceExecution typedExecution;
      typedExecution.uuid = "018f0000-0000-7000-8000-000000000060";
      typedExecution.ownerId = "catalog-loopback";
      typedExecution.requestUuid = "018f0000-0000-7000-8000-000000000061";
      typedExecution.requestHash = "sha256:typed-result";
      typedExecution.model = package.modelPackage.identity;
      typedExecution.items = {
          {"018f0000-0000-7000-8000-000000000062",
           InferenceExecutionInputKind::catalog,
           "", 0, "", "018f0000-0000-7000-8000-000000000067", "frozen-source",
           InferenceExecutionItemStatus::ready},
          {"018f0000-0000-7000-8000-000000000066",
           InferenceExecutionInputKind::catalog,
           "", 0, "", std::string(kImageUuid), "frozen-source",
           InferenceExecutionItemStatus::ready}};
      typedExecution.createdAt = 1'870;
      typedExecution.expiresAt = 86'401'870;
      static_cast<void>(database.createInferenceExecution(typedExecution, 2));
      static_cast<void>(database.commitCatalogInferenceExecution(
          typedExecution.ownerId, typedExecution.requestUuid, 1'871));
      const auto claimedTyped = database.claimNextJobOfType("inference", 1'872);
      require(claimedTyped && claimedTyped->uuid == typedExecution.uuid &&
                  claimedTyped->status == JobStatus::running,
              "typed inference worker job was not claimed");
      database.beginCatalogInferenceItems(typedExecution.uuid, 0, 1, 1'873);
      require(database.recoverRunningJobs(1'874) == 1,
              "typed running job was not recovered");
      const auto recoveredTypedExecution = database.findInferenceExecutionByUuid(
          typedExecution.ownerId, typedExecution.uuid);
      const auto recoveredTypedJob = database.findJob(typedExecution.uuid);
      require(recoveredTypedExecution && recoveredTypedJob &&
                  recoveredTypedExecution->status ==
                      InferenceExecutionStatus::queued &&
                  recoveredTypedExecution->items[0].input.status ==
                      InferenceExecutionItemStatus::ready &&
                  recoveredTypedJob->status == JobStatus::queued &&
                  recoveredTypedJob->completed == 0,
              "typed execution recovery did not restore a resumable state");
      const auto reclaimedTyped = database.claimNextJobOfType("inference", 1'875);
      require(reclaimedTyped && reclaimedTyped->uuid == typedExecution.uuid,
              "recovered typed inference job was not reclaimed");
      database.beginCatalogInferenceItems(typedExecution.uuid, 0, 2, 1'876);
      requireThrows(
          [&] {
            database.persistFailedCatalogInferenceItem(
                {typedExecution.uuid, 0, "", false, 1'877});
          },
          "invalid");
      requireThrows(
          [&] {
            database.persistFailedCatalogInferenceItem(
                {typedExecution.uuid, 0, "unknown_failure", false, 1'877});
          },
          "invalid");
      requireThrows(
          [&] {
            database.persistFailedCatalogInferenceItem(
                {typedExecution.uuid, 1, "image_decode_failed", false, 1'877});
          },
          "inconsistent");
      database.persistFailedCatalogInferenceItem(
          {typedExecution.uuid, 0, "image_decode_failed", false, 1'877});
      requireThrows(
          [&] {
            database.persistFailedCatalogInferenceItem(
                {typedExecution.uuid, 0, "image_decode_failed", false, 1'878});
          },
          "inconsistent");
      SuccessfulCatalogInferenceItem typedItem;
      typedItem.executionUuid = typedExecution.uuid;
      typedItem.ordinal = 1;
      typedItem.inference = testInference(
          "018f0000-0000-7000-8000-000000000063",
          {{0, 0.91F}, {1, 0.81F}},
          {"018f0000-0000-7000-8000-000000000064",
           "018f0000-0000-7000-8000-000000000065"},
          1'879);
      typedItem.displayTagIndices = {0};
      const auto typedPersisted =
          database.persistSuccessfulCatalogInferenceItem(typedItem);
      require(typedPersisted.observationCount == 2,
              "typed inference observations were not persisted");
      database.finishCatalogInferenceExecution(typedExecution.uuid, 1'880);
      const auto typedResults = database.listInferenceExecutionResults(
          typedExecution.ownerId, typedExecution.uuid, std::nullopt, 2);
      require(typedResults.items.size() == 2 && !typedResults.nextOrdinal &&
                  typedResults.items[0].clientImageUuid ==
                      typedExecution.items[0].clientImageUuid &&
                  typedResults.items[0].status ==
                      InferenceExecutionItemStatus::failed &&
                  typedResults.items[0].errorCode == "image_decode_failed" &&
                  typedResults.items[0].retryable == false &&
                  !typedResults.items[0].backend &&
                  typedResults.items[0].tags.empty() &&
                  typedResults.items[1].clientImageUuid ==
                      typedExecution.items[1].clientImageUuid &&
                  typedResults.items[1].status ==
                      InferenceExecutionItemStatus::succeeded &&
                  typedResults.items[1].tags.size() == 2 &&
                  typedResults.items[1].tags[0].tagIndex == 0 &&
                  typedResults.items[1].tags[0].name == "General_A" &&
                  typedResults.items[1].tags[0].category == 0 &&
                  typedResults.items[1].displayTags.size() == 1 &&
                  typedResults.items[1].displayTags[0].tagIndex == 0,
              "typed inference mixed result page is incorrect");
      const auto finishedTypedJob = database.findJob(typedExecution.uuid);
      const auto finishedTypedExecution = database.findInferenceExecutionByUuid(
          typedExecution.ownerId, typedExecution.uuid);
      require(finishedTypedJob &&
                  finishedTypedJob->status == JobStatus::succeeded &&
                  finishedTypedJob->completed == 2 && finishedTypedExecution &&
                  finishedTypedExecution->status ==
                      InferenceExecutionStatus::succeeded,
              "typed inference success was not finalized atomically");
    }
    {
      CatalogDatabase reopened = CatalogDatabase::open(databasePath);
      require(reopened.collectionImageCount(kCollectionUuid) == 2,
              "database reopen lost repository data");
      const auto execution = reopened.findInferenceExecution(
          "catalog-loopback", "018f0000-0000-7000-8000-000000000021");
      require(execution && execution->items.size() == 2 &&
                  execution->items[1].input.clientImageUuid ==
                      "018f0000-0000-7000-8000-000000000023",
              "database reopen lost inference execution data");
    }
    {
      const fs::path batchPath = fs::absolute(root / "batch_ops.sqlite3");
      CatalogDatabase batchDb = CatalogDatabase::open(batchPath);
      NewImageAsset underRoot = testImage(
          root, "018f0000-0000-7000-8000-000000000091",
          "018f0000-0000-7000-8000-000000000092");
      underRoot.providerAssetId = "/batch/art/a.png";
      underRoot.normalizedPath = testImagePath(root, "batch/art/a.png");
      underRoot.displayName = "a.png";
      underRoot.normalizedName = "a.png";
      static_cast<void>(batchDb.addDesktopImageAsset(underRoot));

      NewImageAsset siblingPrefix = testImage(
          root, "018f0000-0000-7000-8000-000000000093",
          "018f0000-0000-7000-8000-000000000094");
      siblingPrefix.providerAssetId = "/batch/art2/b.png";
      siblingPrefix.normalizedPath = testImagePath(root, "batch/art2/b.png");
      siblingPrefix.displayName = "b.png";
      siblingPrefix.normalizedName = "b.png";
      static_cast<void>(batchDb.addDesktopImageAsset(siblingPrefix));

      const auto scoped = batchDb.listDesktopImageAvailabilityUnderPrefix(
          testImagePath(root, "batch/art"));
      require(scoped.size() == 1 &&
                  scoped[0].imageUuid == underRoot.imageUuid &&
                  scoped[0].availability == "available" &&
                  scoped[0].assetsMatch,
              "prefix availability scan leaked sibling directory or misread state");

      batchDb.updateDesktopImageAvailabilityBatch(
          {{underRoot.imageUuid, "missing"},
           {siblingPrefix.imageUuid, "available"}},
          2500);
      const auto updatedScoped = batchDb.listDesktopImageAvailabilityUnderPrefix(
          testImagePath(root, "batch/art"));
      require(updatedScoped.size() == 1 &&
                  updatedScoped[0].availability == "missing" &&
                  updatedScoped[0].assetsMatch,
              "batch availability update did not update target row");

      ImageGenerationMetadata metaA;
      metaA.imageUuid = underRoot.imageUuid;
      metaA.generator = "a1111";
      metaA.positivePrompt = "1girl, blue sky";
      metaA.modelName = "demo-a";
      metaA.steps = 20;
      metaA.cfgScale = 7.0;
      metaA.updatedAt = 2501;

      ImageGenerationMetadata metaB;
      metaB.imageUuid = siblingPrefix.imageUuid;
      metaB.generator = "comfyui";
      metaB.positivePrompt = "landscape, sunset";
      metaB.modelName = "demo-b";
      metaB.steps = 30;
      metaB.cfgScale = 5.5;
      metaB.updatedAt = 2502;

      batchDb.upsertImageGenerationMetadataBatch({metaA, metaB});
      const auto loadedA = batchDb.findImageGenerationMetadata(underRoot.imageUuid);
      const auto loadedB = batchDb.findImageGenerationMetadata(siblingPrefix.imageUuid);
      require(loadedA && loadedA->positivePrompt == "1girl, blue sky" &&
                  loadedA->steps == 20 && loadedB &&
                  loadedB->generator == "comfyui" &&
                  loadedB->positivePrompt == "landscape, sunset",
              "batch generation metadata upsert failed");
    }

    // Open historical all-CRLF and mixed (the reported Windows v5 case) records.
    // Existing data and the original audit trail must survive either reopen.
    for (bool mixed : {false, true}) {
      for (int version = 1; version <= 10; ++version) {
        const auto sql = "UPDATE schema_migrations SET checksum='" +
            std::string(mixed && version == 5 ? kLfMigrationChecksums[4]
                                              : kCrlfMigrationChecksums[version - 1]) +
            "' WHERE version=" + std::to_string(version);
        executeRaw(databasePath, sql.c_str());
      }
      {
        auto reopened = CatalogDatabase::open(databasePath);
        require(reopened.schemaVersion() == 10 &&
                    reopened.collectionImageCount(kCollectionUuid) == 2,
                "historical newline checksums failed or lost catalog data");

        // Phase 1 Slice 3: FTS5 trigram filename & user note search (ASCII + CJK + short fallback).
        static_cast<void>(reopened.updateImageUserAttributes(
            kImageUuid, true, 5, "青色双马尾 concert poster 2026", 999));

        CatalogImageQuery noteQuery;
        noteQuery.textQuery = "双马尾";
        const auto noteHit = reopened.queryImages(noteQuery);
        require(noteHit.items.size() == 1 && noteHit.items[0].uuid == kImageUuid,
                "FTS5 trigram textQuery failed to match CJK user note");

        CatalogImageQuery asciiNoteQuery;
        asciiNoteQuery.textQuery = "CONCERT";
        const auto asciiHit = reopened.queryImages(asciiNoteQuery);
        require(asciiHit.items.size() == 1 && asciiHit.items[0].uuid == kImageUuid,
                "FTS5 trigram textQuery failed to match case-insensitive ASCII note");

        CatalogImageQuery shortFallbackQuery;
        shortFallbackQuery.textQuery = "青色";
        const auto shortHit = reopened.queryImages(shortFallbackQuery);
        require(shortHit.items.size() == 1 && shortHit.items[0].uuid == kImageUuid,
                "short (<3 codepoints) textQuery fallback failed");
      }
      require(scalarRaw(databasePath,
          "SELECT COUNT(*) FROM schema_migrations WHERE version=1 AND checksum='"
          "c0592ab622ad0a40e8e6a0bdc3b20ec5af236f50b9e90985e6d0632f928065fb'") == 1,
          "opening legacy checksums must not rewrite migration history");
    }
    // A real changed checksum is still rejected, including v5 and a hash that
    // is valid for a different migration version.
    for (const char* checksum : {"tampered", kLfMigrationChecksums[0]}) {
      const auto sql = "UPDATE schema_migrations SET checksum='" +
          std::string(checksum) + "' WHERE version=5";
      executeRaw(databasePath, sql.c_str());
      requireThrows([&] { static_cast<void>(CatalogDatabase::open(databasePath)); },
                    "checksum does not match (version 5");
    }
    executeRaw(databasePath,
        "UPDATE schema_migrations SET checksum='"
        "b6adfdef98b6e2ec059220475f31ae6de947b2d0f8ab53bcb540909d7ac94adb' WHERE version=5");

    const fs::path futurePath = fs::absolute(root / "future.sqlite3");
    { CatalogDatabase future = CatalogDatabase::open(futurePath); }
    executeRaw(futurePath,
               "UPDATE schema_migrations SET version=11 WHERE version=10");
    requireThrows([&] { static_cast<void>(CatalogDatabase::open(futurePath)); },
                  "newer");

    executeRaw(databasePath,
               "UPDATE schema_migrations SET checksum='tampered' WHERE version=1");
    requireThrows([&] { static_cast<void>(CatalogDatabase::open(databasePath)); },
                  "checksum");


    requireThrows(
        [&] { static_cast<void>(CatalogDatabase::open("relative.sqlite3")); },
        "absolute");

    // Read-only inspection contract: never creates files/dirs, never migrates,
    // rejects traversal/ancestor symlinks, fails closed on active/stale WAL by
    // default, supports explicit live-WAL opt-in when both -wal and -shm exist,
    // validates required schema tables, and catches embedding dimension mismatches.
    {
      const auto invalidInsp = CatalogDatabase::inspectReadOnly("relative.sqlite3");
      require(invalidInsp.status == CatalogInspectionStatus::invalidPath,
              "inspectReadOnly must reject relative path");

      const fs::path missingDb = fs::absolute(root / "never-created" / "catalog.sqlite3");
      const auto missingInsp = CatalogDatabase::inspectReadOnly(missingDb);
      require(missingInsp.status == CatalogInspectionStatus::missing &&
                  !missingInsp.exists && !fs::exists(missingDb.parent_path()),
              "inspectReadOnly must report missing without creating directories or files");

      const fs::path uninitDb = fs::absolute(root / "uninit.sqlite3");
      executeRaw(uninitDb, "CREATE TABLE dummy(id INTEGER PRIMARY KEY);");
      const auto uninitInsp = CatalogDatabase::inspectReadOnly(uninitDb);
      require(uninitInsp.status == CatalogInspectionStatus::uninitialized,
              "inspectReadOnly must report uninitialized SQLite file");

      const fs::path roDir = fs::absolute(root / "inspect-ro");
      const fs::path roDb = roDir / "catalog.sqlite3";
      const fs::path roWal = fs::path(roDb.native() + fs::path("-wal").native());
      const fs::path roShm = fs::path(roDb.native() + fs::path("-shm").native());
      {
        CatalogDatabase populated = CatalogDatabase::open(roDb);
        const auto collUuid = "018f0000-0000-7000-8000-000000000701";
        static_cast<void>(populated.createCollection(collUuid, "Inspectable", 100));
        NewImageAsset img = testImage(
            root,
            "018f0000-0000-7000-8000-000000000702",
            "018f0000-0000-7000-8000-000000000703");
        static_cast<void>(populated.addDesktopImageAsset(img, collUuid));
        ImageEmbeddingInput embInput;
        embInput.imageUuid = img.imageUuid;
        embInput.modelId = "siglip2-test";
        embInput.modelRevision = "v1";
        embInput.quantization = tagger::inference::EmbeddingQuantization::fp16;
        embInput.dimension = 4;
        embInput.vectorBlob = std::vector<std::uint8_t>(8, 0x3c);
        embInput.scale = 1.0F;
        embInput.l2Norm = 1.0F;
        embInput.updatedAt = 120;
        static_cast<void>(populated.upsertImageEmbeddings({std::move(embInput)}));

        // While the writer handle is open (WAL/SHM active), default strict
        // inspection must fail closed with walUnreadable without touching sidecars.
        const auto strictLiveInsp = CatalogDatabase::inspectReadOnly(roDb);
        require(strictLiveInsp.status == CatalogInspectionStatus::walUnreadable &&
                    strictLiveInsp.walExists && strictLiveInsp.shmExists &&
                    strictLiveInsp.readMode.empty(),
                "default inspectReadOnly must fail closed on active WAL/SHM");

        // Explicit allowLiveWal=true may inspect live WAL when both -wal and
        // -shm exist, without checkpointing or removing sidecars on close.
        CatalogInspectionOptions liveOpts;
        liveOpts.allowLiveWal = true;
        const auto liveInsp = CatalogDatabase::inspectReadOnly(roDb, liveOpts);
        require(liveInsp.status == CatalogInspectionStatus::ok &&
                    liveInsp.readMode == "live_wal_readonly" &&
                    !liveInsp.strictlyImmutable &&
                    liveInsp.schemaVersion == CatalogDatabase::kCurrentSchemaVersion &&
                    liveInsp.imageCount == 1 && liveInsp.availableImageCount == 1 &&
                    liveInsp.collectionCount == 1 &&
                    liveInsp.embeddingModels.size() == 1 &&
                    liveInsp.embeddingModels[0].modelId == "siglip2-test" &&
                    liveInsp.embeddingModels[0].imageCount == 1 &&
                    !liveInsp.embeddingModels[0].hasDimensionMismatch &&
                    fs::exists(roWal) && fs::exists(roShm),
                "inspectReadOnly(allowLiveWal) failed on live WAL catalog");
      }
      // After cleanly closing, no active WAL/SHM remains; immutable mode must
      // create zero sidecars and succeed even when the directory is read-only.
      require(!fs::exists(roWal) && !fs::exists(roShm),
              "cleanly closed catalog unexpectedly retained WAL/SHM sidecars");
#ifndef _WIN32
      fs::permissions(roDir, fs::perms::owner_read | fs::perms::owner_exec,
                      fs::perm_options::replace);
      fs::permissions(roDb, fs::perms::owner_read, fs::perm_options::replace);
#endif
      const auto immutableInsp = CatalogDatabase::inspectReadOnly(roDb);
#ifndef _WIN32
      fs::permissions(roDir, fs::perms::owner_all, fs::perm_options::replace);
      fs::permissions(roDb, fs::perms::owner_read | fs::perms::owner_write,
                      fs::perm_options::replace);
#endif
      require(immutableInsp.status == CatalogInspectionStatus::ok &&
                  immutableInsp.readMode == "immutable" &&
                  immutableInsp.strictlyImmutable &&
                  immutableInsp.imageCount == 1 &&
                  !fs::exists(roWal) && !fs::exists(roShm),
              "inspectReadOnly immutable mode failed or created sidecar files");

      // Stale WAL (nonempty -wal without -shm): BOTH default and allowLiveWal
      // must fail closed and NEVER create -shm.
      const fs::path staleDir = fs::absolute(root / "stale-wal");
      fs::create_directories(staleDir);
      const fs::path staleDb = staleDir / "catalog.sqlite3";
      fs::copy_file(roDb, staleDb);
      const fs::path staleWal =
          fs::path(staleDb.native() + fs::path("-wal").native());
      const fs::path staleShm =
          fs::path(staleDb.native() + fs::path("-shm").native());
      {
        std::ofstream walOut(tagger::core::pathForFilesystem(staleWal),
                             std::ios::binary);
        walOut << std::string(64, '\0');
      }
      const auto staleDefault = CatalogDatabase::inspectReadOnly(staleDb);
      CatalogInspectionOptions liveOpts;
      liveOpts.allowLiveWal = true;
      const auto staleOptIn = CatalogDatabase::inspectReadOnly(staleDb, liveOpts);
      require(staleDefault.status == CatalogInspectionStatus::walUnreadable &&
                  staleOptIn.status == CatalogInspectionStatus::walUnreadable &&
                  !fs::exists(staleShm),
              "inspectReadOnly must fail closed on stale WAL without creating -shm");

      // Traversal ('..' / '.') and ancestor symlinks must be rejected without
      // redirecting to an unintended sibling catalog.
      const fs::path pathTrapA = fs::absolute(root / "path-trap-a");
      const fs::path pathTrapB = fs::absolute(root / "path-trap-b" / "nested");
      fs::create_directories(pathTrapA);
      fs::create_directories(pathTrapB);
      fs::copy_file(roDb, pathTrapA / "catalog.sqlite3");
      fs::copy_file(roDb, pathTrapB / "catalog.sqlite3");
      const auto dotDotInsp = CatalogDatabase::inspectReadOnly(
          pathTrapA / "sub" / ".." / "catalog.sqlite3");
      require(dotDotInsp.status == CatalogInspectionStatus::invalidPath,
              "inspectReadOnly must reject '..' traversal components");
#ifndef _WIN32
      const fs::path ancLink = pathTrapA / "link-to-b";
      fs::create_directory_symlink(pathTrapB.parent_path(), ancLink);
      const auto ancSymlinkInsp = CatalogDatabase::inspectReadOnly(
          ancLink / "nested" / "catalog.sqlite3");
      require(ancSymlinkInsp.status == CatalogInspectionStatus::unsafeSymlink &&
                  ancSymlinkInsp.ancestorIsSymlink,
              "inspectReadOnly must reject symlinked ancestor directories");
      const auto parentSymlinkInsp = CatalogDatabase::inspectReadOnly(
          ancLink / "catalog.sqlite3");
      require(parentSymlinkInsp.status == CatalogInspectionStatus::unsafeSymlink &&
                  parentSymlinkInsp.parentIsSymlink &&
                  parentSymlinkInsp.ancestorIsSymlink,
              "inspectReadOnly must reject symlinked parent directory");
#endif

      // Older genuine schema (v9 with all v1..v9 tables) must report
      // needsMigration without modifying the database.
      const fs::path legacyDb = fs::absolute(root / "legacy-v9.sqlite3");
      fs::copy_file(roDb, legacyDb);
      executeRaw(legacyDb,
                 "DROP TABLE image_generation_metadata;"
                 "DELETE FROM schema_migrations WHERE version = 10;");
      const auto legacyInsp = CatalogDatabase::inspectReadOnly(legacyDb);
      require(legacyInsp.status == CatalogInspectionStatus::needsMigration &&
                  legacyInsp.schemaVersion == 9 &&
                  legacyInsp.expectedSchemaVersion == CatalogDatabase::kCurrentSchemaVersion &&
                  scalarRaw(legacyDb, "SELECT MAX(version) FROM schema_migrations") == 9,
              "inspectReadOnly must detect needsMigration without migrating");

      // v10 migration rows with a missing required table must report invalidSchema.
      const fs::path missingTableDb = fs::absolute(root / "missing-table-v10.sqlite3");
      fs::copy_file(roDb, missingTableDb);
      executeRaw(missingTableDb, "PRAGMA foreign_keys=OFF; DROP TABLE images;");
      const auto missingTableInsp = CatalogDatabase::inspectReadOnly(missingTableDb);
      require(missingTableInsp.status == CatalogInspectionStatus::invalidSchema,
              "inspectReadOnly must reject v10 catalog missing required tables");

      // Renamed schema_migrations.name column must fail as invalidSchema so
      // doctor never approves a catalog that CatalogDatabase::open cannot open.
      const fs::path badMigColDb = fs::absolute(root / "bad-mig-col.sqlite3");
      fs::copy_file(roDb, badMigColDb);
      executeRaw(badMigColDb,
                 "ALTER TABLE schema_migrations RENAME COLUMN name TO old_name;");
      const auto badMigColInsp = CatalogDatabase::inspectReadOnly(badMigColDb);
      require(badMigColInsp.status == CatalogInspectionStatus::invalidSchema,
              "inspectReadOnly must classify renamed schema_migrations.name as invalidSchema");

      // Missing/renamed queried column (images.availability) must still classify
      // as invalidSchema even though ReadOnlyTransaction unwinds on error.
      const fs::path badImgColDb = fs::absolute(root / "bad-img-col.sqlite3");
      fs::copy_file(roDb, badImgColDb);
      executeRaw(badImgColDb,
                 "ALTER TABLE images RENAME COLUMN availability TO old_availability;");
      const auto badImgColInsp = CatalogDatabase::inspectReadOnly(badImgColDb);
      require(badImgColInsp.status == CatalogInspectionStatus::invalidSchema,
              "inspectReadOnly must classify missing images.availability as invalidSchema");

      // Zero-byte -wal without -shm must also fail closed in both default and
      // allowLiveWal modes without creating -shm (no undocumented exception).
      const fs::path zeroWalDir = fs::absolute(root / "zero-wal");
      fs::create_directories(zeroWalDir);
      const fs::path zeroWalDb = zeroWalDir / "catalog.sqlite3";
      fs::copy_file(roDb, zeroWalDb);
      const fs::path zeroWalFile =
          fs::path(zeroWalDb.native() + fs::path("-wal").native());
      const fs::path zeroShmFile =
          fs::path(zeroWalDb.native() + fs::path("-shm").native());
      {
        std::ofstream walOut(tagger::core::pathForFilesystem(zeroWalFile),
                             std::ios::binary);
      }
      const auto zeroWalDefault = CatalogDatabase::inspectReadOnly(zeroWalDb);
      const auto zeroWalOptIn = CatalogDatabase::inspectReadOnly(zeroWalDb, liveOpts);
      require(zeroWalDefault.status == CatalogInspectionStatus::walUnreadable &&
                  zeroWalOptIn.status == CatalogInspectionStatus::walUnreadable &&
                  !fs::exists(zeroShmFile),
              "inspectReadOnly must fail closed on zero-byte -wal without -shm");

      // Active or hot rollback journal (-journal in journal_mode=DELETE) must
      // fail closed with journalUnreadable without modifying DB or journal.
      const fs::path rollbackDir = fs::absolute(root / "hot-journal");
      fs::create_directories(rollbackDir);
      const fs::path rollbackDb = rollbackDir / "catalog.sqlite3";
      fs::copy_file(roDb, rollbackDb);
      executeRaw(rollbackDb, "PRAGMA journal_mode=DELETE;");
      const fs::path journalFile =
          fs::path(rollbackDb.native() + fs::path("-journal").native());
      {
        sqlite3* holder = nullptr;
        const std::string utf8 = tagger::core::pathToNativeUtf8(
            tagger::core::pathForFilesystem(rollbackDb));
        require(sqlite3_open(utf8.c_str(), &holder) == SQLITE_OK,
                "failed to open rollback journal fixture");
        char* err = nullptr;
        require(sqlite3_exec(holder,
                             "BEGIN IMMEDIATE;"
                             "UPDATE collections SET name='Uncommitted' WHERE id=1;",
                             nullptr, nullptr, &err) == SQLITE_OK,
                err == nullptr ? "begin immediate failed" : err);
        require(fs::exists(journalFile) && fs::file_size(journalFile) > 0,
                "expected active hot rollback journal file");
        const auto journalBefore = fs::file_size(journalFile);
        const auto rollbackDefault = CatalogDatabase::inspectReadOnly(rollbackDb);
        const auto rollbackOptIn =
            CatalogDatabase::inspectReadOnly(rollbackDb, liveOpts);
        require(rollbackDefault.status == CatalogInspectionStatus::journalUnreadable &&
                    rollbackDefault.journalExists &&
                    rollbackDefault.journalSizeBytes == journalBefore &&
                    rollbackOptIn.status == CatalogInspectionStatus::journalUnreadable &&
                    fs::file_size(journalFile) == journalBefore,
                "inspectReadOnly must fail closed on hot rollback journal without modifying it");
        sqlite3_exec(holder, "ROLLBACK;", nullptr, nullptr, nullptr);
        sqlite3_close(holder);
      }

      // 64-bit schema_migrations.version exceeding 32-bit int range (e.g.
      // (1LL << 32) + 10 == 4294967306) must NOT truncate to 10; both
      // inspectReadOnly and CatalogDatabase::open must reject it.
      {
        const fs::path bigVerDb = fs::absolute(root / "schema-v64bit.sqlite3");
        fs::copy_file(roDb, bigVerDb);
        executeRaw(bigVerDb,
                   "UPDATE schema_migrations SET version = 4294967306 WHERE version = 10;");
        const auto bigVerInsp = CatalogDatabase::inspectReadOnly(bigVerDb);
        require(bigVerInsp.status == CatalogInspectionStatus::schemaTooNew &&
                    bigVerInsp.errorMessage.find("4294967306") != std::string::npos,
                "inspectReadOnly must reject 64-bit version 4294967306 as schemaTooNew");
        bool openThrew = false;
        try {
          auto reopened = CatalogDatabase::open(bigVerDb);
          (void)reopened;
        } catch (const std::runtime_error&) {
          openThrew = true;
        }
        require(openThrew,
                "CatalogDatabase::open must reject 64-bit version 4294967306");
      }

      // Synchronized concurrent-writer races after immutable preflight:
      // 1) A writer opens the catalog and starts a WAL transaction after preflight.
      {
        const fs::path raceWalDir = fs::absolute(root / "race-wal");
        fs::create_directories(raceWalDir);
        const fs::path raceWalDb = raceWalDir / "catalog.sqlite3";
        fs::copy_file(roDb, raceWalDb);
        std::optional<CatalogDatabase> writerHolder;
        const auto raceWalInsp =
            tagger::catalog::detail::inspectReadOnlyWithPostPreflightHook(
                raceWalDb, CatalogInspectionOptions{}, [&] {
                  writerHolder.emplace(CatalogDatabase::open(raceWalDb));
                  static_cast<void>(writerHolder->createCollection(
                      "018f0000-0000-7000-8000-000000000799", "Concurrent", 99));
                });
        require(raceWalInsp.status == CatalogInspectionStatus::walUnreadable &&
                    raceWalInsp.imageCount == 0 &&
                    raceWalInsp.collectionCount == 0,
                "postflight must reject immutable inspection when WAL writer starts after preflight");
        writerHolder.reset();
      }
      // 2) A writer starts a rollback-journal transaction after preflight.
      {
        const fs::path raceJournalDir = fs::absolute(root / "race-journal");
        fs::create_directories(raceJournalDir);
        const fs::path raceJournalDb = raceJournalDir / "catalog.sqlite3";
        fs::copy_file(roDb, raceJournalDb);
        executeRaw(raceJournalDb, "PRAGMA journal_mode=DELETE;");
        sqlite3* holder = nullptr;
        const auto raceJournalInsp =
            tagger::catalog::detail::inspectReadOnlyWithPostPreflightHook(
                raceJournalDb, CatalogInspectionOptions{}, [&] {
                  const std::string utf8 = tagger::core::pathToNativeUtf8(
                      tagger::core::pathForFilesystem(raceJournalDb));
                  require(sqlite3_open(utf8.c_str(), &holder) == SQLITE_OK,
                          "failed to open race journal writer");
                  char* err = nullptr;
                  require(sqlite3_exec(
                              holder,
                              "BEGIN IMMEDIATE;"
                              "UPDATE collections SET name='Race' WHERE id=1;",
                              nullptr, nullptr, &err) == SQLITE_OK,
                          err == nullptr ? "race journal begin failed" : err);
                });
        require(raceJournalInsp.status == CatalogInspectionStatus::journalUnreadable &&
                    raceJournalInsp.imageCount == 0,
                "postflight must reject immutable inspection when rollback journal appears after preflight");
        if (holder != nullptr) {
          sqlite3_exec(holder, "ROLLBACK;", nullptr, nullptr, nullptr);
          sqlite3_close(holder);
        }
      }
      // 3) Main catalog file is modified and cleanly closed after preflight
      // (no sidecars left behind, but file size/mtime changed).
      {
        const fs::path raceMutDir = fs::absolute(root / "race-mutated");
        fs::create_directories(raceMutDir);
        const fs::path raceMutDb = raceMutDir / "catalog.sqlite3";
        fs::copy_file(roDb, raceMutDb);
        const auto raceMutInsp =
            tagger::catalog::detail::inspectReadOnlyWithPostPreflightHook(
                raceMutDb, CatalogInspectionOptions{}, [&] {
                  // Grow the database file and checkpoint+close cleanly so no
                  // WAL/SHM remains, leaving only a changed main file.
                  auto writer = CatalogDatabase::open(raceMutDb);
                  for (int idx = 0; idx < 40; ++idx) {
                    const std::string suffix = std::to_string(800 + idx);
                    static_cast<void>(writer.createCollection(
                        "018f0000-0000-7000-8000-000000000" + suffix,
                        std::string(512, 'x') + suffix, 100 + idx));
                  }
                });
        require(raceMutInsp.status == CatalogInspectionStatus::unreadable &&
                    raceMutInsp.imageCount == 0 &&
                    raceMutInsp.collectionCount == 0,
                "postflight must reject immutable inspection when main DB file changed after preflight");
      }
      // 4) Main catalog file is removed and a -journal appears after preflight,
      // forcing sqlite3_open_v2 to fail; postflight must still run and classify
      // the instability as journalUnreadable.
      {
        const fs::path raceOpenFailDir = fs::absolute(root / "race-open-fail");
        fs::create_directories(raceOpenFailDir);
        const fs::path raceOpenFailDb = raceOpenFailDir / "catalog.sqlite3";
        fs::copy_file(roDb, raceOpenFailDb);
        const auto raceOpenFailInsp =
            tagger::catalog::detail::inspectReadOnlyWithPostPreflightHook(
                raceOpenFailDb, CatalogInspectionOptions{}, [&] {
                  fs::remove(raceOpenFailDb);
                  std::ofstream j(
                      tagger::core::pathForFilesystem(
                          raceOpenFailDir / "catalog.sqlite3-journal"),
                      std::ios::binary);
                  j << "journal";
                });
        require(raceOpenFailInsp.status ==
                        CatalogInspectionStatus::journalUnreadable &&
                    raceOpenFailInsp.journalExists &&
                    raceOpenFailInsp.imageCount == 0,
                "postflight must run after sqlite3_open_v2 failure and report journalUnreadable");
      }
      // 5) Live-WAL opt-in: a rollback journal appears after preflight while
      // the catalog had active WAL/SHM at preflight; postflight must fail
      // closed with journalUnreadable and clear read stats.
      {
        const fs::path raceLiveWalDir = fs::absolute(root / "race-live-wal-journal");
        fs::create_directories(raceLiveWalDir);
        const fs::path raceLiveWalDb = raceLiveWalDir / "catalog.sqlite3";
        {
          auto liveDb = CatalogDatabase::open(raceLiveWalDb);
          (void)liveDb.createCollection(
              "018f0000-0000-7000-8000-000000000731", "LiveWal", 10);
          sqlite3* writer = nullptr;
          const std::string utf8 = tagger::core::pathToNativeUtf8(
              tagger::core::pathForFilesystem(raceLiveWalDb));
          require(sqlite3_open(utf8.c_str(), &writer) == SQLITE_OK,
                  "open live WAL writer for postflight journal race test");
          require(sqlite3_exec(writer, "BEGIN IMMEDIATE", nullptr, nullptr,
                               nullptr) == SQLITE_OK,
                  "begin live WAL writer transaction");
          require(sqlite3_exec(writer,
                               "INSERT INTO collections(uuid,name,created_at,updated_at) "
                               "VALUES('018f0000-0000-7000-8000-000000000732','Uncommitted',20,20)",
                               nullptr, nullptr, nullptr) == SQLITE_OK,
                  "insert live WAL row");
          CatalogInspectionOptions liveOpts;
          liveOpts.allowLiveWal = true;
          const auto raceLiveInsp =
              tagger::catalog::detail::inspectReadOnlyWithPostPreflightHook(
                  raceLiveWalDb, liveOpts, [&] {
                    std::ofstream j(
                        tagger::core::pathForFilesystem(
                            raceLiveWalDir / "catalog.sqlite3-journal"),
                        std::ios::binary);
                    j << "hot-journal";
                  });
          require(raceLiveInsp.status ==
                          CatalogInspectionStatus::journalUnreadable &&
                      raceLiveInsp.journalExists &&
                      raceLiveInsp.collectionCount == 0 &&
                      raceLiveInsp.imageCount == 0,
                  "live-WAL postflight must reject rollback journal appearing after preflight");
          sqlite3_exec(writer, "ROLLBACK", nullptr, nullptr, nullptr);
          sqlite3_close(writer);
        }
      }

      // Mixed embedding dimensions for the same (model_id, model_revision) must
      // be flagged with hasDimensionMismatch.
      const fs::path mixedDimDb = fs::absolute(root / "mixed-dim.sqlite3");
      {
        CatalogDatabase mixed = CatalogDatabase::open(mixedDimDb);
        NewImageAsset imgA = testImage(
            root, "018f0000-0000-7000-8000-000000000711",
            "018f0000-0000-7000-8000-000000000712");
        NewImageAsset imgB = testImage(
            root, "018f0000-0000-7000-8000-000000000713",
            "018f0000-0000-7000-8000-000000000714");
        imgB.providerAssetId = "/pictures/mixed-b.png";
        imgB.normalizedPath = testImagePath(root, "pictures/mixed-b.png");
        imgB.displayName = "mixed-b.png";
        imgB.normalizedName = "mixed-b.png";
        static_cast<void>(mixed.addDesktopImageAsset(imgA));
        static_cast<void>(mixed.addDesktopImageAsset(imgB));
        ImageEmbeddingInput e1;
        e1.imageUuid = imgA.imageUuid;
        e1.modelId = "mixed-emb";
        e1.modelRevision = "v1";
        e1.dimension = 4;
        e1.vectorBlob = std::vector<std::uint8_t>(8, 0x3c);
        e1.scale = 1.0F;
        e1.l2Norm = 1.0F;
        e1.updatedAt = 200;
        ImageEmbeddingInput e2 = e1;
        e2.imageUuid = imgB.imageUuid;
        e2.dimension = 8;
        e2.vectorBlob = std::vector<std::uint8_t>(16, 0x3c);
        static_cast<void>(mixed.upsertImageEmbeddings({std::move(e1), std::move(e2)}));
      }
      const auto mixedInsp = CatalogDatabase::inspectReadOnly(mixedDimDb);
      require(mixedInsp.status == CatalogInspectionStatus::ok &&
                  mixedInsp.embeddingModels.size() == 1 &&
                  mixedInsp.embeddingModels[0].dimension == 4 &&
                  mixedInsp.embeddingModels[0].maxDimension == 8 &&
                  mixedInsp.embeddingModels[0].hasDimensionMismatch,
              "inspectReadOnly must detect mixed embedding dimensions");

      const auto futureInsp = CatalogDatabase::inspectReadOnly(futurePath);
      require(futureInsp.status == CatalogInspectionStatus::schemaTooNew &&
                  futureInsp.schemaVersion == 11,
              "inspectReadOnly must detect future schema");

      const auto tamperedInsp = CatalogDatabase::inspectReadOnly(databasePath);
      require(tamperedInsp.status == CatalogInspectionStatus::invalidSchema,
              "inspectReadOnly must detect tampered migration checksum");
    }

#ifdef _WIN32
    // A normal absolute path must also work when the catalog lives below a
    // deep data root.  CatalogDatabase owns the OS-only extended-prefix
    // conversion; callers keep the logical path they supplied.
    fs::path deepRoot = root / "deep-data";
    while (deepRoot.native().size() < 280) {
      deepRoot /= std::wstring(24, L'x');
    }
    const fs::path deepDatabase = deepRoot / "catalog.sqlite3";
    const fs::path deepBackup = deepRoot / L"\u5907\u4efd" / "backup.sqlite3";
    {
      auto deep = CatalogDatabase::open(deepDatabase);
      require(deep.schemaVersion() == 10,
              "deep catalog did not initialize the current schema");
      require(deep.path() == deepDatabase.lexically_normal(),
              "deep catalog exposed an OS-only path prefix");
    }
    {
      auto reopened = CatalogDatabase::open(deepDatabase);
      require(reopened.schemaVersion() == 10,
              "deep catalog did not reopen through its logical path");
      reopened.backupTo(deepBackup);
      require(fs::is_regular_file(tagger::core::pathForFilesystem(deepBackup)),
              "deep backup was not written to the requested path");
      auto backup = CatalogDatabase::open(deepBackup);
      require(backup.schemaVersion() == reopened.schemaVersion(),
              "deep catalog backup did not reopen");
    }
#endif

    fs::remove_all(tagger::core::pathForDirectoryTraversal(root));
    std::cout << "catalog_database_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::error_code ignored;
    fs::remove_all(tagger::core::pathForDirectoryTraversal(root), ignored);
    std::cerr << "catalog_database_test failed: " << error.what() << '\n';
    return 1;
  }
}
