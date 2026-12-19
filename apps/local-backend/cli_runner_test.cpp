#include "cli_runner.hpp"

#include "tagger/catalog/catalog_database.hpp"
#include "tagger/core/portable_path.hpp"
#include "tagger/service/local_service.hpp"

#include <json/json.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace tagger::backend;
using namespace tagger::catalog;
using namespace tagger::service;
namespace fs = std::filesystem;

void require(bool condition, std::string_view message) {
  if (!condition) throw std::runtime_error(std::string(message));
}

Json::Value parseJson(std::string_view text) {
  Json::CharReaderBuilder builder;
  std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  Json::Value root;
  std::string errors;
  if (!reader->parse(text.data(), text.data() + text.size(), &root, &errors)) {
    throw std::runtime_error("failed to parse CLI JSON output: " + errors +
                             " raw=" + std::string(text));
  }
  return root;
}

struct CliRunResult {
  int exitCode = 0;
  std::string stdoutText;
};

CliRunResult invokeCli(LocalService& service, std::vector<std::string> args) {
  std::ostringstream captured;
  std::streambuf* previous = std::cout.rdbuf(captured.rdbuf());
  int code = 0;
  try {
    code = runAgentCli(service, args);
  } catch (...) {
    std::cout.rdbuf(previous);
    throw;
  }
  std::cout.rdbuf(previous);
  return {code, captured.str()};
}

CliRunResult invokeDoctor(const DoctorContext& context,
                          std::vector<std::string> args) {
  std::ostringstream captured;
  std::streambuf* previous = std::cout.rdbuf(captured.rdbuf());
  std::optional<int> code;
  try {
    code = tryRunAgentCliDoctor(context, args);
  } catch (...) {
    std::cout.rdbuf(previous);
    throw;
  }
  std::cout.rdbuf(previous);
  require(code.has_value(), "tryRunAgentCliDoctor did not claim doctor args");
  return {*code, captured.str()};
}

void requireCliError(const CliRunResult& result, std::string_view code) {
  const auto json = parseJson(result.stdoutText);
  require(result.exitCode == 2 && !json["ok"].asBool() &&
              json["error"]["code"].asString() == code,
          "expected usage error " + std::string(code) + ", got " + result.stdoutText);
}

std::string uuid(int index) {
  char buffer[40];
  std::snprintf(buffer, sizeof(buffer), "018f0000-0000-7000-8000-%012d", index);
  return std::string(buffer);
}

NewImageAsset makeImage(const fs::path& directory, int index, std::string name,
                        std::uint32_t width, std::uint32_t height) {
  NewImageAsset image;
  image.imageUuid = uuid(100 + index);
  image.assetUuid = uuid(200 + index);
  image.normalizedPath = directory / name;
  image.providerAssetId = tagger::core::pathToPortableUtf8(image.normalizedPath);
  image.displayName = name;
  image.normalizedName = name;
  image.extension = "png";
  image.mimeType = "image/png";
  image.fileSize = 2048;
  image.width = width;
  image.height = height;
  image.modifiedAt = 1000 + index;
  image.importedAt = 2000 + index;
  return image;
}

}  // namespace

int main() {
  const fs::path root =
      fs::temp_directory_path() /
      ("tagger-agent-cli-" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  try {
    fs::create_directories(root);
    const fs::path dbPath = fs::absolute(root / "catalog.sqlite3");
    {
      CatalogDatabase db = CatalogDatabase::open(dbPath);
      const std::string colA = uuid(1);
      const std::string colB = uuid(2);
      (void)db.createCollection(colA, "Illustrations", 100);
      (void)db.createCollection(colB, "Photos", 101);
      const auto imageDir = root / "images";
      (void)db.addDesktopImageAsset(makeImage(imageDir, 1, "alpha.png", 1920, 1080), colA);
      (void)db.addDesktopImageAsset(makeImage(imageDir, 2, "beta.png", 1920, 1080), colA);
      (void)db.addDesktopImageAsset(makeImage(imageDir, 3, "gamma.png", 1080, 1920), colB);

      EmbeddingRuntimeHost embHost;
      embHost.listInstalledModels = []() {
        InstalledEmbeddingModelInfo info;
        info.modelId = "siglip2-base";
        info.modelRevision = std::string(64, 'c');
        info.displayName = "SigLIP 2 Base";
        info.dimension = 4;
        info.quantization = tagger::inference::EmbeddingQuantization::fp16;
        info.supportsTextSearch = true;
        info.supportsImageSearch = true;
        return std::vector<InstalledEmbeddingModelInfo>{info};
      };
      embHost.encodeText = [](std::string_view, std::string_view, std::string_view) {
        return tagger::inference::EmbeddingVector{0.0F, 0.1F, 0.99F, 0.0F};
      };
      embHost.encodeImageFile = [](std::string_view, std::string_view, const fs::path&) {
        return tagger::inference::EmbeddingVector{0.95F, 0.2F, 0.0F, 0.0F};
      };
      LocalService service(db, nullptr, nullptr, nullptr, {}, {}, {}, {}, embHost);

      // 1. help & health
      const auto help = invokeCli(service, {"help"});
      require(help.exitCode == 0, "help should exit 0");
      const auto helpJson = parseJson(help.stdoutText);
      require(helpJson["ok"].asBool() && helpJson["schemaVersion"].asInt() == 1 &&
                  !helpJson["result"]["commands"].empty(),
              "help envelope invalid");

      const auto health = invokeCli(service, {"health"});
      require(health.exitCode == 0, "health should exit 0");
      const auto healthJson = parseJson(health.stdoutText);
      require(healthJson["ok"].asBool() &&
                  healthJson["result"]["catalogSchemaVersion"].asInt() == 10,
              "health result invalid");

      // 2. collections list (--json-lines)
      const auto cols = invokeCli(service, {"collections", "list", "--json-lines"});
      require(cols.exitCode == 0, "collections list --json-lines should exit 0");
      std::istringstream colLines(cols.stdoutText);
      std::string line;
      int lineCount = 0;
      while (std::getline(colLines, line)) {
        if (!line.empty()) {
          const auto obj = parseJson(line);
          require(obj.isMember("id") && obj.isMember("name"),
                  "collection json-line invalid");
          ++lineCount;
        }
      }
      require(lineCount == 2, "expected 2 collection JSON lines");

      // 3. images query with filter
      const auto imgQuery = invokeCli(
          service, {"images", "query", "--collection", colA, "--orientation", "landscape"});
      require(imgQuery.exitCode == 0, "images query should exit 0");
      const auto imgJson = parseJson(imgQuery.stdoutText);
      require(imgJson["ok"].asBool() && imgJson["result"]["items"].size() == 2,
              "images query expected 2 landscape items in colA");

      requireCliError(invokeCli(service, {"images", "query", "--match", "exact"}),
                      "invalid_argument");
      requireCliError(invokeCli(service, {"rpc", "health", "--params", "{}",
                                         "--params-file", "not-read.json"}),
                      "invalid_argument");
      requireCliError(invokeCli(service, {"rpc", "health", "--params", "{\"a\":1,}"}),
                      "invalid_json");
      requireCliError(invokeCli(service, {"rpc", "savedQueries.delete"}),
                      "destructive_confirmation_required");

      // 4. rpc embeddings.upsert + embeddings search/clusters
      const std::string modelId = "siglip2-base";
      const std::string rev = std::string(64, 'c');
      const std::string upsertParams =
          "{\"schemaVersion\":1,\"items\":["
          "{\"imageId\":\"" + uuid(101) + "\",\"modelId\":\"" + modelId +
          "\",\"modelRevision\":\"" + rev + "\",\"vector\":[0.95,0.2,0.0,0.0]},"
          "{\"imageId\":\"" + uuid(102) + "\",\"modelId\":\"" + modelId +
          "\",\"modelRevision\":\"" + rev + "\",\"vector\":[0.92,0.25,0.0,0.0]},"
          "{\"imageId\":\"" + uuid(103) + "\",\"modelId\":\"" + modelId +
          "\",\"modelRevision\":\"" + rev + "\",\"vector\":[0.0,0.1,0.99,0.0]}"
          "]}";
      const auto upserted =
          invokeCli(service, {"rpc", "embeddings.upsert", "--params", upsertParams});
      require(upserted.exitCode == 0 &&
                  parseJson(upserted.stdoutText)["result"]["upserted"].asUInt64() == 3,
              "rpc embeddings.upsert failed");

      const auto search = invokeCli(
          service, {"embeddings", "search", "--model", modelId, "--revision", rev,
                    "--like", uuid(101), "--collection", colA, "--limit", "5"});
      require(search.exitCode == 0, "embeddings search failed");
      const auto searchJson = parseJson(search.stdoutText);
      require(searchJson["result"]["hits"].size() == 1 &&
                  searchJson["result"]["hits"][0]["image"]["imageId"].asString() == uuid(102),
              "embeddings search should find beta.png");

      const auto compactSearch = invokeCli(
          service, {"embeddings", "search", "--model", modelId, "--revision", rev,
                    "--like", uuid(101), "--collection", colA, "--limit", "5",
                    "--compact"});
      const auto compactSemantic = parseJson(compactSearch.stdoutText)["result"];
      const auto& compactHit = compactSemantic["items"][0];
      require(compactSearch.exitCode == 0 && compactSemantic["items"].size() == 1 &&
                  !compactSemantic.isMember("hits") &&
                  compactHit["imageId"].asString() == uuid(102) &&
                  compactHit["score"] == searchJson["result"]["hits"][0]["score"] &&
                  compactSemantic["candidateCount"] ==
                      searchJson["result"]["candidateCount"] &&
                  !compactHit.isMember("note") && !compactHit.isMember("image"),
              "compact semantic search must preserve ranking and score");
      const auto compactLines = invokeCli(
          service, {"embeddings", "search", "--model", modelId, "--revision", rev,
                    "--like", uuid(101), "--collection", colA, "--limit", "5",
                    "--compact", "--json-lines"});
      require(compactLines.exitCode == 0 &&
                  parseJson(compactLines.stdoutText) == compactHit,
              "compact semantic JSONL must emit the same item");

      const auto clusters = invokeCli(
          service, {"embeddings", "clusters", "--model", modelId, "--revision", rev,
                    "--min-similarity", "0.95"});
      require(clusters.exitCode == 0 &&
                  parseJson(clusters.stdoutText)["result"]["clusters"].size() == 1,
              "embeddings clusters should return 1 cluster");

      // 4b. CLI --text & --reference-image semantic search
      const auto textSearch = invokeCli(
          service, {"embeddings", "search", "--model", modelId, "--revision", rev,
                    "--text", "cyberpunk neon city", "--limit", "3"});
      require(textSearch.exitCode == 0 &&
                  parseJson(textSearch.stdoutText)["result"]["hits"][0]["image"]["imageId"]
                          .asString() == uuid(103),
              "embeddings search --text should rank gamma.png first");

      const std::string extRefPath =
          tagger::core::pathToPortableUtf8(fs::absolute(root / "cli-ref.png"));
      const auto refSearch = invokeCli(
          service, {"embeddings", "search", "--model", modelId, "--revision", rev,
                    "--reference-image", extRefPath, "--limit", "3"});
      require(refSearch.exitCode == 0 &&
                  parseJson(refSearch.stdoutText)["result"]["hits"][0]["image"]["imageId"]
                          .asString() == uuid(101),
              "embeddings search --reference-image should rank alpha.png first");

      // 5. Destructive guard blocks without --confirm-destructive
      const std::string deleteModelParams =
          "{\"schemaVersion\":1,\"modelId\":\"" + modelId +
          "\",\"modelRevision\":\"" + rev + "\"}";
      const auto blocked = invokeCli(
          service, {"rpc", "embeddings.deleteModel", "--params", deleteModelParams});
      require(blocked.exitCode == 2,
              "destructive RPC without confirmation must exit 2");
      const auto blockedJson = parseJson(blocked.stdoutText);
      require(!blockedJson["ok"].asBool() &&
                  blockedJson["error"]["code"].asString() ==
                      "destructive_confirmation_required",
              "destructive guard error code mismatch");

      // Confirm embeddings still exist after blocked call
      const auto stillThere = invokeCli(service, {"embeddings", "models"});
      require(parseJson(stillThere.stdoutText)["result"]["models"].size() == 1,
              "blocked destructive call should not mutate DB");

      // With --confirm-destructive, delete succeeds
      const auto confirmed = invokeCli(
          service, {"rpc", "embeddings.deleteModel", "--params", deleteModelParams,
                    "--confirm-destructive"});
      require(confirmed.exitCode == 0 &&
                  parseJson(confirmed.stdoutText)["result"]["deleted"].asUInt64() == 3,
              "confirmed destructive RPC should succeed");

      // 6. Validate wait arguments before creating a job, then enqueue normally.
      requireCliError(invokeCli(service, {"embeddings", "index", "--model", modelId,
                                         "--revision", rev, "--wait", "--poll-ms", "0"}),
                      "invalid_argument");
      requireCliError(invokeCli(service, {"embeddings", "index", "--model", modelId,
                                         "--revision", rev, "--timeout-sec", "0"}),
                      "invalid_argument");
      require(db.listJobs().empty(), "invalid wait options must not enqueue a job");
      const auto indexCmd = invokeCli(
          service, {"embeddings", "index", "--model", modelId, "--revision", rev,
                    "--collection", colA, "--batch-size", "4", "--backend", "onnxCpu"});
      require(indexCmd.exitCode == 0, "embeddings index CLI command failed");
      const auto indexJson = parseJson(indexCmd.stdoutText);
      require(indexJson["ok"].asBool() &&
                  !indexJson["result"]["alreadyIndexed"].asBool() &&
                  indexJson["result"]["missingCount"].asUInt64() == 2 &&
                  indexJson["result"]["job"]["type"].asString() == "embeddings.index",
              "embeddings index CLI output mismatch");

      // 7. images query --cursor pagination, --text (FTS5), and user-attribute filters
      static_cast<void>(db.updateImageUserAttributes(
          uuid(101), true, 5, "CLI 专属备注 sunset", 200));

      const auto page1 = invokeCli(
          service, {"images", "query", "--limit", "2", "--sort", "importedAt",
                    "--direction", "desc"});
      require(page1.exitCode == 0, "images query page 1 failed");
      const auto page1Json = parseJson(page1.stdoutText);
      require(page1Json["result"]["items"].size() == 2 &&
                  page1Json["result"]["nextCursor"].isString(),
              "images query page 1 did not return nextCursor");
      const auto page2 = invokeCli(
          service, {"images", "query", "--limit", "2", "--sort", "importedAt",
                    "--direction", "desc", "--cursor",
                    page1Json["result"]["nextCursor"].asString()});
      require(page2.exitCode == 0 &&
                  parseJson(page2.stdoutText)["result"]["items"].size() == 1,
              "images query --cursor page 2 failed");

      const auto compactPage = invokeCli(
          service, {"images", "query", "--limit", "2", "--sort", "importedAt",
                    "--direction", "desc", "--compact"});
      const auto compactQuery = parseJson(compactPage.stdoutText)["result"];
      const auto& compactImage = compactQuery["items"][0];
      require(compactPage.exitCode == 0 && compactQuery["items"].size() == 2 &&
                  compactQuery["nextCursor"] == page1Json["result"]["nextCursor"] &&
                  compactImage["imageId"] == page1Json["result"]["items"][0]["imageId"] &&
                  compactImage["score"].isNull() &&
                  compactImage.getMemberNames() == compactHit.getMemberNames(),
              "compact images query must preserve pagination and share search fields");

      const auto textQueryCmd = invokeCli(
          service, {"images", "query", "--text", "专属备注", "--favorite", "true",
                    "--min-rating", "4", "--has-note", "true"});
      require(textQueryCmd.exitCode == 0 &&
                  parseJson(textQueryCmd.stdoutText)["result"]["items"].size() == 1 &&
                  parseJson(textQueryCmd.stdoutText)["result"]["items"][0]["imageId"]
                          .asString() == uuid(101),
              "images query --text/--favorite/--min-rating/--has-note failed");

      // 8. jobs wait returns immediately for terminal jobs and times out cleanly for queued jobs
      const std::string jobId = indexJson["result"]["job"]["id"].asString();
      const auto waitTimeout = invokeCli(
          service, {"jobs", "wait", jobId, "--poll-ms", "10", "--timeout-sec", "0"});
      require(waitTimeout.exitCode == 1 &&
                  parseJson(waitTimeout.stdoutText)["error"]["code"].asString() ==
                      "wait_timeout",
              "jobs wait should return wait_timeout when job stays queued");
      static_cast<void>(db.claimNextJob(240));
      db.succeedJob(jobId, 250);
      const auto waitOk = invokeCli(
          service, {"jobs", "wait", jobId, "--poll-ms", "10", "--timeout-sec", "2"});
      require(waitOk.exitCode == 0 &&
                  parseJson(waitOk.stdoutText)["result"]["job"]["status"].asString() ==
                      "succeeded",
              "jobs wait should exit 0 once job succeeds");

      // 9. catalog relink dry-run & apply (absolute paths on Windows and Linux)
      const auto oldPrefix = tagger::core::pathToPortableUtf8(imageDir);
      const auto newPrefix = tagger::core::pathToPortableUtf8(root / "archive");
      Json::Value relinkParams(Json::objectValue);
      relinkParams["schemaVersion"] = 1;
      relinkParams["oldPrefix"] = oldPrefix;
      relinkParams["newPrefix"] = newPrefix;
      relinkParams["verifyDisk"] = false;
      Json::StreamWriterBuilder writer;
      const auto rpcPreview = invokeCli(
          service, {"rpc", "catalog.relinkPrefix", "--params",
                    Json::writeString(writer, relinkParams)});
      require(rpcPreview.exitCode == 0 &&
                  parseJson(rpcPreview.stdoutText)["result"]["dryRun"].asBool(),
              "RPC relink should allow preview without confirmation");
      relinkParams["dryRun"] = false;
      requireCliError(invokeCli(service, {"rpc", "catalog.relinkPrefix", "--params",
                                         Json::writeString(writer, relinkParams)}),
                      "destructive_confirmation_required");
      requireCliError(invokeCli(service, {"catalog", "relink", "--from", oldPrefix,
                                         "--to", newPrefix, "--sample-limit", "-1"}),
                      "invalid_argument");

      const auto relinkDry = invokeCli(
          service, {"catalog", "relink", "--from", oldPrefix, "--to", newPrefix,
                    "--no-verify"});
      require(relinkDry.exitCode == 0 &&
                  parseJson(relinkDry.stdoutText)["result"]["dryRun"].asBool() &&
                  parseJson(relinkDry.stdoutText)["result"]["matchedCount"].asUInt64() == 3 &&
                  parseJson(relinkDry.stdoutText)["result"]["updatedCount"].asUInt64() == 0,
              "catalog relink dry-run CLI failed");
      const auto relinkApply = invokeCli(
          service, {"catalog", "relink", "--from", oldPrefix, "--to", newPrefix,
                    "--no-verify", "--apply"});
      require(relinkApply.exitCode == 0 &&
                  !parseJson(relinkApply.stdoutText)["result"]["dryRun"].asBool() &&
                  parseJson(relinkApply.stdoutText)["result"]["updatedCount"].asUInt64() == 3,
              "catalog relink --apply CLI failed");

      // 10. doctor read-only diagnostics & expectation checks
      const fs::path fakeExe = root / "alice-gallery-fake";
      {
        std::ofstream out(tagger::core::pathForFilesystem(fakeExe), std::ios::binary);
        out << "bin";
      }
      const fs::path doctorModelRoot = root / "doctor-models";
      DoctorContext docCtx;
      docCtx.executablePath = fakeExe;
      docCtx.cliVersion = "0.2.2";
      docCtx.explicitModelRoot = doctorModelRoot;

      // Without --database: passes by default, fails with --require-catalog,
      // and rejects database-dependent thresholds with exit code 2.
      const auto docNoDb = invokeDoctor(docCtx, {"doctor"});
      require(docNoDb.exitCode == 0 &&
                  parseJson(docNoDb.stdoutText)["result"]["ready"].asBool() &&
                  parseJson(docNoDb.stdoutText)["result"]["catalog"]["status"].asString() ==
                      "not_specified" &&
                  !fs::exists(doctorModelRoot),
              "doctor without --database should succeed without creating model root");
      const auto docReqCatalog = invokeDoctor(docCtx, {"doctor", "--require-catalog"});
      require(docReqCatalog.exitCode == 1 &&
                  !parseJson(docReqCatalog.stdoutText)["ok"].asBool() &&
                  parseJson(docReqCatalog.stdoutText)["error"]["code"].asString() ==
                      "diagnostics_failed",
              "doctor --require-catalog without --database must fail with exit 1");
      requireCliError(invokeDoctor(docCtx, {"doctor", "--min-images", "1"}),
                      "missing_argument");
      requireCliError(invokeDoctor(docCtx, {"doctor", "--allow-live-wal"}),
                      "missing_argument");
      requireCliError(invokeDoctor(docCtx, {"doctor", "--min-tag-coverage", "1.5"}),
                      "invalid_argument");
      requireCliError(invokeDoctor(docCtx, {"doctor", "--require-tag-model", "--require-catalog"}),
                      "invalid_argument");
      requireCliError(invokeDoctor(docCtx, {"doctor", "--require-embedding-model", "--require-text-search"}),
                      "invalid_argument");
      requireCliError(invokeDoctor(docCtx, {"doctor", "--min-images", "5", "--min-images", "0"}),
                      "invalid_argument");
      requireCliError(invokeDoctor(docCtx, {"doctor", "--min-tag-coverage", "0.9", "--min-tag-coverage", "0.1"}),
                      "invalid_argument");

      // Reject --model-repository cleanly with exit 2.
      DoctorContext repoCtx = docCtx;
      repoCtx.hasModelRepositoryOption = true;
      requireCliError(invokeDoctor(repoCtx, {"doctor"}), "invalid_argument");

      // Missing database path must fail without creating file or parent dir.
      DoctorContext missingCtx = docCtx;
      missingCtx.databasePath = root / "uncreated-subdir" / "catalog.sqlite3";
      const auto docMissing = invokeDoctor(missingCtx, {"doctor"});
      require(docMissing.exitCode == 1 &&
                  parseJson(docMissing.stdoutText)["result"]["catalog"]["status"]
                          .asString() == "missing" &&
                  !fs::exists(missingCtx.databasePath.parent_path()),
              "doctor must report missing catalog without creating directory or file");

      // Traversal path ('..') must be rejected without opening sibling catalog.
      DoctorContext dotDotCtx = docCtx;
      dotDotCtx.databasePath = dbPath.parent_path() / "nonexistent" / ".." / dbPath.filename();
      const auto docDotDot = invokeDoctor(dotDotCtx, {"doctor"});
      require(docDotDot.exitCode == 1 &&
                  parseJson(docDotDot.stdoutText)["result"]["catalog"]["status"]
                          .asString() == "invalid_path",
              "doctor must reject '..' traversal in database path");

      // Valid live catalog + installed embedding models (one text-capable, one image-only).
      const fs::path embPkgDir = doctorModelRoot / "embeddings" / "demo-emb";
      fs::create_directories(embPkgDir);
      {
        std::ofstream(embPkgDir / "vision.onnx", std::ios::binary) << "v";
        std::ofstream(embPkgDir / "text.onnx", std::ios::binary) << "t";
        std::ofstream(embPkgDir / "tokenizer.json", std::ios::binary) << "{}";
        std::ofstream(embPkgDir / "embedding-manifest.json", std::ios::binary)
            << R"({"schemaVersion":1,"modelId":"demo-emb","revision":"v1","displayName":"Demo Emb","dimension":4,"files":{"visionModel":"vision.onnx","textModel":"text.onnx","tokenizer":"tokenizer.json"}})";
      }
      const fs::path imgOnlyPkgDir = doctorModelRoot / "embeddings" / "img-only-emb";
      fs::create_directories(imgOnlyPkgDir);
      {
        std::ofstream(imgOnlyPkgDir / "vision.onnx", std::ios::binary) << "v";
        std::ofstream(imgOnlyPkgDir / "embedding-manifest.json", std::ios::binary)
            << R"({"schemaVersion":1,"modelId":"img-only-emb","revision":"v1","displayName":"Image Only Emb","dimension":4,"files":{"visionModel":"vision.onnx"}})";
      }
      // Index 2 of the 3 images so coverage = 2/3 >= 0.5 and < 0.95.
      for (int idx : {0, 1}) {
        ImageEmbeddingInput emb;
        emb.imageUuid = uuid(101 + idx);
        emb.modelId = "demo-emb";
        emb.modelRevision = "v1";
        emb.quantization = tagger::inference::EmbeddingQuantization::fp16;
        emb.dimension = 4;
        emb.vectorBlob = std::vector<std::uint8_t>(8, 0x3c);
        emb.scale = 1.0F;
        emb.l2Norm = 1.0F;
        emb.updatedAt = 500 + idx;
        static_cast<void>(db.upsertImageEmbeddings({std::move(emb)}));
      }
      DoctorContext liveCtx = docCtx;
      liveCtx.databasePath = dbPath;
      // Without --allow-live-wal, an active WAL handle fails closed with wal_unreadable.
      const auto docStrictLive = invokeDoctor(liveCtx, {"doctor", "--require-catalog"});
      require(docStrictLive.exitCode == 1 &&
                  parseJson(docStrictLive.stdoutText)["result"]["catalog"]["status"]
                          .asString() == "wal_unreadable",
              "doctor without --allow-live-wal must fail closed on live WAL");

      // With --allow-live-wal, doctor inspects live WAL honestly (strictlyImmutable=false, readOnly=false, sqlReadOnly=true).
      const auto docPass = invokeDoctor(
          liveCtx,
          {"doctor", "--allow-live-wal", "--require-catalog", "--min-images", "3",
           "--min-available-images", "3", "--require-embedding-model", "demo-emb",
           "--require-text-search", "--min-embedding-coverage", "0.5"});
      const auto docPassJson = parseJson(docPass.stdoutText);
      require(docPass.exitCode == 0 && docPassJson["ok"].asBool() &&
                  docPassJson["result"]["ready"].asBool() &&
                  !docPassJson["result"]["readOnly"].asBool() &&
                  docPassJson["result"]["sqlReadOnly"].asBool() &&
                  !docPassJson["result"]["strictlyImmutable"].asBool() &&
                  docPassJson["result"]["catalog"]["readMode"].asString() ==
                      "live_wal_readonly" &&
                  docPassJson["result"]["catalog"]["imageCount"].asUInt64() == 3 &&
                  docPassJson["result"]["models"]["embeddings"]["installedCount"]
                          .asUInt64() == 2 &&
                  docPassJson["result"]["models"]["embeddings"]["textSearchReadyCount"]
                          .asUInt64() == 1,
              "doctor should pass on live catalog with --allow-live-wal: " +
                  docPass.stdoutText);

      // Indexed quantization overrides manifest defaultQuantization (matching LocalService).
      {
        const fs::path quantPkgDir = doctorModelRoot / "embeddings" / "quant-override-emb";
        fs::create_directories(quantPkgDir);
        std::ofstream(quantPkgDir / "vision.onnx", std::ios::binary) << "v";
        std::ofstream(quantPkgDir / "embedding-manifest.json", std::ios::binary)
            << R"({"schemaVersion":1,"modelId":"quant-override-emb","revision":"v1","displayName":"Quant Override","dimension":4,"defaultQuantization":"fp16","files":{"visionModel":"vision.onnx"}})";
        ImageEmbeddingInput qEmb;
        qEmb.imageUuid = uuid(101);
        qEmb.modelId = "quant-override-emb";
        qEmb.modelRevision = "v1";
        qEmb.quantization = tagger::inference::EmbeddingQuantization::int8;
        qEmb.dimension = 4;
        qEmb.vectorBlob = std::vector<std::uint8_t>(4, 0x10);
        qEmb.scale = 1.0F;
        qEmb.l2Norm = 1.0F;
        qEmb.updatedAt = 505;
        static_cast<void>(db.upsertImageEmbeddings({std::move(qEmb)}));
        const auto docQuant = invokeDoctor(
            liveCtx,
            {"doctor", "--allow-live-wal", "--require-embedding-model", "quant-override-emb"});
        const auto docQuantJson = parseJson(docQuant.stdoutText);
        bool checkedQuant = false;
        for (const auto& entry : docQuantJson["result"]["models"]["embeddings"]["models"]) {
          if (entry["modelId"].asString() == "quant-override-emb") {
            require(entry["quantization"].asString() == "int8" &&
                        entry["defaultQuantization"].asString() == "fp16",
                    "doctor must report indexed quantization over manifest default: " +
                        docQuant.stdoutText);
            checkedQuant = true;
          }
        }
        require(docQuant.exitCode == 0 && checkedQuant,
                "quant-override-emb check failed: " + docQuant.stdoutText);
      }

      // Independent manifest-only dimension mismatch: ALL stored embeddings
      // share uniform dimension 8 (storedMin == storedMax == 8), while the
      // installed manifest declares dimension 4.
      {
        const fs::path mismatchDir = doctorModelRoot / "embeddings" / "manifest-dim-mismatch";
        fs::create_directories(mismatchDir);
        std::ofstream(mismatchDir / "vision.onnx", std::ios::binary) << "v";
        std::ofstream(mismatchDir / "text.onnx", std::ios::binary) << "t";
        std::ofstream(mismatchDir / "tokenizer.json", std::ios::binary) << "{}";
        std::ofstream(mismatchDir / "embedding-manifest.json", std::ios::binary)
            << R"({"schemaVersion":1,"modelId":"manifest-dim-mismatch","revision":"v1","displayName":"Manifest Dim Mismatch","dimension":4,"files":{"visionModel":"vision.onnx","textModel":"text.onnx","tokenizer":"tokenizer.json"}})";
        for (int idx : {0, 1}) {
          ImageEmbeddingInput mEmb;
          mEmb.imageUuid = uuid(101 + idx);
          mEmb.modelId = "manifest-dim-mismatch";
          mEmb.modelRevision = "v1";
          mEmb.quantization = tagger::inference::EmbeddingQuantization::fp16;
          mEmb.dimension = 8;
          mEmb.vectorBlob = std::vector<std::uint8_t>(16, 0x3c);
          mEmb.scale = 1.0F;
          mEmb.l2Norm = 1.0F;
          mEmb.updatedAt = 508 + idx;
          static_cast<void>(db.upsertImageEmbeddings({std::move(mEmb)}));
        }
        const auto docManifestMismatch = invokeDoctor(
            liveCtx,
            {"doctor", "--allow-live-wal", "--require-embedding-model",
             "manifest-dim-mismatch", "--require-text-search",
             "--min-embedding-coverage", "0.5"});
        const auto mmJson = parseJson(docManifestMismatch.stdoutText);
        bool sawMismatchEntry = false;
        for (const auto& entry : mmJson["result"]["models"]["embeddings"]["models"]) {
          if (entry["modelId"].asString() == "manifest-dim-mismatch") {
            require(entry["storedMinDimension"].asUInt64() == 8 &&
                        entry["storedMaxDimension"].asUInt64() == 8 &&
                        entry["dimension"].asUInt64() == 4 &&
                        !entry["dimensionConsistent"].asBool() &&
                        entry["coverageRatio"].asDouble() == 0.0,
                    "manifest-only mismatch entry fields wrong: " +
                        docManifestMismatch.stdoutText);
            sawMismatchEntry = true;
          }
        }
        bool sawDimCheck = false;
        for (const auto& chk : mmJson["result"]["checks"]) {
          if (chk["code"].asString() == "embedding_dimension_mismatch" &&
              chk["name"].asString() == "embedding_dimensions:manifest-dim-mismatch@v1") {
            sawDimCheck = !chk["ok"].asBool();
          }
        }
        require(docManifestMismatch.exitCode == 1 && !mmJson["ok"].asBool() &&
                    sawMismatchEntry && sawDimCheck &&
                    mmJson["result"]["models"]["embeddings"]["textSearchReadyCount"]
                            .asUInt64() == 1,
                "manifest-only dimension mismatch must fail doctor and exclude model: " +
                    docManifestMismatch.stdoutText);
        // Clean up manifest-dim-mismatch so subsequent tests observe a clean baseline.
        fs::remove_all(mismatchDir);
        static_cast<void>(db.deleteImageEmbeddingsForModel("manifest-dim-mismatch", "v1"));
      }

      // --require-text-search combined with --require-embedding-model must require
      // the requested embedding model itself to support text search.
      const auto docImgOnlyText = invokeDoctor(
          liveCtx,
          {"doctor", "--allow-live-wal", "--require-embedding-model", "img-only-emb",
           "--require-text-search"});
      require(docImgOnlyText.exitCode == 1 &&
                  parseJson(docImgOnlyText.stdoutText)["error"]["code"].asString() ==
                      "diagnostics_failed",
              "doctor --require-text-search must fail when required embedding model is image-only");

      // Failing expectation checks report diagnostics_failed + full result.
      const auto docFailThresh = invokeDoctor(
          liveCtx,
          {"doctor", "--allow-live-wal", "--min-images", "10",
           "--require-tag-model", "missing-tagger",
           "--min-embedding-coverage", "0.95"});
      const auto docFailJson = parseJson(docFailThresh.stdoutText);
      require(docFailThresh.exitCode == 1 && !docFailJson["ok"].asBool() &&
                  docFailJson["error"]["code"].asString() == "diagnostics_failed" &&
                  !docFailJson["result"]["ready"].asBool() &&
                  docFailJson["result"]["catalog"]["imageCount"].asUInt64() == 3,
              "doctor threshold failures must emit exit 1 with diagnostics_failed");

      // Dimension mismatch (stored dim 8 != manifest dim 4) must fail doctor and
      // exclude the model from textSearchReadyCount / coverage.
      {
        ImageEmbeddingInput badEmb;
        badEmb.imageUuid = uuid(103);
        badEmb.modelId = "demo-emb";
        badEmb.modelRevision = "v1";
        badEmb.quantization = tagger::inference::EmbeddingQuantization::fp16;
        badEmb.dimension = 8;
        badEmb.vectorBlob = std::vector<std::uint8_t>(16, 0x3c);
        badEmb.scale = 1.0F;
        badEmb.l2Norm = 1.0F;
        badEmb.updatedAt = 510;
        static_cast<void>(db.upsertImageEmbeddings({std::move(badEmb)}));
      }
      const auto docBadDim = invokeDoctor(
          liveCtx, {"doctor", "--allow-live-wal", "--require-text-search"});
      const auto docBadDimJson = parseJson(docBadDim.stdoutText);
      require(docBadDim.exitCode == 1 && !docBadDimJson["ok"].asBool() &&
                  docBadDimJson["result"]["models"]["embeddings"]["textSearchReadyCount"]
                          .asUInt64() == 0,
              "doctor must reject inconsistent embedding dimensions: " +
                  docBadDim.stdoutText);
    }

    fs::remove_all(tagger::core::pathForDirectoryTraversal(root));
    std::cout << "agent_cli_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::error_code ignored;
    fs::remove_all(tagger::core::pathForDirectoryTraversal(root), ignored);
    std::cerr << "agent_cli_test failed: " << error.what() << '\n';
    return 1;
  }
}
