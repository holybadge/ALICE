#include "tagger/transport/ndjson_rpc.hpp"

#include <json/json.h>

#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <mutex>
#include <optional>
#include <sstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "tagger/catalog/catalog_database.hpp"
#include "tagger/core/uuid.hpp"
#include "tagger/service/local_service.hpp"
#include "tagger/service/thumbnail_cache.hpp"

namespace {
namespace fs = std::filesystem;

void require(bool condition, std::string_view message) {
  if (!condition)
    throw std::runtime_error(std::string(message));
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

std::string request(std::string_view id, std::string_view method, std::string_view params) {
  return "{\"v\":1,\"id\":\"" + std::string(id) + "\",\"method\":\"" + std::string(method) +
         "\",\"params\":" + std::string(params) + "}";
}

void requireError(const tagger::transport::NdjsonRpcDispatcher& dispatcher, std::string_view frame,
                  std::string_view code, bool nullId = false) {
  const Json::Value response = parse(dispatcher.dispatchLine(frame));
  require(response["v"].asInt() == 1 && !response["ok"].asBool() &&
            response["error"]["code"].asString() == code &&
            !response["error"]["retryable"].asBool(),
          "error response envelope is incorrect");
  if (nullId)
    require(response["id"].isNull(), "invalid ID must not be echoed");
}

struct EmptyCache final : tagger::service::ThumbnailCache {
  using Asset = tagger::catalog::DesktopImageAssetReference;
  using Profile = tagger::service::ThumbnailProfile;
  std::optional<tagger::service::CachedThumbnail> read(const Asset&, Profile) const override {
    return std::nullopt;
  }
  void create(const Asset&, Profile) const override {}
  tagger::service::RenderedPreview renderPreview(const Asset&) const override { return {}; }
  void erase(const Asset&) const noexcept override {}
};

void checkWindowsMlDispatch(tagger::catalog::CatalogDatabase& database) {
  using namespace std::chrono_literals;
  std::promise<void> started;
  std::promise<void> thumbnailReturned;
  auto installing = started.get_future();
  auto thumbnail = thumbnailReturned.get_future();
  tagger::service::WindowsMlRuntimeHost host;
  host.installProviders = [&] {
    started.set_value();
    if (thumbnail.wait_for(5s) != std::future_status::ready)
      throw std::runtime_error("installation blocked thumbnails");
    return tagger::inference::WindowsMlStatus{};
  };
  host.inspectStatus = []() -> tagger::inference::WindowsMlStatus {
    throw std::runtime_error("simulated catalog failure");
  };
  EmptyCache cache;
  tagger::service::LocalService service(database, nullptr, &cache, nullptr, {}, {}, {}, host);
  tagger::transport::NdjsonRpcDispatcher dispatcher(service);
  std::istringstream input(
      request(uuid(1, 1), "inference.windowsMl.installProviders", "{}") + "\n" +
      request(uuid(1, 2), "inference.windowsMl.status", "{}") + "\n" +
      request(uuid(1, 3), "images.query",
              R"({"schemaVersion":1,"query":{"sort":{"field":"filename","direction":"asc"},"limit":10}})") + "\n" +
      request(uuid(1, 4), "thumbnails.fetch",
              "{\"schemaVersion\":1,\"imageIds\":[\"" + uuid(1, 5) + "\"]}") + "\n");
  std::mutex mutex;
  std::vector<Json::Value> replies;
  dispatcher.dispatchStream(input, [&](std::string_view frame) {
    const auto reply = parse(frame);
    std::lock_guard lock(mutex);
    replies.push_back(reply);
    if (reply["id"].asString() == uuid(1, 4)) thumbnailReturned.set_value();
  }, [&] { installing.wait_for(5s); });
  require(replies.size() == 4 && replies[0]["id"] == uuid(1, 3) &&
              replies[0]["ok"].asBool() && replies[1]["id"] == uuid(1, 4) &&
              replies[1]["ok"].asBool() && replies[2]["id"] == uuid(1, 1) &&
              replies[2]["ok"].asBool() && replies[3]["id"] == uuid(1, 2) &&
              replies[3]["error"]["code"] == "service_error",
          "gallery and thumbnails must complete before ordered Windows ML replies at EOF");
}

}  // namespace

int main() {
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path root = fs::temp_directory_path() / ("tagger-ndjson-rpc-" + std::to_string(nonce));
  try {
    fs::create_directories(root);
    {
    auto database = tagger::catalog::CatalogDatabase::open(fs::absolute(root / "catalog.sqlite3"));
    checkWindowsMlDispatch(database);
    const fs::path modelRoot = fs::absolute(root / "models");
    const fs::path manifest = fs::absolute(root / "source/manifest.json");
    fs::create_directories(manifest.parent_path());
    std::ofstream(manifest) << "{}";
    tagger::service::LocalService service(database, nullptr, nullptr, nullptr,
                                          modelRoot);
    tagger::transport::NdjsonRpcDispatcher dispatcher(service, 4096);

    const std::string healthId = uuid(1000, 1);
    const Json::Value health = parse(dispatcher.dispatchLine(request(healthId, "health", "{}")));
    require(health["ok"].asBool() && health["id"].asString() == healthId &&
              health["result"]["status"].asString() == "ok" &&
              health["result"]["capabilities"].size() == 4 &&
              health["result"]["capabilities"][1].asString() ==
                  "embeddings.semantic.v1" &&
              health["result"]["capabilities"][3].asString() ==
                  "models.install.v1",
            "health dispatch is incorrect");
    const Json::Value models = parse(dispatcher.dispatchLine(
        request(uuid(1000, 9), "models.list", "{}")));
    require(models["ok"].asBool() && models["result"]["models"].empty(),
            "empty model registry dispatch is incorrect");
    const Json::Value install = parse(dispatcher.dispatchLine(request(
        uuid(1000, 10), "models.install",
        "{\"schemaVersion\":1,\"id\":\"" + uuid(1000, 11) +
            "\",\"manifestPath\":\"" + manifest.generic_string() +
            "\",\"createdAt\":1000}")));
    require(install["ok"].asBool() &&
                install["result"]["job"]["type"].asString() == "modelInstall" &&
                !install["result"]["job"]["payload"].isMember("manifestPath") &&
                install.toStyledString().find(manifest.string()) == std::string::npos,
            "model install dispatch failed or exposed the manifest path");

    const std::string collectionId = uuid(1001, 2);
    const Json::Value created =
      parse(dispatcher.dispatchLine(request(uuid(1001, 3), "collections.create",
                                            "{\"schemaVersion\":1,\"id\":\"" + collectionId +
                                              "\",\"name\":\"RPC Favorites\",\"createdAt\":100}")));
    require(
      created["ok"].asBool() && created["result"]["collection"]["id"].asString() == collectionId,
      "collection dispatch is incorrect");
    const Json::Value listed =
      parse(dispatcher.dispatchLine(request(uuid(1002, 4), "collections.list", "{}")));
    require(listed["result"]["collections"].size() == 1 &&
                listed["result"]["collections"][0]["coverImageId"].isNull(),
            "sequential collection list dispatch is incorrect");
    const auto missingSeed = parse(dispatcher.dispatchLine(request(
        uuid(1002, 6), "embeddings.search",
        R"({"schemaVersion":1,"modelId":"test","modelRevision":"v1","positiveImageIds":[")" +
            uuid(1002, 7) + R"("]})")));
    require(!missingSeed["ok"].asBool() &&
                missingSeed["error"]["code"].asString() == "seed_not_indexed",
            "missing seed must have a dedicated error code");
    const Json::Value renamed = parse(dispatcher.dispatchLine(request(
        uuid(1002, 5), "collections.rename",
        "{\"schemaVersion\":1,\"id\":\"" + collectionId +
            "\",\"name\":\"RPC Renamed\",\"updatedAt\":101}")));
    require(renamed["ok"].asBool() &&
                renamed["result"]["collection"]["name"].asString() ==
                    "RPC Renamed",
            "collection rename dispatch is incorrect");
    const std::string linkedSavedQueryId = uuid(1002, 7);
    const Json::Value linkedSaved = parse(dispatcher.dispatchLine(request(
        uuid(1002, 8), "savedQueries.create",
        "{\"schemaVersion\":1,\"id\":\"" + linkedSavedQueryId +
            "\",\"name\":\"Linked query\",\"queryVersion\":1,"
            "\"query\":{\"collectionId\":\"" + collectionId +
            "\",\"draft\":{}},\"createdAt\":102}")));
    require(linkedSaved["ok"].asBool(),
            "linked saved query dispatch is incorrect");
    const Json::Value deleted = parse(dispatcher.dispatchLine(request(
        uuid(1002, 6), "collections.delete",
        "{\"schemaVersion\":1,\"id\":\"" + collectionId + "\"}")));
    require(deleted["ok"].asBool() &&
                deleted["result"]["removedImageCount"].asUInt64() == 0 &&
                deleted["result"]["deletedSavedQueryCount"].asUInt64() == 1 &&
                deleted["result"]["deletedImageCount"].asUInt64() == 0,
            "collection delete dispatch is incorrect");
    const std::string savedQueryId = uuid(1002, 9);
    const Json::Value saved = parse(dispatcher.dispatchLine(request(
        uuid(1002, 10), "savedQueries.create",
        "{\"schemaVersion\":1,\"id\":\"" + savedQueryId +
            "\",\"name\":\"RPC query\",\"queryVersion\":1,"
            "\"query\":{\"collectionId\":null,\"draft\":{}},\"createdAt\":102}")));
    const Json::Value savedList = parse(dispatcher.dispatchLine(
        request(uuid(1002, 11), "savedQueries.list", "{}")));
    require(saved["ok"].asBool() &&
                savedList["result"]["savedQueries"].size() == 1,
            "saved query create/list dispatch is incorrect");

    const Json::Value queried = parse(dispatcher.dispatchLine(request(
      uuid(1003, 5), "images.query",
      R"({"schemaVersion":1,"query":{"sort":{"field":"filename","direction":"asc"},"limit":10}})")));
    require(queried["ok"].asBool() && queried["result"]["items"].isArray(),
            "image query dispatch is incorrect");
    requireError(dispatcher,
                 request(uuid(1003, 12), "images.summaries", "{}"),
                 "invalid_params");

    const Json::Value searched = parse(dispatcher.dispatchLine(
      request(uuid(1003, 6), "tags.search", R"({"schemaVersion":1,"query":"known","limit":10})")));
    require(searched["ok"].asBool() && searched["result"]["schemaVersion"].asInt() == 1 &&
              searched["result"]["tags"].isArray(),
            "tag search dispatch is incorrect");
    requireError(
      dispatcher,
      request(uuid(1003, 7), "tags.search", R"({"schemaVersion":1,"query":" ","limit":10})"),
      "invalid_params");

    const std::string imageId = uuid(1003, 8);
    tagger::catalog::NewImageAsset asset;
    asset.imageUuid = imageId;
    asset.assetUuid = uuid(1003, 9);
    asset.providerAssetId = "/private/picture.png";
    asset.normalizedPath = "/private/picture.png";
    asset.displayName = "picture.png";
    asset.normalizedName = "picture.png";
    asset.importedAt = 100;
    static_cast<void>(database.addDesktopImageAsset(asset));
    const Json::Value imageTags = parse(dispatcher.dispatchLine(request(
      uuid(1003, 10), "images.tags.get", "{\"schemaVersion\":1,\"imageId\":\"" + imageId + "\"}")));
    require(imageTags["ok"].asBool() && imageTags["result"]["imageId"].asString() == imageId &&
              imageTags["result"]["effectiveTags"].isArray() &&
              imageTags["result"]["manualDecisions"].isArray() &&
              imageTags.toStyledString().find("/private") == std::string::npos,
            "image tags dispatch failed or leaked a path");
    const Json::Value imageTagsBatch = parse(dispatcher.dispatchLine(request(
      uuid(1003, 11), "images.tags.batchGet",
      "{\"schemaVersion\":1,\"imageIds\":[\"" + imageId + "\"]}")));
    require(imageTagsBatch["ok"].asBool() &&
                imageTagsBatch["result"]["items"].size() == 1 &&
                imageTagsBatch["result"]["items"][0]["imageId"].asString() ==
                    imageId,
            "batch image tags dispatch failed");

    const std::string jobId = uuid(1004, 6);
    const Json::Value job = parse(
      dispatcher.dispatchLine(request(uuid(1004, 7), "jobs.create",
                                      "{\"schemaVersion\":1,\"id\":\"" + jobId +
                                        "\",\"type\":\"scan\",\"priority\":1,\"total\":0,"
                                        "\"payloadVersion\":1,\"payload\":{},\"createdAt\":200}")));
    require(job["ok"].asBool() && job["result"]["job"]["id"].asString() == jobId,
            "job dispatch is incorrect");

    requireError(dispatcher, request(uuid(1010, 1), "missing", "{}"), "method_not_found");
    requireError(dispatcher,
                 "{\"v\":2,\"id\":\"" + uuid(1010, 2) + "\",\"method\":\"health\",\"params\":{}}",
                 "invalid_request");
    requireError(dispatcher, request("not-a-uuid", "health", "{}"), "invalid_request", true);
    requireError(
      dispatcher,
      "{\"v\":1,\"v\":1,\"id\":\"" + uuid(1010, 3) + "\",\"method\":\"health\",\"params\":{}}",
      "invalid_request", true);
    requireError(
      dispatcher,
      "{\"v\":1,\"id\":\"" + uuid(1010, 4) + "\",\"method\":\"health\",\"params\":{},\"extra\":1}",
      "invalid_request");
    requireError(dispatcher, request(uuid(1010, 5), "health", "[]"), "invalid_params");
    requireError(dispatcher, request(uuid(1010, 6), "health", "{\"x\":1}"), "invalid_params");
    requireError(dispatcher, request(uuid(1010, 7), "collections.create", "{}"), "invalid_params");
    requireError(dispatcher, request(uuid(1010, 12), "duplicates.similar", "{}"),
                 "invalid_params");
    requireError(dispatcher, request(uuid(1010, 11), "duplicates.detect", "{}"),
                 "service_error");
    requireError(dispatcher, request(uuid(1010, 8), "collections.images.remove", "{}"),
                 "invalid_params");
    requireError(dispatcher, request(uuid(1010, 9), "collections.images.add", "{}"),
                 "invalid_params");
    requireError(dispatcher, request(uuid(1010, 10), "images.deleteOriginals", "{}"),
                 "invalid_params");
    // P0-4: embeddings.clusters maps SemanticClusterScopeTooLarge to cluster_scope_too_large
    {
      const std::string img2 = uuid(1011, 1);
      const std::string img3 = uuid(1011, 2);
      for (const auto& [id, assetId, p] : std::vector<std::tuple<std::string, std::string, std::string>>{
               {img2, uuid(1011, 11), "/private/cluster-2.png"},
               {img3, uuid(1011, 12), "/private/cluster-3.png"}}) {
        tagger::catalog::NewImageAsset a;
        a.imageUuid = id;
        a.assetUuid = assetId;
        a.providerAssetId = p;
        a.normalizedPath = p;
        a.displayName = "cluster.png";
        a.normalizedName = "cluster.png";
        a.importedAt = 101;
        static_cast<void>(database.addDesktopImageAsset(a));
      }
      for (const auto& id : {imageId, img2, img3}) {
        const auto upsert = parse(dispatcher.dispatchLine(request(
            uuid(1011, 20), "embeddings.upsert",
            "{\"schemaVersion\":1,\"items\":[{\"imageId\":\"" + id +
                "\",\"modelId\":\"siglip2-test\",\"modelRevision\":\"r1\","
                "\"quantization\":\"fp16\",\"vector\":[0.5,0.5,0.5,0.5]}]}")));
        require(upsert["ok"].asBool(), "embeddings.upsert in rpc test failed");
      }
      requireError(
          dispatcher,
          request(uuid(1011, 30), "embeddings.clusters",
                  R"({"schemaVersion":1,"modelId":"siglip2-test","modelRevision":"r1","maxCandidateCount":2})"),
          "cluster_scope_too_large");

      // Phase 1: favorite / rating / hasNote query filters via RPC
      static_cast<void>(
          database.updateImageUserAttributes(img2, true, 5, "masterpiece", 200));
      static_cast<void>(
          database.updateImageUserAttributes(img3, false, 2, "", 201));
      const auto favQuery = parse(dispatcher.dispatchLine(request(
          uuid(1011, 31), "images.query",
          R"({"schemaVersion":1,"query":{"favorite":true,"minimumRating":4,"hasNote":true,"sort":{"field":"importedAt","direction":"desc"},"limit":10}})")));
      require(favQuery["ok"].asBool() &&
                  favQuery["result"]["items"].size() == 1 &&
                  favQuery["result"]["items"][0]["imageId"].asString() == img2,
              "favorite/minimumRating/hasNote query did not match expected image");
      const auto lowRatedQuery = parse(dispatcher.dispatchLine(request(
          uuid(1011, 32), "images.query",
          R"({"schemaVersion":1,"query":{"favorite":false,"maximumRating":2,"hasNote":false,"sort":{"field":"importedAt","direction":"desc"},"limit":10}})")));
      require(lowRatedQuery["ok"].asBool() &&
                  lowRatedQuery["result"]["items"].size() == 1 &&
                  lowRatedQuery["result"]["items"][0]["imageId"].asString() == img3,
              "favorite=false/maximumRating=2/hasNote=false query did not match img3");
      requireError(
          dispatcher,
          request(uuid(1011, 33), "images.query",
                  R"({"schemaVersion":1,"query":{"minimumRating":5,"maximumRating":3,"sort":{"field":"importedAt","direction":"desc"},"limit":10}})"),
          "invalid_params");
    }
    requireError(dispatcher, "", "invalid_request", true);
    requireError(dispatcher, std::string(4097, 'x'), "frame_too_large", true);

    const Json::Value event = parse(tagger::transport::serializeEventFrame(
      "job.updated", R"({"id":"example","status":"running"})"));
    require(event["v"].asInt() == 1 && event["event"].asString() == "job.updated" &&
              event["data"]["status"].asString() == "running",
            "event frame serialization is incorrect");
    }

    fs::remove_all(root);
    std::cout << "ndjson_rpc_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::error_code ignored;
    fs::remove_all(root, ignored);
    std::cerr << "ndjson_rpc_test failed: " << error.what() << '\n';
    return 1;
  }
}
