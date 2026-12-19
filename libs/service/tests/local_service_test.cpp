#include "tagger/service/local_service.hpp"

#include <json/json.h>
#include <sqlite3.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

#include "tagger/core/portable_path.hpp"
#include "tagger/core/uuid.hpp"
#include "tagger/inference/model_registry.hpp"
#include "tagger/inference/tensorrt_cache.hpp"
#include "tagger/service/directory_scan_worker.hpp"
#include "tagger/service/desktop_image_import.hpp"
#include "tagger/service/duplicate_detection_worker.hpp"
#include "tagger/service/model_catalog_bootstrap.hpp"

namespace {
namespace fs = std::filesystem;
using tagger::catalog::CatalogDatabase;
using tagger::catalog::NewImageAsset;
using tagger::service::LocalService;

class FakeThumbnailCache final : public tagger::service::ThumbnailCache {
 public:
  std::optional<tagger::service::CachedThumbnail> read(
      const tagger::catalog::DesktopImageAssetReference& asset,
      tagger::service::ThumbnailProfile profile) const override {
    lastReadProfile = profile;
    if (asset.imageUuid != readyImage) return std::nullopt;
    return tagger::service::CachedThumbnail{"image/jpeg", {0xff, 0xd8, 0xff}};
  }

  void create(
      const tagger::catalog::DesktopImageAssetReference&,
      tagger::service::ThumbnailProfile profile) const override {
    lastCreateProfile = profile;
    ++createCalls;
  }

  tagger::service::RenderedPreview renderPreview(
      const tagger::catalog::DesktopImageAssetReference&) const override {
    return {"image/jpeg", {0xff, 0xd8, 0xff}, 2, 2};
  }

  void erase(const tagger::catalog::DesktopImageAssetReference&) const noexcept override {
    ++eraseCalls;
  }

  std::string readyImage;
  mutable std::size_t createCalls = 0;
  mutable std::size_t eraseCalls = 0;
  mutable tagger::service::ThumbnailProfile lastReadProfile =
      tagger::service::ThumbnailProfile::balanced;
  mutable tagger::service::ThumbnailProfile lastCreateProfile =
      tagger::service::ThumbnailProfile::balanced;
};

class FakeImageDecoder final : public tagger::inference::ImageDecoder {
 public:
  tagger::inference::InspectedImageFile inspect(
      const std::filesystem::path& path,
      const tagger::inference::ImageDecodeLimits&) const override {
    if (path.filename() == "unsupported.png") {
      throw tagger::inference::ImageDecodeError(
          tagger::inference::DecodeErrorCode::unsupportedFormat,
          "unsupported test image");
    }
    return {{tagger::inference::ImageFormat::png, 1, 1, 1, false}, fs::file_size(path)};
  }
  tagger::inference::DecodedImage decodeFirstFrame(
      const std::filesystem::path& path,
      const tagger::inference::ImageDecodeLimits&) const override {
    ++decodeCalls;
    if (onDecode) onDecode(path);
    return {1, 1, tagger::inference::PixelFormat::gray8, {0}};
  }
  mutable std::atomic<int> decodeCalls{0};
  std::function<void(const fs::path&)> onDecode;
};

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

Json::Value parse(std::string_view json) {
  Json::CharReaderBuilder builder;
  std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  Json::Value value;
  std::string errors;
  if (!reader->parse(json.data(), json.data() + json.size(), &value, &errors)) {
    throw std::runtime_error("test JSON parse failed: " + errors);
  }
  return value;
}

std::string uuid(std::uint64_t timestamp, std::uint8_t discriminator) {
  std::array<std::uint8_t, 10> random{};
  random.back() = discriminator;
  return tagger::core::uuidV7FromParts(timestamp, random);
}

void write(const fs::path& path, std::string_view contents) {
  std::ofstream stream(path, std::ios::binary | std::ios::trunc);
  stream << contents;
  if (!stream) throw std::runtime_error("model fixture write failed");
}

void executeRaw(const fs::path& path, const char* sql) {
  sqlite3* connection = nullptr;
  const auto portable = tagger::core::pathToPortableUtf8(path);
  if (sqlite3_open(portable.c_str(), &connection) != SQLITE_OK) {
    sqlite3_close(connection);
    throw std::runtime_error("failed to open reuse test database");
  }
  char* error = nullptr;
  const auto status = sqlite3_exec(connection, sql, nullptr, nullptr, &error);
  const std::string detail = error ? error : "";
  sqlite3_free(error);
  sqlite3_close(connection);
  if (status != SQLITE_OK) throw std::runtime_error(detail);
}

void exerciseImportReuse(const fs::path& root) {
  using namespace tagger::service;
  const fs::path directory = fs::absolute(root / "import-reuse");
  fs::create_directories(directory);
  const fs::path path = directory / "reuse.png";
  write(path, "first source");
  const auto databasePath = directory / "catalog.sqlite3";
  auto database = CatalogDatabase::open(databasePath);
  FakeImageDecoder decoder;
  LocalService service(database, &decoder);
  const auto request = [&](std::optional<std::string> collection = std::nullopt) {
    Json::Value value(Json::objectValue);
    value["schemaVersion"] = 1;
    value["paths"] = Json::Value(Json::arrayValue);
    value["paths"].append(tagger::core::pathToPortableUtf8(path));
    value["importedAt"] = Json::Int64(1000);
    if (collection) value["collectionId"] = *collection;
    Json::StreamWriterBuilder writer;
    return parse(service.importDesktopImagesJson(Json::writeString(writer, value)));
  };
  const auto first = request();
  require(first["imported"].asUInt64() == 1 && decoder.decodeCalls == 1,
          "first import did not decode once");
  const auto imageId = first["items"][0]["imageId"].asString();
  executeRaw(databasePath,
      "CREATE TRIGGER no_image_rewrite BEFORE UPDATE ON images BEGIN "
      "SELECT RAISE(ABORT,'unchanged image rewritten'); END;"
      "CREATE TRIGGER no_palette_rewrite BEFORE DELETE ON image_color_swatches BEGIN "
      "SELECT RAISE(ABORT,'unchanged palette rewritten'); END;");
  const auto second = request();
  require(second["reused"].asUInt64() == 1 && decoder.decodeCalls == 1 &&
              second["items"][0]["imageId"].asString() == imageId,
          "unchanged explicit import decoded or rewrote analyzed data");
  const auto collection = tagger::core::generateUuidV7();
  static_cast<void>(database.createCollection(collection, "Reuse target", 1001));
  const auto joined = request(collection);
  const auto joinedAgain = request(collection);
  require(joined["items"][0]["membershipAdded"].asBool() &&
              !joinedAgain["items"][0]["membershipAdded"].asBool() &&
              database.collectionImageCount(collection) == 1 && decoder.decodeCalls == 1,
          "reuse did not preserve idempotent new collection membership");
  executeRaw(databasePath, "DROP TRIGGER no_image_rewrite; DROP TRIGGER no_palette_rewrite;");

  // Size changes invalidate reuse even if mtime is restored to the exact old value.
  const auto oldTime = fs::last_write_time(path);
  write(path, "a larger changed source");
  fs::last_write_time(path, oldTime);
  require(request()["reused"].asUInt64() == 1 && decoder.decodeCalls == 2,
          "changed file size did not trigger complete preparation");
  fs::last_write_time(path, oldTime + std::chrono::seconds(2));
  require(request()["reused"].asUInt64() == 1 && decoder.decodeCalls == 3,
          "changed mtime did not trigger complete preparation");
  executeRaw(databasePath,
      "UPDATE image_assets SET file_identity=replace(file_identity,':color-v1:',':color-v0:');");
  require(request()["reused"].asUInt64() == 1 && decoder.decodeCalls == 4,
          "legacy analysis version was reused");
  executeRaw(databasePath, "DELETE FROM image_color_swatches;");
  require(request()["reused"].asUInt64() == 1 && decoder.decodeCalls == 5,
          "incomplete palette was reused");
  executeRaw(databasePath, "UPDATE images SET width=NULL;");
  require(request()["reused"].asUInt64() == 1 && decoder.decodeCalls == 6,
          "incomplete image metadata was reused");
  database.updateDesktopImageAvailability(imageId, "missing", 1002);
  require(request()["reused"].asUInt64() == 1 && decoder.decodeCalls == 7,
          "missing source recovery skipped complete validation");
  require(request()["reused"].asUInt64() == 1 && decoder.decodeCalls == 7,
          "recovered image or asset availability prevented subsequent reuse");

  auto cached = findReusableDesktopImages(database, {path}, 1003);
  require(cached[0].has_value(), "could not prepare reuse race fixture");
  const auto reference = database.findDesktopImageAsset(imageId);
  database.deleteDesktopImageRecord(reference->imageUuid, reference->assetUuid);
  auto recovered = persistPreparedDesktopImages(database, decoder, std::move(cached),
                                                 collection);
  require(recovered[0] && recovered[0]->persisted.created && decoder.decodeCalls == 8 &&
              recovered[0]->persisted.imageUuid != imageId &&
              database.collectionImageCount(collection) == 1,
          "deleted catalog snapshot was not recreated from current source");

  cached = findReusableDesktopImages(database, {path}, 1004);
  // Keep updated_at unchanged to exercise field comparison rather than timestamp only.
  executeRaw(databasePath, "UPDATE images SET width=2;");
  recovered = persistPreparedDesktopImages(database, decoder, std::move(cached), std::nullopt);
  require(recovered[0] && recovered[0]->width == 1 && decoder.decodeCalls == 9,
          "same-timestamp catalog identity race reused stale metadata");
  cached = findReusableDesktopImages(database, {path}, 1005);
  write(path, "source replaced between prepare and commit with a new size");
  recovered = persistPreparedDesktopImages(database, decoder, std::move(cached), std::nullopt);
  require(recovered[0] && decoder.decodeCalls == 10,
          "source changed between snapshot and persist was not reanalyzed");

  cached = findReusableDesktopImages(database, {path}, 1006);
  fs::remove(path);
  std::vector<std::string> failures(1);
  recovered = persistPreparedDesktopImages(database, decoder, std::move(cached),
                                            std::nullopt, &failures);
  require(!recovered[0] && failures[0] == "file_not_found" && decoder.decodeCalls == 10,
          "missing reuse source succeeded or lost its per-item failure code");
  write(path, "restored source");
  decoder.onDecode = [](const fs::path& source) { write(source, "changed during decode"); };
  const auto changing = request();
  require(changing["failed"].asUInt64() == 1 &&
              changing["items"][0]["code"].asString() == "image_decode_failed",
          "unstable decoded pixels were committed under a new source identity");
  decoder.onDecode = {};
  require(request()["reused"].asUInt64() == 1, "stable source did not recover");

  auto calls = decoder.decodeCalls.load();
  executeRaw(databasePath,
      "UPDATE image_assets SET file_identity=NULL; UPDATE images SET analysis_version=1;");
  require(request()["reused"].asUInt64() == 1 && decoder.decodeCalls == ++calls,
          "legacy complete rank-0 average color was mistaken for current analysis");
  tagger::catalog::ImageFingerprint fingerprint;
  fingerprint.imageUuid = request()["items"][0]["imageId"].asString();
  fingerprint.exactHashAlgorithm = "sha256";
  fingerprint.contentHash = {1, 2, 3};
  fingerprint.analysisVersion = 99;
  fingerprint.updatedAt = 2000;
  database.updateImageFingerprint(fingerprint);
  require(request()["reused"].asUInt64() == 1 && decoder.decodeCalls == calls,
          "fingerprint version invalidated independent color analysis provenance");

  const auto preciseTime = fs::last_write_time(path);
  fs::last_write_time(path, preciseTime + fs::file_time_type::duration(1));
  if (fs::last_write_time(path) != preciseTime) {
    require(request()["reused"].asUInt64() == 1 && decoder.decodeCalls == ++calls,
            "native-precision mtime change was hidden by the millisecond catalog timestamp");
  }
  auto fullyPrepared = prepareDesktopImage(decoder, path, 1007);
  write(path, "replaced after full preparation, before obtaining write lock");
  requireThrows([&] {
    static_cast<void>(database.importDesktopImageAsset(fullyPrepared.asset));
  }, "source or reuse snapshot changed");
  require(request()["reused"].asUInt64() == 1,
          "source could not recover after full preparation was invalidated");

  const auto target = directory / "target.png";
  write(target, "symlink target");
  const auto link = directory / "linked.png";
  std::error_code symlinkError;
  fs::create_symlink(target, link, symlinkError);
  if (!symlinkError) {
    static_cast<void>(importDesktopImage(database, decoder, target, std::nullopt, 1007));
    require(!findReusableDesktopImages(database, {link}, 1008)[0],
            "symlink path reused its canonical target");
    requireThrows([&] {
      static_cast<void>(importDesktopImage(database, decoder, link, std::nullopt, 1008));
    }, "non-symlink");
  }
}

void writeJpeg420(const fs::path& path) {
  constexpr std::array<unsigned char, 27> bytes{
      0xff, 0xd8, 0xff, 0xe0, 0x00, 0x02, 0xff, 0xc0, 0x00, 0x11,
      0x08, 0x00, 0x10, 0x00, 0x10, 0x03, 0x01, 0x22, 0x00, 0x02,
      0x11, 0x00, 0x03, 0x11, 0x00, 0xff, 0xd9};
  std::ofstream stream(path, std::ios::binary | std::ios::trunc);
  stream.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
  if (!stream) throw std::runtime_error("JPEG fixture write failed");
}

std::int64_t modifiedMilliseconds(const fs::path& path) {
  return tagger::core::fileTimeToUnixMilliseconds(fs::last_write_time(path));
}

void createModelPackage(const fs::path& modelRoot) {
  const fs::path directory = modelRoot / "service-model" / "revision";
  fs::create_directories(directory);
  write(directory / "semantic.onnx", "semantic fixture");
  write(directory / "artifact.onnx", "artifact fixture");
  write(directory / "tags.csv", "tag_id,name,category,count\n1,test_tag,0,10\n");
  write(directory / "manifest.json",
        "{\"schemaVersion\":1,\"id\":\"service-model\",\"revision\":\"sha256:" +
            tagger::inference::sha256File(directory / "semantic.onnx") +
            "\",\"artifactRevision\":\"sha256:" +
            tagger::inference::sha256File(directory / "artifact.onnx") +
            "\",\"files\":{\"semanticModel\":\"semantic.onnx\",\"sourceArtifact\":\"artifact.onnx\",\"vocabulary\":\"tags.csv\"},"
            "\"vocabulary\":{\"id\":\"service-tags\",\"revision\":\"sha256:" +
            tagger::inference::sha256File(directory / "tags.csv") +
            "\",\"tagCount\":1},\"input\":{\"width\":2,\"height\":2,\"layout\":\"nhwc\",\"tensorType\":\"float32\",\"channelOrder\":\"bgr\"},"
            "\"preprocess\":{\"version\":1,\"orientation\":\"applyExif\",\"alphaComposite\":\"white\",\"fit\":\"containSquare\",\"padding\":\"center\",\"resize\":\"bicubic\",\"acceptedUploadEncodings\":[\"image/png\"]},"
            "\"categories\":{\"0\":{\"name\":\"general\",\"threshold\":0.35,\"candidateLimit\":64,\"displayLimit\":8,\"selection\":\"topConfidence\"},"
            "\"4\":{\"name\":\"character\",\"threshold\":0.85,\"candidateLimit\":32,\"displayLimit\":8,\"selection\":\"topConfidence\"},"
            "\"9\":{\"name\":\"rating\",\"candidateLimit\":1,\"displayLimit\":1,\"selection\":\"argmax\"}}}");
}

NewImageAsset image(std::string imageUuid, std::string assetUuid,
                    std::string name, std::int64_t importedAt) {
  NewImageAsset result;
  result.imageUuid = std::move(imageUuid);
  result.assetUuid = std::move(assetUuid);
  result.providerAssetId = "/pictures/" + name;
  result.normalizedPath = result.providerAssetId;
  result.displayName = name;
  result.normalizedName = name;
  result.extension = "png";
  result.mimeType = "image/png";
  result.fileSize = 100;
  result.width = 640;
  result.height = 480;
  result.importedAt = importedAt;
  return result;
}

tagger::catalog::ModelImportIdentity addTestVocabulary(
    CatalogDatabase& database) {
  using namespace tagger::inference;
  TagVocabulary vocabulary = TagVocabulary::parseSelectedTagsCsv(
      "tag_id,name,category,count\n42,General_A,0,10\n"
      "9001,character_a,4,5\n",
      "service-test.csv");
  ModelManifest manifest;
  manifest.schemaVersion = 1;
  manifest.modelId = "service-test-model";
  manifest.semanticModelRevision = std::string(64, 'a');
  manifest.artifactRevision = std::string(64, 'b');
  manifest.vocabularyId = "service-test-vocabulary";
  manifest.vocabularyRevision = std::string(64, 'c');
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
  manifest.sourceArtifactRelativePath = "model-fp16.onnx";
  manifest.vocabularyRelativePath = "selected_tags.csv";
  InferenceModelConfig config;
  config.modelId = manifest.modelId;
  config.preprocessVersion = manifest.preprocessVersion;
  InferenceModelIdentity modelIdentity{
      manifest.modelId, manifest.semanticModelRevision, manifest.artifactRevision,
      manifest.vocabularyRevision, manifest.preprocessVersion};
  ManifestModelPackage package{
      manifest, {std::move(config), std::move(modelIdentity), std::move(vocabulary)}};
  tagger::catalog::ModelImportIdentity identity{
      uuid(2000, 1), uuid(2000, 2), {uuid(2000, 3), uuid(2000, 4)},
      "float16", 2000};
  static_cast<void>(database.importModelPackage(package, identity));
  return identity;
}

void addTestImageTags(CatalogDatabase& database, std::string_view imageId,
                      const tagger::catalog::ModelImportIdentity& identity) {
  tagger::catalog::SuccessfulInferenceResult inference;
  inference.runUuid = uuid(2100, 1);
  inference.imageUuid = imageId;
  inference.modelUuid = identity.modelUuid;
  inference.observationUuids = {uuid(2100, 2), uuid(2100, 3)};
  inference.predictions.generalCandidates = {{0, 0.9F}, {1, 0.8F}};
  inference.startedAt = 2100;
  inference.completedAt = 2110;
  inference.createdAt = 2100;
  static_cast<void>(database.persistSuccessfulInference(inference));
  static_cast<void>(database.applyManualTagBatch(
      {{std::string(imageId)}, {identity.tagUuids[0]},
       tagger::catalog::ManualTagDecision::accepted, 2120}));
  static_cast<void>(database.applyManualTagBatch(
      {{std::string(imageId)}, {identity.tagUuids[1]},
       tagger::catalog::ManualTagDecision::rejected, 2130}));
}

std::string queryRequest(std::size_t limit, std::string_view cursor = "",
                         std::string_view duplicateStatus = "") {
  std::string result =
      R"({"schemaVersion":1,"query":{"filename":{"match":"substring","value":"a","extensions":["png"]},"tags":{"all":[],"any":[],"none":[],"sources":[]},"availability":["available"],"sort":{"field":"filename","direction":"asc"},"limit":)" +
      std::to_string(limit);
  if (!duplicateStatus.empty()) {
    result += ",\"duplicateStatuses\":[\"" +
              std::string(duplicateStatus) + "\"]";
  }
  result += "}";
  if (!cursor.empty()) result += ",\"cursor\":\"" + std::string(cursor) + "\"";
  result += "}";
  return result;
}

std::string manualTagsRequest(std::string_view imageId, std::size_t imageCount,
                              std::string_view tagId, std::size_t tagCount) {
  Json::Value root(Json::objectValue);
  root["schemaVersion"] = 1;
  root["imageIds"] = Json::Value(Json::arrayValue);
  for (std::size_t i = 0; i < imageCount; ++i) {
    root["imageIds"].append(std::string(imageId));
  }
  root["tagIds"] = Json::Value(Json::arrayValue);
  for (std::size_t i = 0; i < tagCount; ++i) {
    root["tagIds"].append(std::string(tagId));
  }
  root["operation"] = "accept";
  root["updatedAt"] = Json::Int64(2200);
  Json::StreamWriterBuilder builder;
  builder["indentation"] = "";
  return Json::writeString(builder, root);
}

}  // namespace

int main() {
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path root = fs::temp_directory_path() /
                        ("tagger-local-service-" + std::to_string(nonce));
  try {
    fs::create_directories(root);
    exerciseImportReuse(root);
    {
    auto database = CatalogDatabase::open(fs::absolute(root / "catalog.sqlite3"));
    const std::string firstImage = uuid(1000, 1);
    const std::string secondImage = uuid(1001, 2);
    static_cast<void>(database.addDesktopImageAsset(
        image(firstImage, uuid(1000, 3), "alpha.png", 100)));
    static_cast<void>(database.addDesktopImageAsset(
        image(secondImage, uuid(1001, 4), "beta.png", 101)));
    const auto tagIdentity = addTestVocabulary(database);
    addTestImageTags(database, firstImage, tagIdentity);

    {
      const fs::path pixelRoot = root / "source-pixel-format";
      fs::create_directories(pixelRoot);
      const fs::path jpegPath = fs::absolute(pixelRoot / "source-420.jpg");
      writeJpeg420(jpegPath);
      auto pixelDatabase =
          CatalogDatabase::open(fs::absolute(pixelRoot / "catalog.sqlite3"));
      const std::string pixelImageId = uuid(1002, 1);
      auto pixelImage =
          image(pixelImageId, uuid(1002, 2), "source-420.jpg", 102);
      pixelImage.providerAssetId = jpegPath.string();
      pixelImage.normalizedPath = jpegPath;
      pixelImage.extension = "jpg";
      pixelImage.mimeType = "image/jpeg";
      pixelImage.fileSize = fs::file_size(jpegPath);
      pixelImage.modifiedAt = modifiedMilliseconds(jpegPath);
      static_cast<void>(pixelDatabase.addDesktopImageAsset(pixelImage));
      LocalService pixelService(pixelDatabase);
      const std::string request =
          "{\"schemaVersion\":1,\"imageId\":\"" + pixelImageId + "\"}";
      const std::string sourceJson = pixelService.getImageTagsJson(request);
      require(parse(sourceJson)["pixelFormat"].asString() == "YUV420" &&
                  sourceJson.find(jpegPath.string()) == std::string::npos,
              "current JPEG source format was not reported safely");

      write(jpegPath, "changed after import");
      require(parse(pixelService.getImageTagsJson(request))["pixelFormat"].asString() ==
                  "RGB24",
              "changed source unexpectedly overrode the catalog pixel format");
    }

    {
      const fs::path featureRoot = fs::absolute(root / "desktop-feature-tests");
      const fs::path importRoot = featureRoot / "watched";
      fs::create_directories(importRoot);
      const fs::path validPath = fs::absolute(importRoot / "valid.png");
      const fs::path unsupportedPath =
          fs::absolute(importRoot / "unsupported.png");
      const fs::path missingPath = fs::absolute(importRoot / "missing.png");
      write(validPath, "valid fixture");
      write(unsupportedPath, "unsupported fixture");
      auto featureDatabase =
          CatalogDatabase::open(fs::absolute(featureRoot / "catalog.sqlite3"));
      FakeImageDecoder featureDecoder;
      FakeThumbnailCache featureThumbnailCache;
      LocalService featureService(featureDatabase, &featureDecoder,
                                  &featureThumbnailCache);
      const Json::Value imported = parse(featureService.importDesktopImagesJson(
          "{\"schemaVersion\":1,\"paths\":[\"" +
          tagger::core::pathToPortableUtf8(validPath) + "\",\"" +
          tagger::core::pathToPortableUtf8(missingPath) + "\",\"" +
          tagger::core::pathToPortableUtf8(unsupportedPath) +
          "\"],\"importedAt\":1000}"));
      require(imported["imported"].asUInt64() == 1 &&
                  imported["failed"].asUInt64() == 2 &&
                  imported["items"][1]["code"].asString() ==
                      "file_not_found" &&
                  imported["items"][2]["code"].asString() ==
                      "unsupported_format",
              "desktop import did not preserve per-file failure codes");
      const std::string importedImageId =
          imported["items"][0]["imageId"].asString();

      const std::string firstScanId = uuid(1050, 1);
      const Json::Value firstScan = parse(featureService.createDirectoryScanJson(
          "{\"schemaVersion\":1,\"id\":\"" + firstScanId +
          "\",\"root\":\"" + tagger::core::pathToPortableUtf8(importRoot) +
          "\",\"collectionId\":null,\"createdAt\":1050}"));
      const Json::Value reusedScan = parse(featureService.createDirectoryScanJson(
          "{\"schemaVersion\":1,\"id\":\"" + uuid(1051, 2) +
          "\",\"root\":\"" + tagger::core::pathToPortableUtf8(importRoot) +
          "\",\"collectionId\":null,\"createdAt\":1051}"));
      require(!firstScan["reused"].asBool() && reusedScan["reused"].asBool() &&
                  reusedScan["job"]["id"].asString() == firstScanId,
              "equivalent active directory scans were not deduplicated");
      const std::string removalParams =
          "{\"schemaVersion\":1,\"imageIds\":[\"" + importedImageId +
          "\"],\"confirmation\":\"removeFromIndexKeepFiles\"";
      requireThrows(
          [&] {
            static_cast<void>(featureService.removeImagesFromIndexJson(
                removalParams + ",\"dryRun\":true}"));
          },
          "active directory scan");
      featureDatabase.cancelJob(firstScanId, 1052);
      const auto preflight = parse(featureService.removeImagesFromIndexJson(
          removalParams + ",\"dryRun\":true}"));
      require(preflight["dryRun"].asBool() &&
                  preflight["removedImageCount"].asUInt64() == 0 &&
                  featureDatabase.imageExists(importedImageId) &&
                  featureThumbnailCache.eraseCalls == 0,
              "index removal preflight mutated the catalog or thumbnail cache");
      const Json::Value removed = parse(featureService.removeImagesFromIndexJson(
          removalParams + "}"));
      require(removed["removedImageCount"].asUInt64() == 1 &&
                  removed["originalFilesPreserved"].asBool() &&
                  fs::exists(validPath) &&
                  !featureDatabase.imageExists(importedImageId) &&
                  featureThumbnailCache.eraseCalls == 1,
              "index removal did not preserve the source and clear catalog/cache data");
    }

    LocalService service(database);
    requireThrows(
        [&] {
          static_cast<void>(service.createModelInstallJobJson(
              "{\"schemaVersion\":1,\"id\":\"" + uuid(1099, 1) +
              "\",\"manifestPath\":\"/tmp/manifest.json\",\"createdAt\":1099}"));
        },
        "installation is unavailable");
    FakeImageDecoder fakeDecoder;
    LocalService duplicateDetectionService(database, &fakeDecoder);
    const auto unindexed = parse(duplicateDetectionService.searchFingerprintsJson(
        "{\"schemaVersion\":1,\"imageId\":\"" + firstImage + "\",\"limit\":10}"));
    require(!unindexed["referenceIndexed"].asBool() && unindexed["hits"].isArray() &&
                unindexed["hits"].empty(), "unindexed reference returned visual matches");
    const std::string detectionJobId = uuid(1099, 2);
    const Json::Value detectionJob = parse(
        duplicateDetectionService.createDuplicateDetectionJobJson(
            "{\"schemaVersion\":1,\"id\":\"" + detectionJobId +
            "\",\"imageIds\":[\"" + firstImage + "\",\"" + secondImage +
            "\"],\"standard\":\"variants\",\"createdAt\":1099}"));
    require(detectionJob["job"]["id"].asString() == detectionJobId &&
                detectionJob["job"]["type"].asString() ==
                tagger::service::kDuplicateDetectionJobType &&
                detectionJob["job"]["payload"]["imageCount"].asUInt() == 2 &&
                detectionJob["job"]["payload"]["standard"].asString() ==
                    "variants" &&
                !detectionJob["job"]["payload"].isMember("imageIds"),
            "duplicate detection job DTO is incorrect");
    const Json::Value summaries = parse(service.imageSummariesJson(
        "{\"schemaVersion\":1,\"imageIds\":[\"" + secondImage +
        "\",\"" + firstImage + "\"]}"));
    require(summaries["items"].size() == 2 &&
                summaries["items"][0]["imageId"].asString() == secondImage &&
                summaries["items"][1]["imageId"].asString() == firstImage,
            "image summaries DTO did not preserve request order");
    const Json::Value attributes = parse(service.updateImageUserAttributesJson(
        "{\"schemaVersion\":1,\"imageId\":\"" + firstImage +
        "\",\"favorite\":true,\"rating\":5,\"note\":\"keeper\",\"updatedAt\":1098}"));
    require(attributes["imageId"].asString() == firstImage &&
                attributes["favorite"].asBool() &&
                attributes["rating"].asInt() == 5 &&
                attributes["note"].asString() == "keeper",
            "image user attributes DTO is incorrect");
    requireThrows(
        [&] {
          static_cast<void>(duplicateDetectionService.createDuplicateDetectionJobJson(
              "{\"schemaVersion\":1,\"id\":\"" + uuid(1099, 3) +
              "\",\"imageIds\":[\"" + firstImage + "\",\"" + secondImage +
              "\"],\"standard\":\"semantic\",\"createdAt\":1099}"));
        },
        "standard");
    database.cancelJob(detectionJobId, 1100);
    requireThrows(
        [&] {
          static_cast<void>(service.createInferenceJobJson(
              "{\"schemaVersion\":1,\"id\":\"" + uuid(1100, 1) +
              "\",\"imageIds\":[\"" + firstImage +
              "\"],\"modelId\":\"missing\",\"revision\":\"missing\",\"createdAt\":1100}"));
        },
        "requires an installed model");
    requireThrows(
        [&] {
          static_cast<void>(service.applyManualTagsJson(
              manualTagsRequest(firstImage, 501, tagIdentity.tagUuids[0], 1)));
        },
        "imageIds must contain 1 to 500 IDs");
    requireThrows(
        [&] {
          static_cast<void>(service.applyManualTagsJson(
              manualTagsRequest(firstImage, 1, tagIdentity.tagUuids[0], 101)));
        },
        "tagIds must contain 1 to 100 IDs");
    requireThrows(
        [&] {
          static_cast<void>(service.applyManualTagsJson(
              manualTagsRequest(firstImage, 51, tagIdentity.tagUuids[0], 99)));
        },
        "pairCount (imageIds x tagIds) must not exceed 5000");

    const Json::Value health = parse(service.healthJson());
    require(health["status"].asString() == "ok" &&
                health["schemaVersion"].asInt() == 1 &&
                health["catalogSchemaVersion"].asInt() == 10 &&
                health["capabilities"].size() == 3,
            "health/version handshake is incorrect");
    tagger::inference::ModelRegistryDiagnostics degradedDiagnostics;
    degradedDiagnostics.invalidPackageCount = 1;
    degradedDiagnostics.issues.push_back(
        {"manifest_invalid", std::nullopt, std::nullopt});
    LocalService degradedService(database, nullptr, nullptr, nullptr, {},
                                 degradedDiagnostics);
    const std::string degradedJson = degradedService.healthJson();
    const Json::Value degraded = parse(degradedJson);
    require(degraded["status"].asString() == "degraded" &&
                degraded["capabilities"].size() == 3 &&
                degraded["modelDiagnostics"]["invalidPackageCount"].asUInt64() == 1 &&
                degraded["modelDiagnostics"]["issues"][0]["code"].asString() ==
                    "manifest_invalid" &&
                degraded["modelDiagnostics"]["issues"][0]["modelId"].isNull() &&
                degradedJson.find(root.string()) == std::string::npos,
            "degraded health is unavailable, leaked a path, or lost catalog capability");

    const std::string savedQueryId = uuid(1099, 2);
    const Json::Value savedQuery = parse(service.createSavedQueryJson(
        "{\"schemaVersion\":1,\"id\":\"" + savedQueryId +
        "\",\"name\":\"Wide images\",\"queryVersion\":1,"
        "\"query\":{\"collectionId\":null,\"draft\":{\"minimumWidth\":\"1920\","
        "\"customColor\":\"#336699\",\"colorTolerance\":\"10\"}},"
        "\"createdAt\":1099}"));
    require(savedQuery["savedQuery"]["query"]["draft"]["minimumWidth"].asString() ==
                "1920" && service.listSavedQueriesJson().find("Wide images") !=
                              std::string::npos,
            "saved query service create/list DTO is incorrect");
    const Json::Value renamedSavedQuery = parse(service.renameSavedQueryJson(
        "{\"schemaVersion\":1,\"id\":\"" + savedQueryId +
        "\",\"name\":\"Very wide\",\"updatedAt\":1100}"));
    require(renamedSavedQuery["savedQuery"]["name"].asString() == "Very wide" &&
                renamedSavedQuery["savedQuery"]["query"]["draft"]["customColor"]
                    .asString() == "#336699" &&
                renamedSavedQuery["savedQuery"]["query"]["draft"]["colorTolerance"]
                    .asString() == "10",
            "saved query service rename DTO is incorrect");
    require(parse(service.deleteSavedQueryJson(
                      "{\"schemaVersion\":1,\"id\":\"" + savedQueryId +
                      "\"}"))["deleted"].asBool() &&
                parse(service.listSavedQueriesJson())["savedQueries"].empty(),
            "saved query service delete DTO is incorrect");
    requireThrows(
        [&] {
          static_cast<void>(service.createSavedQueryJson(
              "{\"schemaVersion\":1,\"id\":\"" + uuid(1099, 3) +
              "\",\"name\":\"Bad\",\"queryVersion\":2,\"query\":{},"
              "\"createdAt\":1099}"));
        },
        "version must be 1");

    const fs::path modelRoot = fs::absolute(root / "models");
    createModelPackage(modelRoot);
    const auto registry = tagger::inference::ModelRegistry::load(
        modelRoot, {tagger::inference::InferenceBackend::onnxCpu});
    static_cast<void>(tagger::service::bootstrapModelCatalog(database, registry, 1100));
    LocalService modelService(database, nullptr, nullptr, &registry);
    const Json::Value models = parse(modelService.listModelsJson());
    require(models["models"].size() == 1 &&
                models["models"][0]["modelId"].asString() == "service-model" &&
                models["models"][0]["backendPreference"][0].asString() == "onnxCpu",
            "installed model list DTO is incorrect");
    const fs::path installRoot = fs::absolute(root / "installed-models");
    LocalService installService(database, nullptr, nullptr, &registry, installRoot);
    requireThrows(
        [&] {
          static_cast<void>(installService.createModelInstallJobJson(
              "{\"schemaVersion\":1,\"id\":\"" + uuid(1100, 8) +
              "\",\"manifestPath\":\"manifest.json\",\"createdAt\":1100}"));
        },
        "must be absolute");
#ifndef _WIN32
    const fs::path manifestLink = root / "manifest.json";
    fs::create_symlink(modelRoot / "service-model/revision/manifest.json", manifestLink);
    requireThrows(
        [&] {
          static_cast<void>(installService.createModelInstallJobJson(
              "{\"schemaVersion\":1,\"id\":\"" + uuid(1100, 9) +
              "\",\"manifestPath\":\"" + manifestLink.generic_string() +
              "\",\"createdAt\":1100}"));
        },
        "regular manifest.json");
#endif
    const fs::path sourceManifest =
        modelRoot / "service-model/revision/manifest.json";
    const std::string installJobId = uuid(1100, 10);
    const std::string installJson = installService.createModelInstallJobJson(
        "{\"schemaVersion\":1,\"id\":\"" + installJobId +
        "\",\"manifestPath\":\"" + sourceManifest.generic_string() +
        "\",\"createdAt\":1100}");
    const Json::Value installJob = parse(installJson);
    require(installJob["job"]["type"].asString() == "modelInstall" &&
                installJob["job"]["total"].asUInt64() == 1 &&
                installJob["job"]["payload"]["sourceName"].asString() ==
                    "manifest.json" &&
                !installJob["job"]["payload"].isMember("manifestPath") &&
                installJson.find(sourceManifest.string()) == std::string::npos,
            "model install job public DTO leaked the manifest path");
    const fs::path repository = fs::absolute(root / "cloned-repository");
    fs::create_directories(repository);
    const std::string repositoryJobId = uuid(1100, 11);
    const std::string repositoryJson = installService.createModelInstallJobJson(
        "{\"schemaVersion\":2,\"id\":\"" + repositoryJobId +
        "\",\"sourceDirectory\":\"" + repository.generic_string() +
        "\",\"profile\":\"wd-eva02-large-tagger-v3\",\"createdAt\":1100}");
    const Json::Value repositoryJob = parse(repositoryJson);
    require(repositoryJob["job"]["payload"]["sourceName"].asString() ==
                "cloned-repository" &&
                repositoryJson.find(repository.string()) == std::string::npos &&
                !repositoryJob["job"]["payload"].isMember("sourceDirectory"),
            "repository import job leaked its source directory");
    requireThrows(
        [&] {
          static_cast<void>(installService.createModelInstallJobJson(
              "{\"schemaVersion\":2,\"id\":\"" + uuid(1100, 12) +
              "\",\"sourceDirectory\":\"" + repository.generic_string() +
              "\",\"profile\":\"unknown\",\"createdAt\":1100}"));
        },
        "profile is unsupported");
    database.cancelJob(repositoryJobId, 1102);

    requireThrows(
        [&] {
          static_cast<void>(installService.updateJobJson(
              "{\"schemaVersion\":1,\"id\":\"" + installJobId +
              "\",\"action\":\"succeed\",\"at\":1101}"));
        },
        "worker-owned jobs");
    database.cancelJob(installJobId, 1102);
    const std::string firstInferenceImage = uuid(1101, 20);
    const std::string secondInferenceImage = uuid(1101, 21);
    const std::string thirdInferenceImage = uuid(1101, 24);
    const fs::path firstInferencePath = fs::absolute(root / "inference-alpha.png");
    const fs::path secondInferencePath = fs::absolute(root / "inference-beta.png");
    const fs::path thirdInferencePath = fs::absolute(root / "inference-gamma.png");
    write(firstInferencePath, "inference alpha fixture");
    write(secondInferencePath, "inference beta fixture");
    write(thirdInferencePath, "inference gamma fixture");
    auto firstInferenceAsset =
        image(firstInferenceImage, uuid(1101, 22), "inference-alpha.png", 1101);
    firstInferenceAsset.providerAssetId = firstInferencePath.generic_string();
    firstInferenceAsset.normalizedPath = firstInferencePath;
    firstInferenceAsset.fileSize = fs::file_size(firstInferencePath);
    firstInferenceAsset.modifiedAt = modifiedMilliseconds(firstInferencePath);
    auto secondInferenceAsset =
        image(secondInferenceImage, uuid(1101, 23), "inference-beta.png", 1101);
    secondInferenceAsset.providerAssetId = secondInferencePath.generic_string();
    secondInferenceAsset.normalizedPath = secondInferencePath;
    secondInferenceAsset.fileSize = fs::file_size(secondInferencePath);
    secondInferenceAsset.modifiedAt = modifiedMilliseconds(secondInferencePath);
    auto thirdInferenceAsset =
        image(thirdInferenceImage, uuid(1101, 25), "inference-gamma.png", 1101);
    thirdInferenceAsset.providerAssetId = thirdInferencePath.generic_string();
    thirdInferenceAsset.normalizedPath = thirdInferencePath;
    thirdInferenceAsset.fileSize = fs::file_size(thirdInferencePath);
    thirdInferenceAsset.modifiedAt = modifiedMilliseconds(thirdInferencePath);
    static_cast<void>(database.addDesktopImageAsset(firstInferenceAsset));
    static_cast<void>(database.addDesktopImageAsset(secondInferenceAsset));
    static_cast<void>(database.addDesktopImageAsset(thirdInferenceAsset));
    const std::string inferenceJobId = uuid(1101, 2);
    const std::string revision = models["models"][0]["revision"].asString();
    const std::string inferenceJson = modelService.createInferenceJobJson(
        "{\"schemaVersion\":1,\"id\":\"" + inferenceJobId +
        "\",\"imageIds\":[\"" + firstInferenceImage + "\",\"" + secondInferenceImage +
        "\"],\"modelId\":\"service-model\",\"revision\":\"" + revision +
        "\",\"backend\":\"onnxCpu\",\"createdAt\":1101}");
    const Json::Value inferenceJob = parse(inferenceJson);
    const std::string executionId = inferenceJob["job"]["id"].asString();
    const auto queuedInference = database.findJob(executionId);
    require(queuedInference && queuedInference->status == tagger::catalog::JobStatus::queued &&
                parse(queuedInference->payloadJson)["requestedBackend"].asString() == "onnxCpu",
            "explicit CPU selection was not published with the queued inference job");
    const auto typedExecution =
        database.findInferenceExecution("catalog-loopback", inferenceJobId);
    require(inferenceJob["job"]["type"].asString() == "inference" &&
                executionId != inferenceJobId && typedExecution &&
                typedExecution->uuid == executionId &&
                typedExecution->status ==
                    tagger::catalog::InferenceExecutionStatus::queued &&
                inferenceJob["job"]["total"].asUInt64() == 2 &&
                inferenceJob["job"]["payload"]["imageCount"].asUInt64() == 2 &&
                inferenceJob["job"]["payload"]["batchSize"].isNull() &&
                inferenceJob["job"]["payload"]["timing"]["processedImages"].asUInt64() == 0 &&
                !inferenceJob["job"]["payload"].isMember("imageIds") &&
                inferenceJson.find("/pictures") == std::string::npos,
            "inference job DTO leaked paths/image IDs or lost metadata");
    const Json::Value reusedInference = parse(modelService.createInferenceJobJson(
        "{\"schemaVersion\":1,\"id\":\"" + inferenceJobId +
        "\",\"imageIds\":[\"" + firstInferenceImage + "\",\"" + secondInferenceImage +
        "\"],\"modelId\":\"service-model\",\"revision\":\"" + revision +
        "\",\"backend\":\"onnxCpu\",\"createdAt\":1101}"));
    require(reusedInference["job"]["id"].asString() == executionId,
            "typed inference create was not idempotent by request ID");
    requireThrows(
        [&] {
          static_cast<void>(modelService.createInferenceJobJson(
              "{\"schemaVersion\":1,\"id\":\"" + inferenceJobId +
              "\",\"imageIds\":[\"" + firstInferenceImage + "\",\"" + secondInferenceImage +
              "\"],\"modelId\":\"service-model\",\"revision\":\"" + revision +
              "\",\"backend\":\"onnxCuda\",\"createdAt\":1101}"));
        },
        "different backend");
    requireThrows(
        [&] {
          static_cast<void>(modelService.createInferenceJobJson(
              "{\"schemaVersion\":1,\"id\":\"" + inferenceJobId +
              "\",\"imageIds\":[\"" + firstInferenceImage +
              "\"],\"modelId\":\"service-model\",\"revision\":\"" + revision +
              "\",\"createdAt\":1101}"));
        },
        "already used for different inputs");
    requireThrows(
        [&] {
          static_cast<void>(modelService.createInferenceJobJson(
              "{\"schemaVersion\":1,\"id\":\"" + uuid(1101, 4) +
              "\",\"imageIds\":[\"" + firstInferenceImage +
              "\"],\"modelId\":\"service-model\",\"revision\":\"" + revision +
              "\",\"createdAt\":1101}"));
        },
        "active inference job already contains an image");
    requireThrows(
        [&] {
          static_cast<void>(modelService.createInferenceJobJson(
              "{\"schemaVersion\":1,\"id\":\"" + uuid(1102, 3) +
              "\",\"imageIds\":[\"" + firstInferenceImage + "\",\"" + firstInferenceImage +
              "\"],\"modelId\":\"service-model\",\"revision\":\"" + revision +
              "\",\"createdAt\":1102}"));
        },
        "contains a duplicate");
    const auto claimedInference = database.claimNextJobOfType("inference", 1103);
    require(claimedInference && claimedInference->uuid == executionId,
            "inference job was not claimable by its typed worker");
    requireThrows(
        [&] {
          static_cast<void>(modelService.updateJobJson(
              "{\"schemaVersion\":1,\"id\":\"" + executionId +
              "\",\"action\":\"progress\",\"at\":1104,\"completed\":1,\"total\":2}"));
        },
        "worker-owned job progress");
    database.beginCatalogInferenceItems(executionId, 0, 1, 1104);
    const Json::Value pausedInference = parse(modelService.updateJobJson(
        "{\"schemaVersion\":1,\"id\":\"" + executionId +
        "\",\"action\":\"pause\",\"at\":1104}"));
    const auto pausedExecution = database.findInferenceExecutionByUuid(executionId);
    require(pausedInference["job"]["status"].asString() == "paused" &&
                pausedExecution &&
                pausedExecution->items[0].input.status ==
                    tagger::catalog::InferenceExecutionItemStatus::ready,
            "typed inference pause did not restore running items");
    const Json::Value resumedInference = parse(modelService.updateJobJson(
        "{\"schemaVersion\":1,\"id\":\"" + executionId +
        "\",\"action\":\"resume\",\"at\":1104}"));
    const auto reclaimedInference = database.claimNextJobOfType("inference", 1104);
    require(resumedInference["job"]["status"].asString() == "queued" &&
                reclaimedInference && reclaimedInference->uuid == executionId,
            "typed inference resume did not requeue the worker job");
    database.beginCatalogInferenceItems(executionId, 0, 1, 1104);
    database.persistFailedCatalogInferenceItem(
        {executionId, 0, "image_decode_failed", false, 1104});
    database.failCatalogInferenceExecution(
        executionId, "inference_failed", true, 1105);
    const Json::Value retriedInference = parse(modelService.updateJobJson(
        "{\"schemaVersion\":1,\"id\":\"" + executionId +
        "\",\"action\":\"retry\",\"at\":1106}"));
    require(retriedInference["job"]["status"].asString() == "queued" &&
                retriedInference["job"]["completed"].asUInt64() == 1 &&
                retriedInference["job"]["errorCode"].isNull(),
            "inference retry did not preserve safe progress or clear failure state");
    const Json::Value cancelledInference = parse(modelService.updateJobJson(
        "{\"schemaVersion\":1,\"id\":\"" + executionId +
        "\",\"action\":\"cancel\",\"at\":1107}"));
    require(cancelledInference["job"]["status"].asString() == "cancelled" &&
                database.findInferenceExecutionByUuid(executionId)->status ==
                    tagger::catalog::InferenceExecutionStatus::cancelled,
            "typed inference cancel did not synchronize execution state");
    const Json::Value retriedCancelledInference = parse(modelService.updateJobJson(
        "{\"schemaVersion\":1,\"id\":\"" + executionId +
        "\",\"action\":\"retry\",\"at\":1108}"));
    const auto retryAfterCancel = database.findInferenceExecutionByUuid(executionId);
    require(retriedCancelledInference["job"]["status"].asString() == "queued" &&
                retriedCancelledInference["job"]["completed"].asUInt64() == 1 &&
                retryAfterCancel &&
                retryAfterCancel->status ==
                    tagger::catalog::InferenceExecutionStatus::queued &&
                retryAfterCancel->items[0].input.status ==
                    tagger::catalog::InferenceExecutionItemStatus::failed &&
                retryAfterCancel->items[1].input.status ==
                    tagger::catalog::InferenceExecutionItemStatus::ready,
            "typed inference retry did not preserve the terminal prefix after cancel");
    static_cast<void>(modelService.updateJobJson(
        "{\"schemaVersion\":1,\"id\":\"" + executionId +
        "\",\"action\":\"cancel\",\"at\":1109}"));
    const auto createSingleInference = [&](const std::string& requestId,
                                           const std::string& imageId,
                                           std::int64_t createdAt) {
      return parse(modelService.createInferenceJobJson(
          "{\"schemaVersion\":1,\"id\":\"" + requestId +
          "\",\"imageIds\":[\"" + imageId +
          "\"],\"modelId\":\"service-model\",\"revision\":\"" + revision +
          "\",\"createdAt\":" + std::to_string(createdAt) + "}"));
    };
    const std::string firstLimitRequest = uuid(1110, 1);
    const std::string secondLimitRequest = uuid(1110, 2);
    const std::string thirdLimitRequest = uuid(1110, 3);
    const Json::Value firstLimited =
        createSingleInference(firstLimitRequest, firstInferenceImage, 1110);
    const Json::Value secondLimited =
        createSingleInference(secondLimitRequest, secondInferenceImage, 1110);
    const Json::Value reusedLimited =
        createSingleInference(firstLimitRequest, firstInferenceImage, 1111);
    require(reusedLimited["job"]["id"].asString() ==
                firstLimited["job"]["id"].asString(),
            "idempotent production create was rejected at the active job limit");
    requireThrows(
        [&] {
          static_cast<void>(
              createSingleInference(thirdLimitRequest, thirdInferenceImage, 1111));
        },
        "active job limit");
    static_cast<void>(modelService.updateJobJson(
        "{\"schemaVersion\":1,\"id\":\"" +
        firstLimited["job"]["id"].asString() +
        "\",\"action\":\"cancel\",\"at\":1112}"));
    const Json::Value thirdLimited =
        createSingleInference(thirdLimitRequest, thirdInferenceImage, 1113);
    require(thirdLimited["job"]["status"].asString() == "queued",
            "production cancel did not release active inference capacity");
    for (const auto* limited : {&secondLimited, &thirdLimited}) {
      static_cast<void>(modelService.updateJobJson(
          "{\"schemaVersion\":1,\"id\":\"" +
          (*limited)["job"]["id"].asString() +
          "\",\"action\":\"cancel\",\"at\":1114}"));
    }
    database.deleteDesktopImageRecord(firstInferenceImage, uuid(1101, 22));
    database.deleteDesktopImageRecord(secondInferenceImage, uuid(1101, 23));
    database.deleteDesktopImageRecord(thirdInferenceImage, uuid(1101, 25));

    const std::string collectionId = uuid(900, 9);
    const Json::Value collection = parse(service.createCollectionJson(
        "{\"schemaVersion\":1,\"id\":\"" + collectionId +
        R"(","name":"Favorites","createdAt":90})"));
    require(collection["collection"]["id"].asString() == collectionId &&
                collection["collection"]["imageCount"].asUInt64() == 0 &&
                collection["collection"]["coverImageId"].isNull(),
            "collection creation DTO is incorrect");
    const Json::Value collections = parse(service.listCollectionsJson());
    require(collections["collections"].size() == 1 &&
                collections["collections"][0]["name"].asString() == "Favorites",
            "collection list DTO is incorrect");
    const Json::Value renamedCollection = parse(service.renameCollectionJson(
        "{\"schemaVersion\":1,\"id\":\"" + collectionId +
        R"(","name":"Renamed","updatedAt":95})"));
    require(renamedCollection["collection"]["name"].asString() == "Renamed" &&
                renamedCollection["collection"]["imageCount"].asUInt64() == 0,
            "collection rename DTO is incorrect");
    requireThrows(
        [&] {
          static_cast<void>(service.addCollectionImagesJson(
              "{\"schemaVersion\":1,\"collectionId\":\"" + collectionId +
              "\",\"imageIds\":[\"" + firstImage + "\",\"" + firstImage +
              "\"],\"addedAt\":96}"));
        },
        "contains a duplicate");
    const Json::Value addedImages = parse(service.addCollectionImagesJson(
        "{\"schemaVersion\":1,\"collectionId\":\"" + collectionId +
        "\",\"imageIds\":[\"" + firstImage + "\"],\"addedAt\":96}"));
    const Json::Value reusedImages = parse(service.addCollectionImagesJson(
        "{\"schemaVersion\":1,\"collectionId\":\"" + collectionId +
        "\",\"imageIds\":[\"" + firstImage + "\"],\"addedAt\":97}"));
    require(addedImages["requestedImageCount"].asUInt64() == 1 &&
                addedImages["addedImageCount"].asUInt64() == 1 &&
                reusedImages["addedImageCount"].asUInt64() == 0,
            "collection image addition DTO is not idempotent");
    const Json::Value collectionWithCover = parse(service.listCollectionsJson());
    require(collectionWithCover["collections"][0]["coverImageId"].asString() ==
                firstImage,
            "collection list DTO did not expose its deterministic cover image");
    const auto& automatic = collectionWithCover["collections"][0];
    require(automatic["hasExplicitCover"].isBool() && !automatic["hasExplicitCover"].asBool() &&
                automatic["automaticCoverImageId"].asString() == firstImage,
            "collection list did not distinguish an automatic cover");
    const Json::Value explicitCover = parse(service.setCollectionCoverJson(
        "{\"schemaVersion\":1,\"id\":\"" + collectionId +
        "\",\"imageId\":\"" + firstImage + "\",\"updatedAt\":98}"));
    require(explicitCover["collection"]["coverImageId"].asString() == firstImage,
            "explicit collection cover DTO is incorrect");
    const auto pinned = parse(service.listCollectionsJson())["collections"][0];
    require(pinned["hasExplicitCover"].asBool() &&
                pinned["automaticCoverImageId"].asString() == firstImage,
            "pinning the current first image lost its explicit cover state");
    requireThrows(
        [&] {
          static_cast<void>(service.setCollectionCoverJson(
              "{\"schemaVersion\":1,\"id\":\"" + collectionId +
              "\",\"imageId\":\"" + secondImage + "\",\"updatedAt\":99}"));
        },
        "must be a collection member");
    requireThrows(
        [&] {
          static_cast<void>(service.removeCollectionImagesJson(
              "{\"schemaVersion\":1,\"collectionId\":\"" + collectionId +
              "\",\"imageIds\":[\"" + firstImage + "\",\"" + firstImage +
              "\"]}"));
        },
        "contains a duplicate");
    const Json::Value removedImages = parse(service.removeCollectionImagesJson(
        "{\"schemaVersion\":1,\"collectionId\":\"" + collectionId +
        "\",\"imageIds\":[\"" + firstImage + "\"]}"));
    require(removedImages["requestedImageCount"].asUInt64() == 1 &&
                removedImages["removedImageCount"].asUInt64() == 1 &&
                removedImages["deletedImageCount"].asUInt64() == 0 &&
                database.imageExists(firstImage),
            "collection image removal DTO or non-destructive semantics is incorrect");
    database.addImageToCollection(collectionId, firstImage, 97);
    tagger::catalog::NewJob activeScan;
    activeScan.uuid = uuid(901, 1);
    activeScan.type = tagger::service::kDirectoryScanJobType;
    activeScan.payloadJson = "{\"root\":\"/pictures\",\"collectionId\":\"" +
                             collectionId + "\"}";
    activeScan.createdAt = 98;
    static_cast<void>(database.createJob(activeScan));
    requireThrows(
        [&] {
          static_cast<void>(service.deleteCollectionJson(
              "{\"schemaVersion\":1,\"id\":\"" + collectionId + "\"}"));
        },
        "active directory scan");
    database.cancelJob(activeScan.uuid, 99);
    const std::string retainedCollectionId = uuid(901, 4);
    static_cast<void>(database.createCollection(
        retainedCollectionId, "Retained", 99));
    database.addImageToCollection(retainedCollectionId, firstImage, 99);
    static_cast<void>(database.createSavedQuery(
        uuid(901, 2), "Collection query", 1,
        "{\"collectionId\":\"" + collectionId + "\",\"draft\":{}}", 99));
    static_cast<void>(database.createSavedQuery(
        uuid(901, 3), "All images query", 1,
        R"({"collectionId":null,"draft":{}})", 99));
    const Json::Value deletedCollection = parse(service.deleteCollectionJson(
        "{\"schemaVersion\":1,\"id\":\"" + collectionId + "\"}"));
    require(deletedCollection["collectionId"].asString() == collectionId &&
                deletedCollection["removedImageCount"].asUInt64() == 1 &&
                deletedCollection["deletedSavedQueryCount"].asUInt64() == 1 &&
                deletedCollection["deletedImageCount"].asUInt64() == 0 &&
                database.imageExists(firstImage) &&
                database.listCollections().size() == 1 &&
                database.listSavedQueries().size() == 1 &&
                database.listSavedQueries()[0].name == "All images query",
            "collection delete DTO or non-destructive semantics is incorrect");
    requireThrows(
        [&] {
          static_cast<void>(service.createCollectionJson(
              R"({"schemaVersion":1,"id":"018f0000-0000-6000-8000-000000000001","name":"bad","createdAt":91})"));
        },
        "UUIDv7");

    const Json::Value firstPage = parse(service.queryImagesJson(queryRequest(1)));
    require(firstPage["items"].size() == 1 &&
                firstPage["totalCount"].asUInt64() == 2 &&
                firstPage["items"][0]["imageId"].asString() == firstImage &&
                firstPage["items"][0]["path"].asString() ==
                    "/pictures/alpha.png" &&
                firstPage["items"][0]["createdAt"].isNull() &&
                firstPage["items"][0]["mimeType"].asString() == "image/png" &&
                firstPage["items"][0]["importedAt"].asInt64() == 100 &&
                firstPage["nextCursor"].isString() &&
                firstPage["snapshot"]["imageId"].asInt64() > 0,
            "first service query page is incorrect");
    const std::string cursor = firstPage["nextCursor"].asString();
    require(cursor.find('=') == std::string::npos,
            "cursor was not emitted as unpadded base64url");
    const Json::Value secondPage =
        parse(service.queryImagesJson(queryRequest(1, cursor)));
    require(secondPage["items"].size() == 1 &&
                !secondPage.isMember("totalCount") &&
                secondPage["items"][0]["imageId"].asString() == secondImage &&
                secondPage["nextCursor"].isNull(),
            "second service query page is incorrect");

    requireThrows(
        [&] { static_cast<void>(service.queryImagesJson(queryRequest(2, cursor))); },
        "does not match normalized query");
    std::string damagedCursor = cursor;
    damagedCursor.back() = damagedCursor.back() == 'A' ? 'B' : 'A';
    requireThrows(
        [&] { static_cast<void>(service.queryImagesJson(queryRequest(1, damagedCursor))); },
        "cursor");
    requireThrows(
        [&] {
          static_cast<void>(service.queryImagesJson(
              R"({"schemaVersion":2,"query":{"sort":{"field":"filename","direction":"asc"},"limit":1}})"));
        },
        "supported version 1");
    requireThrows(
        [&] {
          static_cast<void>(service.queryImagesJson(
              R"({"schemaVersion":1,"query":{"unsupported":true,"sort":{"field":"filename","direction":"asc"},"limit":1}})"));
        },
        "unknown field");
    const auto colorRequest = [](std::string_view filter) {
      return std::string(R"({"schemaVersion":1,"query":{"sort":{"field":"filename","direction":"asc"},"limit":1,"colorSimilarity":)") +
             std::string(filter) + "}}";
    };
    const auto groupedColorRequest = [](std::string_view filter) {
      return std::string(R"({"schemaVersion":1,"query":{"sort":{"field":"colorWeight","direction":"desc"},"limit":1,"colors":)") +
          std::string(filter) + "}}";
    };
    const auto groupedColor = tagger::service::parseImageQueryRequestJson(groupedColorRequest(
        R"({"all":[{"bucket":0},{"rgb":255,"tolerance":0.2}],"none":[{"bucket":4}]})"));
    require(groupedColor.query.colors.all.size() == 2 &&
                groupedColor.query.colors.none.size() == 1 &&
                groupedColor.query.sortField == tagger::catalog::CatalogSortField::colorWeight,
            "grouped color query was not parsed correctly");
    auto changedColor = groupedColor.query;
    std::reverse(changedColor.colors.all.begin(), changedColor.colors.all.end());
    require(tagger::service::imageQueryHash(changedColor) == tagger::service::imageQueryHash(groupedColor.query),
            "color group hash depends on term order");
    changedColor.colors.any = changedColor.colors.all;
    changedColor.colors.all.clear();
    require(tagger::service::imageQueryHash(changedColor) != tagger::service::imageQueryHash(groupedColor.query),
            "color group hash ignores boolean operator");
    for (const auto invalidColors : {R"({"all":null})", R"({"all":[{"bucket":13}]})",
             R"({"all":[{"rgb":1.5,"tolerance":0.1}]})", R"({"all":[{"rgb":1,"tolerance":-1}]})",
             R"({"all":[{"bucket":0,"rgb":1}]})", R"({"all":[{}]})", R"({"all":[{"rgb":1}]})"}) {
      bool rejected = false;
      try { static_cast<void>(tagger::service::parseImageQueryRequestJson(groupedColorRequest(invalidColors))); }
      catch (const std::invalid_argument&) { rejected = true; }
      require(rejected, "invalid grouped color query was accepted");
    }
    const auto parsedColor = tagger::service::parseImageQueryRequestJson(
        colorRequest(R"({"rgb":255,"tolerance":0.1})"));
    require(parsedColor.query.colorSimilarity &&
                parsedColor.query.colorSimilarity->rgb == 255 &&
                parsedColor.query.colorSimilarity->tolerance == 0.1,
            "custom color query did not preserve RGB and tolerance");
    for (const std::string_view filter : {
             R"({"rgb":-1,"tolerance":0.1})",
             R"({"rgb":16777216,"tolerance":0.1})",
             R"({"rgb":18446744073709551615,"tolerance":0.1})",
             R"({"rgb":1.5,"tolerance":0.1})",
             R"({"rgb":"#ff0000","tolerance":0.1})",
             R"({"rgb":255,"tolerance":-0.1})",
             R"({"rgb":255,"tolerance":1.1})",
             R"({"rgb":255,"tolerance":true})",
             R"({"rgb":255})", R"(null)"}) {
      requireThrows(
          [&] {
            static_cast<void>(service.queryImagesJson(colorRequest(filter)));
          },
          "colorSimilarity");
    }

    const Json::Value tags = parse(service.searchTagsJson(
        R"({"schemaVersion":1,"query":"  GENERAL_A ","limit":10})"));
    require(tags["schemaVersion"].asInt() == 1 && tags["tags"].size() == 1 &&
                tags["tags"][0]["tagId"].asString() ==
                    tagIdentity.tagUuids[0] &&
                tags["tags"][0]["name"].asString() == "General_A" &&
                tags["tags"][0]["category"].asInt() == 0 &&
                tags["tags"][0]["sourceCount"].asUInt64() == 10,
            "tag search DTO or normalization is incorrect");
    const Json::Value tagsByNames = parse(service.searchTagsJson(
        R"({"schemaVersion":1,"names":["  CHARACTER_A ","general_a","missing"],"limit":10})"));
    require(tagsByNames["tags"].size() == 2 &&
                tagsByNames["tags"][0]["tagId"].asString() ==
                    tagIdentity.tagUuids[1] &&
                tagsByNames["tags"][1]["tagId"].asString() ==
                    tagIdentity.tagUuids[0],
            "tag search by names did not preserve requested priority");
    const Json::Value mergedTags = parse(service.searchTagsJson(
        R"({"schemaVersion":1,"query":"general_a","names":["character_a","general_a"],"limit":10})"));
    require(mergedTags["tags"].size() == 2 &&
                mergedTags["tags"][0]["tagId"].asString() ==
                    tagIdentity.tagUuids[0] &&
                mergedTags["tags"][1]["tagId"].asString() ==
                    tagIdentity.tagUuids[1],
            "combined query + names tag search did not deduplicate cleanly");
    requireThrows(
        [&] {
          static_cast<void>(service.searchTagsJson(
              R"({"schemaVersion":1,"names":[],"limit":10})"));
        },
        "1 to 100");
    requireThrows(
        [&] {
          static_cast<void>(service.searchTagsJson(
              R"({"schemaVersion":1,"limit":10})"));
        },
        "query or names");
    requireThrows(
        [&] {
          static_cast<void>(service.searchTagsJson(
              R"({"schemaVersion":1,"query":"  ","limit":10})"));
        },
        "must not be empty");
    requireThrows(
        [&] {
          static_cast<void>(service.searchTagsJson(
              R"({"schemaVersion":1,"query":"a","limit":0})"));
        },
        "within [1, 100]");
    requireThrows(
        [&] {
          static_cast<void>(service.searchTagsJson(
              R"({"schemaVersion":1,"query":"a","limit":101})"));
        },
        "within [1, 100]");
    requireThrows(
        [&] {
          static_cast<void>(service.searchTagsJson(
              R"({"schemaVersion":1,"query":"a","limit":10,"extra":true})"));
        },
        "unknown field");

    const Json::Value imageTags = parse(service.getImageTagsJson(
        "{\"schemaVersion\":1,\"imageId\":\"" + firstImage + "\"}"));
    const std::string imageTagsJson = service.getImageTagsJson(
        "{\"schemaVersion\":1,\"imageId\":\"" + firstImage + "\"}");
    require(imageTags["schemaVersion"].asInt() == 1 &&
                imageTags["imageId"].asString() == firstImage &&
                imageTags["pixelFormat"].asString() == "RGB24" &&
                imageTags["collections"].size() == 1 &&
                imageTags["collections"][0]["id"].asString() ==
                    retainedCollectionId &&
                imageTags["collections"][0]["name"].asString() == "Retained" &&
                imageTags["effectiveTags"].size() == 1 &&
                imageTags["effectiveTags"][0]["tagId"].asString() ==
                    tagIdentity.tagUuids[0] &&
                imageTags["effectiveTags"][0]["confidence"].isNull() &&
                imageTags["effectiveTags"][0]["source"].asString() == "manual" &&
                imageTags["manualDecisions"].size() == 2 &&
                imageTags["manualDecisions"][0]["state"].asString() ==
                    "accepted" &&
                imageTags["manualDecisions"][1]["state"].asString() ==
                    "rejected" &&
                imageTagsJson.find("/pictures") == std::string::npos &&
                imageTagsJson.find("path") == std::string::npos,
            "image tags DTO leaked a path or lost catalog/effective/manual semantics");
    const Json::Value imageTagsBatch = parse(service.getImageTagsBatchJson(
        "{\"schemaVersion\":1,\"imageIds\":[\"" + secondImage +
        "\",\"" + firstImage + "\"]}"));
    require(imageTagsBatch["items"].size() == 2 &&
                imageTagsBatch["items"][0]["imageId"].asString() ==
                    secondImage &&
                imageTagsBatch["items"][0]["effectiveTags"].empty() &&
                imageTagsBatch["items"][1]["imageId"].asString() ==
                    firstImage &&
                imageTagsBatch["items"][1]["effectiveTags"].size() == 1,
            "batch image tags DTO did not preserve input order or semantics");
    requireThrows(
        [&] {
          static_cast<void>(service.getImageTagsBatchJson(
              "{\"schemaVersion\":1,\"imageIds\":[\"" + firstImage +
              "\",\"" + firstImage + "\"]}"));
        },
        "unique");
    requireThrows(
        [&] {
          static_cast<void>(service.getImageTagsJson(
              "{\"schemaVersion\":1,\"imageId\":\"" + firstImage +
              "\",\"extra\":true}"));
        },
        "unknown field");
    requireThrows(
        [&] {
          static_cast<void>(service.getImageTagsJson(
              R"({"schemaVersion":1,"imageId":"not-a-uuid"})"));
        },
        "UUIDv7");

    tagger::catalog::CatalogImageQuery hashA;
    hashA.tags.all = {uuid(2000, 1), uuid(2000, 2)};
    hashA.availability = {"missing", "available"};
    tagger::catalog::CatalogImageQuery hashB = hashA;
    std::reverse(hashB.tags.all.begin(), hashB.tags.all.end());
    std::reverse(hashB.availability.begin(), hashB.availability.end());
    require(tagger::service::imageQueryHash(hashA) ==
                tagger::service::imageQueryHash(hashB),
            "query hash depends on set-like filter ordering");
    hashA.colorSimilarity =
        tagger::catalog::ColorSimilarityFilter{0x336699, 0.1};
    tagger::catalog::CatalogQueryCursor colorCursor;
    colorCursor.snapshotImportedAt = 100;
    colorCursor.snapshotImageId = 2;
    colorCursor.integerSortValue = 100;
    colorCursor.imageId = 1;
    const std::string encodedColorCursor =
        tagger::service::encodeImageQueryCursor(hashA, colorCursor);
    require(tagger::service::decodeImageQueryCursor(hashA, encodedColorCursor)
                .imageId == colorCursor.imageId,
            "color query cursor did not round trip");
    hashB = hashA;
    hashB.colorSimilarity->tolerance = 0.2;
    requireThrows(
        [&] {
          static_cast<void>(tagger::service::decodeImageQueryCursor(
              hashB, encodedColorCursor));
        },
        "does not match normalized query");
    hashB = hashA;
    hashB.colorSimilarity->rgb = 0x112233;
    requireThrows(
        [&] {
          static_cast<void>(tagger::service::decodeImageQueryCursor(
              hashB, encodedColorCursor));
        },
        "does not match normalized query");

    const std::string duplicateId = uuid(2500, 1);
    const Json::Value duplicate = parse(service.createDuplicateGroupJson(
        "{\"schemaVersion\":1,\"id\":\"" + duplicateId +
        "\",\"algorithm\":\"phash-ssim\",\"algorithmVersion\":1,"
        "\"members\":[{\"imageId\":\"" + firstImage +
        "\",\"distance\":0.0},{\"imageId\":\"" + secondImage +
        R"(","distance":0.2}],"createdAt":450})"));
    require(duplicate["duplicateGroup"]["status"].asString() == "candidate" &&
                duplicate["duplicateGroup"]["members"].size() == 2,
            "duplicate group creation DTO is incorrect");
    const Json::Value confirmed = parse(service.reviewDuplicateGroupJson(
        "{\"schemaVersion\":1,\"id\":\"" + duplicateId +
        "\",\"status\":\"confirmed\",\"canonicalImageId\":\"" +
        firstImage + R"(","updatedAt":460})"));
    require(confirmed["duplicateGroup"]["status"].asString() == "confirmed" &&
                confirmed["duplicateGroup"]["canonicalImageId"].asString() ==
                    firstImage,
            "duplicate review DTO is incorrect");
    const Json::Value duplicateList = parse(service.listDuplicateGroupsJson(
        R"({"schemaVersion":1,"status":"confirmed","limit":10})"));
    require(duplicateList["duplicateGroups"].size() == 1,
            "duplicate list DTO is incorrect");
    const Json::Value duplicateImages =
        parse(service.queryImagesJson(queryRequest(10, "", "confirmed")));
    require(duplicateImages["items"].size() == 2,
            "service duplicate status image filter is incorrect");
    const Json::Value excluded = parse(service.excludeDuplicatePairJson(
        "{\"schemaVersion\":1,\"imageIdA\":\"" + firstImage +
        "\",\"imageIdB\":\"" + secondImage +
        R"(","createdAt":470})"));
    require(excluded["excluded"].asBool(),
            "duplicate exclusion DTO is incorrect");
    requireThrows(
        [&] {
          static_cast<void>(service.reviewDuplicateGroupJson(
              "{\"schemaVersion\":1,\"id\":\"" + duplicateId +
              R"(","status":"confirmed","updatedAt":471})"));
        },
        "requires a canonical image");

    FakeThumbnailCache thumbnailCache;
    thumbnailCache.readyImage = firstImage;
    LocalService thumbnailService(database, nullptr, &thumbnailCache);
    const std::string lowPriorityThumbnailJobId = uuid(2899, 1);
    static_cast<void>(thumbnailService.createThumbnailsJson(
        "{\"schemaVersion\":1,\"id\":\"" + lowPriorityThumbnailJobId +
        "\",\"imageIds\":[\"" + firstImage +
        "\"],\"priority\":0,\"createdAt\":489}"));
    const std::string thumbnailJobId = uuid(2900, 1);
    const Json::Value thumbnailJob = parse(thumbnailService.createThumbnailsJson(
        "{\"schemaVersion\":1,\"id\":\"" + thumbnailJobId +
        "\",\"imageIds\":[\"" + firstImage +
        "\"],\"priority\":10,\"createdAt\":490}"));
    require(thumbnailJob["job"]["type"].asString() == "thumbnail" &&
                thumbnailJob["job"]["id"].asString() == thumbnailJobId &&
                thumbnailJob["job"]["priority"].asInt() == 10 &&
                thumbnailJob["job"]["payload"]["imageCount"].asUInt() == 1 &&
                !thumbnailJob["job"]["payload"].isMember("imageIds"),
            "thumbnail job DTO leaked or omitted internal payload data");
    const std::string qualityThumbnailJobId = uuid(2901, 2);
    const Json::Value qualityThumbnailJob = parse(thumbnailService.createThumbnailsJson(
        "{\"schemaVersion\":1,\"id\":\"" + qualityThumbnailJobId +
        "\",\"imageIds\":[\"" + firstImage +
        "\"],\"priority\":10,\"profile\":\"quality\",\"createdAt\":490}"));
    const auto storedQualityThumbnailJob = database.findJob(qualityThumbnailJobId);
    require(qualityThumbnailJob["job"]["id"].asString() == qualityThumbnailJobId &&
                storedQualityThumbnailJob &&
                storedQualityThumbnailJob->payloadJson.find("\"profile\":\"quality\"") !=
                    std::string::npos,
            "thumbnail jobs with different profiles were incorrectly deduplicated");
    const Json::Value thumbnails = parse(thumbnailService.fetchThumbnailsJson(
        "{\"schemaVersion\":1,\"imageIds\":[\"" + firstImage +
        "\",\"" + secondImage + "\"]}"));
    require(thumbnails["items"].size() == 2 &&
                thumbnails["items"][0]["ready"].asBool() &&
                thumbnails["items"][0]["base64"].asString() == "/9j/" &&
                !thumbnails["items"][1]["ready"].asBool() &&
                thumbnailCache.createCalls == 0,
            "thumbnail fetch DTO or no-generation contract is incorrect");
    const Json::Value qualityThumbnails = parse(thumbnailService.fetchThumbnailsJson(
        "{\"schemaVersion\":1,\"imageIds\":[\"" + firstImage +
        "\"],\"profile\":\"quality\"}"));
    require(qualityThumbnails["items"][0]["ready"].asBool() &&
                thumbnailCache.lastReadProfile ==
                    tagger::service::ThumbnailProfile::quality,
            "thumbnail fetch profile was not forwarded to the cache");
    requireThrows(
        [&] {
          static_cast<void>(thumbnailService.fetchThumbnailsJson(
              "{\"schemaVersion\":1,\"imageIds\":[\"" + firstImage +
              "\"],\"profile\":\"ultra\"}"));
        },
        "profile");
    database.cancelJob(lowPriorityThumbnailJobId, 491);
    database.cancelJob(thumbnailJobId, 491);
    database.cancelJob(qualityThumbnailJobId, 491);

    const std::string physicalImageId = uuid(2950, 1);
    const std::string physicalAssetId = uuid(2950, 2);
    const fs::path physicalFile = fs::absolute(root / "physical-delete.png");
    write(physicalFile, "physical delete fixture");
    NewImageAsset physical =
        image(physicalImageId, physicalAssetId, "physical-delete.png", 492);
    physical.providerAssetId = physicalFile.generic_string();
    physical.normalizedPath = physicalFile;
    physical.fileSize = fs::file_size(physicalFile);
    physical.modifiedAt = modifiedMilliseconds(physicalFile);
    static_cast<void>(database.addDesktopImageAsset(physical));
    const std::string previewJson = thumbnailService.fetchImagePreviewJson(
        "{\"schemaVersion\":1,\"imageId\":\"" + physicalImageId + "\"}");
    const Json::Value preview = parse(previewJson);
    require(preview["imageId"].asString() == physicalImageId &&
                preview["mimeType"].asString() == "image/jpeg" &&
                preview["base64"].asString() == "/9j/" &&
                preview["width"].asUInt() == 2 &&
                previewJson.find(physicalFile.string()) == std::string::npos,
            "image preview DTO is incomplete or leaked a path");
    const Json::Value original = parse(thumbnailService.resolveImageOriginalJson(
        "{\"schemaVersion\":1,\"imageId\":\"" + physicalImageId + "\"}"));
    require(original["imageId"].asString() == physicalImageId &&
                original["path"].asString() ==
                    tagger::core::pathToPortableUtf8(physicalFile) &&
                original["fileSize"].asUInt64() == fs::file_size(physicalFile),
            "internal original image resolution is incomplete");
    const Json::Value availOk = parse(thumbnailService.checkImageAvailabilityJson(
        "{\"schemaVersion\":1,\"imageIds\":[\"" + physicalImageId + "\"]}"));
    require(availOk["items"].size() == 1 &&
                availOk["items"][0]["imageId"].asString() == physicalImageId &&
                availOk["items"][0]["availability"].asString() == "available",
            "availability check did not report existing file as available");
    const fs::path tempMoved = root / "physical-delete-moved.png";
    fs::rename(physicalFile, tempMoved);
    const Json::Value availMissing = parse(thumbnailService.checkImageAvailabilityJson(
        "{\"schemaVersion\":1,\"imageIds\":[\"" + physicalImageId + "\"]}"));
    require(availMissing["items"].size() == 1 &&
                availMissing["items"][0]["availability"].asString() == "missing",
            "availability check did not detect missing original file");
    fs::rename(tempMoved, physicalFile);
    const Json::Value availRestored = parse(thumbnailService.checkImageAvailabilityJson(
        "{\"schemaVersion\":1,\"imageIds\":[\"" + physicalImageId + "\"]}"));
    require(availRestored["items"].size() == 1 &&
                availRestored["items"][0]["availability"].asString() == "available",
            "availability check did not restore available status after file returned");
    const fs::path backupSnapshot = fs::absolute(root / "snapshot-backup.sqlite3");
    const Json::Value backupResponse = parse(thumbnailService.backupCatalogJson(
        "{\"schemaVersion\":1,\"destination\":\"" +
        tagger::core::pathToPortableUtf8(backupSnapshot) + "\"}"));
    require(fs::exists(backupSnapshot) &&
                backupResponse["schemaVersionDb"].asInt() == 10 &&
                backupResponse["fileSize"].asUInt64() > 0 &&
                backupResponse["imageCount"].asUInt64() >= 1,
            "catalog backup snapshot response is incomplete");
    {
      auto restoredDb = CatalogDatabase::open(backupSnapshot);
      tagger::catalog::CatalogImageQuery countQuery;
      countQuery.limit = 1;
      require(restoredDb.schemaVersion() == 10 &&
                  restoredDb.queryImages(countQuery).totalCount.value_or(0) ==
                      backupResponse["imageCount"].asUInt64(),
              "catalog backup snapshot cannot be opened or lost records");
    }
    requireThrows(
        [&] {
          static_cast<void>(thumbnailService.backupCatalogJson(
              "{\"schemaVersion\":1,\"destination\":\"" +
              tagger::core::pathToPortableUtf8(backupSnapshot) + "\"}"));
        },
        "already exists");
    // Preserve an existing caption unless a non-empty replacement is explicitly requested.
    {
      auto caption = physicalFile;
      caption.replace_extension(".txt");
      write(caption, "handwritten caption");
      const auto contents = [&] {
        std::ifstream in(caption, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
      };
      const auto params = "{\"schemaVersion\":1,\"imageIds\":[\"" + physicalImageId + "\"]";
      const auto guarded = parse(thumbnailService.exportTagSidecarsJson(
          params + ",\"prefixTags\":[\"replacement\"]}"));
      require(guarded["skippedCount"].asInt() == 1 && contents() == "handwritten caption",
              "caption export without overwrite changed the existing file");
      const auto empty = parse(thumbnailService.exportTagSidecarsJson(
          params + ",\"overwrite\":true}"));
      require(empty["skippedCount"].asInt() == 1 && contents() == "handwritten caption",
              "empty caption export truncated the existing file");
      const auto replaced = parse(thumbnailService.exportTagSidecarsJson(
          params + ",\"overwrite\":true,\"prefixTags\":[\"replacement\"]}"));
      require(replaced["exportedCount"].asInt() == 1 && contents() == "replacement",
              "explicit non-empty caption replacement failed");

      const auto variantId = uuid(2950, 4);
      auto variantPath = physicalFile;
      variantPath.replace_extension(".jpg");
      write(variantPath, "same stem fixture");
      auto variant = image(variantId, uuid(2950, 5), "physical-delete.jpg", 492);
      variant.providerAssetId = variantPath.generic_string();
      variant.normalizedPath = variantPath;
      static_cast<void>(database.addDesktopImageAsset(variant));
      const auto conflict = parse(thumbnailService.exportTagSidecarsJson(
          "{\"schemaVersion\":1,\"imageIds\":[\"" + physicalImageId + "\",\"" + variantId +
          "\"],\"overwrite\":true,\"prefixTags\":[\"collision\"]}"));
      require(conflict["failedCount"].asInt() == 2 &&
                  conflict["failures"][0]["code"].asString() == "ambiguous_target" &&
                  conflict["failures"][1]["code"].asString() == "ambiguous_target" &&
                  contents() == "replacement",
              "two images sharing a caption path must not write it");
      database.deleteDesktopImageRecord(variantId, variant.assetUuid);
    }

#ifndef _WIN32
    // '\\' in a POSIX filename is not a directory boundary.
    {
      const auto literalId = uuid(2950, 6);
      const auto literalPath = fs::absolute(root / "photos\\trip.png");
      auto literal = image(literalId, uuid(2950, 7), "photos\\trip.png", 492);
      literal.providerAssetId = literalPath.generic_string();
      literal.normalizedPath = literalPath;
      static_cast<void>(database.addDesktopImageAsset(literal));
      const auto result = database.relinkPathPrefix((root / "photos").generic_string(),
          (root / "moved").generic_string(), false, false, 492, 10);
      const auto unchanged = database.findDesktopImageAsset(literalId);
      require(result.matchedCount == 0 && result.updatedCount == 0 && unchanged &&
                  unchanged->normalizedPath == literalPath,
              "relink treated a literal POSIX backslash as a path separator");
      database.deleteDesktopImageRecord(literalId, literal.assetUuid);
    }
#endif

    // Phase 2 Slice 2.3: root-folder path prefix relink (dry-run preview & apply).
    {
      const fs::path movedDir = fs::absolute(root / "relinked-root");
      fs::create_directories(movedDir);
      const fs::path movedFile = movedDir / physicalFile.filename();
      fs::rename(physicalFile, movedFile);
      const Json::Value dryRunResp = parse(thumbnailService.relinkPathPrefixJson(
          "{\"schemaVersion\":1,\"oldPrefix\":\"" +
          tagger::core::pathToPortableUtf8(physicalFile.parent_path()) +
          "\",\"newPrefix\":\"" + tagger::core::pathToPortableUtf8(movedDir) +
          "\",\"dryRun\":true,\"verifyDisk\":true}"));
      require(dryRunResp["dryRun"].asBool() &&
                  dryRunResp["matchedCount"].asUInt64() >= 1 &&
                  dryRunResp["updatedCount"].asUInt64() == 0 &&
                  dryRunResp["existingTargetCount"].asUInt64() >= 1,
              "catalog.relinkPrefix dry-run preview mismatch");

      const Json::Value applyResp = parse(thumbnailService.relinkPathPrefixJson(
          "{\"schemaVersion\":1,\"oldPrefix\":\"" +
          tagger::core::pathToPortableUtf8(physicalFile.parent_path()) +
          "\",\"newPrefix\":\"" + tagger::core::pathToPortableUtf8(movedDir) +
          "\",\"dryRun\":false,\"verifyDisk\":true}"));
      require(!applyResp["dryRun"].asBool() &&
                  applyResp["updatedCount"].asUInt64() >= 1,
              "catalog.relinkPrefix apply did not update asset path");

      const auto relinkedAsset = database.findDesktopImageAsset(physicalImageId);
      require(relinkedAsset && relinkedAsset->normalizedPath == movedFile.lexically_normal(),
              "relinked asset path was not persisted");

      // Relink back so subsequent physical-file tests continue cleanly.
      fs::rename(movedFile, physicalFile);
      const Json::Value revertResp = parse(thumbnailService.relinkPathPrefixJson(
          "{\"schemaVersion\":1,\"oldPrefix\":\"" +
          tagger::core::pathToPortableUtf8(movedDir) +
          "\",\"newPrefix\":\"" +
          tagger::core::pathToPortableUtf8(physicalFile.parent_path()) +
          "\",\"dryRun\":false,\"verifyDisk\":true}"));
      require(revertResp["updatedCount"].asUInt64() >= 1,
              "catalog.relinkPrefix revert failed");
    }
    const fs::path copyDestination = fs::absolute(root / "copied-files");
    fs::create_directories(copyDestination);
    const Json::Value copied = parse(thumbnailService.copyOriginalImagesJson(
        "{\"schemaVersion\":1,\"imageIds\":[\"" + physicalImageId +
        "\"],\"destination\":\"" + copyDestination.generic_string() + "\"}"));
    const Json::Value copiedAgain = parse(thumbnailService.copyOriginalImagesJson(
        "{\"schemaVersion\":1,\"imageIds\":[\"" + physicalImageId +
        "\"],\"destination\":\"" + copyDestination.generic_string() + "\"}"));
    require(copied["complete"].asBool() && copiedAgain["complete"].asBool() &&
                fs::exists(copyDestination / "physical-delete.png") &&
                fs::exists(copyDestination / "physical-delete (1).png"),
            "original file copy did not preserve both colliding files");
    requireThrows(
        [&] {
          static_cast<void>(thumbnailService.deleteOriginalImagesJson(
              "{\"schemaVersion\":1,\"imageIds\":[\"" + physicalImageId +
              "\"],\"confirmation\":\"wrong\"}"));
        },
        "confirmation is invalid");
    const std::string physicalThumbnailJobId = uuid(2950, 3);
    static_cast<void>(thumbnailService.createThumbnailsJson(
        "{\"schemaVersion\":1,\"id\":\"" + physicalThumbnailJobId +
        "\",\"imageIds\":[\"" + physicalImageId +
        "\"],\"createdAt\":493}"));
    requireThrows(
        [&] {
          static_cast<void>(thumbnailService.deleteOriginalImagesJson(
              "{\"schemaVersion\":1,\"imageIds\":[\"" + physicalImageId +
              "\"],\"confirmation\":\"deleteOriginalFiles\"}"));
        },
        "active image job");
    database.cancelJob(physicalThumbnailJobId, 494);
    const Json::Value physicalDeletion = parse(
        thumbnailService.deleteOriginalImagesJson(
            "{\"schemaVersion\":1,\"imageIds\":[\"" + physicalImageId +
            "\"],\"confirmation\":\"deleteOriginalFiles\"}"));
    require(physicalDeletion["complete"].asBool() &&
                physicalDeletion["requestedImageCount"].asUInt64() == 1 &&
                physicalDeletion["deletedFileCount"].asUInt64() == 1 &&
                physicalDeletion["deletedImageCount"].asUInt64() == 1 &&
                physicalDeletion["failedImageCount"].asUInt64() == 0 &&
                physicalDeletion["failures"].empty() &&
                !fs::exists(physicalFile) &&
                !database.imageExists(physicalImageId) &&
                thumbnailCache.eraseCalls == 1,
            "physical deletion did not remove the file, catalog graph, and cache");

    const std::string changedImageId = uuid(2951, 1);
    const fs::path changedFile = fs::absolute(root / "changed-delete.png");
    write(changedFile, "original");
    NewImageAsset changed =
        image(changedImageId, uuid(2951, 2), "changed-delete.png", 495);
    changed.providerAssetId = changedFile.generic_string();
    changed.normalizedPath = changedFile;
    changed.fileSize = fs::file_size(changedFile);
    changed.modifiedAt = modifiedMilliseconds(changedFile);
    static_cast<void>(database.addDesktopImageAsset(changed));
    write(changedFile, "changed after import");
    const std::string unchangedImageId = uuid(2952, 1);
    const fs::path unchangedFile = fs::absolute(root / "unchanged-delete.png");
    write(unchangedFile, "unchanged");
    NewImageAsset unchanged =
        image(unchangedImageId, uuid(2952, 2), "unchanged-delete.png", 496);
    unchanged.providerAssetId = unchangedFile.generic_string();
    unchanged.normalizedPath = unchangedFile;
    unchanged.fileSize = fs::file_size(unchangedFile);
    unchanged.modifiedAt = modifiedMilliseconds(unchangedFile);
    static_cast<void>(database.addDesktopImageAsset(unchanged));
    requireThrows(
        [&] {
          static_cast<void>(thumbnailService.deleteOriginalImagesJson(
              "{\"schemaVersion\":1,\"imageIds\":[\"" + unchangedImageId +
              "\",\"" + changedImageId +
              "\"],\"confirmation\":\"deleteOriginalFiles\"}"));
        },
        "unchanged regular desktop file");
    require(fs::exists(changedFile) && database.imageExists(changedImageId) &&
                fs::exists(unchangedFile) && database.imageExists(unchangedImageId),
            "physical deletion preflight produced a partial batch deletion");

    const std::string jobId = uuid(3000, 1);
    const Json::Value created = parse(service.createJobJson(
        "{\"schemaVersion\":1,\"id\":\"" + jobId +
        R"(","type":"scan","priority":5,"total":2,"payloadVersion":1,"payload":{"root":"/pictures"},"createdAt":500})"));
    require(created["job"]["id"].asString() == jobId &&
                created["job"]["status"].asString() == "queued" &&
                created["job"]["payload"]["root"].asString() == "/pictures",
            "job creation DTO is incorrect");

    const Json::Value claimed = parse(service.claimNextJobJson(
        R"({"schemaVersion":1,"startedAt":510})"));
    require(claimed["job"]["status"].asString() == "running",
            "job claim DTO is incorrect");
    const Json::Value progressed = parse(service.updateJobJson(
        "{\"schemaVersion\":1,\"id\":\"" + jobId +
        R"(","action":"progress","at":520,"completed":1,"total":2})"));
    require(progressed["job"]["completed"].asUInt64() == 1,
            "job progress DTO is incorrect");
    const Json::Value succeeded = parse(service.updateJobJson(
        "{\"schemaVersion\":1,\"id\":\"" + jobId +
        R"(","action":"succeed","at":530})"));
    require(succeeded["job"]["status"].asString() == "succeeded" &&
                succeeded["job"]["completed"].asUInt64() == 2,
            "job success DTO is incorrect");
    const Json::Value listed = parse(service.listJobsJson(
        R"({"schemaVersion":1,"status":"succeeded","limit":10})"));
    require(listed["jobs"].size() == 1 &&
                listed["jobs"][0]["id"].asString() == jobId,
            "job list DTO is incorrect");
    requireThrows(
        [&] {
          static_cast<void>(service.updateJobJson(
              "{\"schemaVersion\":1,\"id\":\"" + jobId +
              R"(","action":"unknown","at":540})"));
        },
        "action is invalid");
    requireThrows(
        [&] {
          static_cast<void>(service.updateJobJson(
              "{\"schemaVersion\":1,\"id\":\"" + jobId +
              R"(","action":"retry","at":541,"total":9})"));
        },
        "unexpected field");
    }

    fs::remove_all(root);
    std::cout << "local_service_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::error_code ignored;
    fs::remove_all(root, ignored);
    std::cerr << "local_service_test failed: " << error.what() << '\n';
    return 1;
  }
}
