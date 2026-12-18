#include <json/json.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

#if defined(_WIN32)
#include <cwchar>
#endif

#include "tagger/catalog/catalog_database.hpp"
#include "tagger/core/portable_path.hpp"
#include "tagger/inference/tensorrt_cache.hpp"
#include "synthetic_onnx_builder.hpp"

namespace {
namespace fs = std::filesystem;

void require(bool condition, std::string_view message) {
  if (!condition) throw std::runtime_error(std::string(message));
}

Json::Value parse(std::string_view json) {
  Json::CharReaderBuilder builder;
  std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  Json::Value value;
  std::string errors;
  if (!reader->parse(json.data(), json.data() + json.size(), &value, &errors)) {
    throw std::runtime_error("stdout contains a non-JSON protocol line");
  }
  return value;
}

void write(const fs::path& path, std::string_view contents) {
  std::ofstream stream(path, std::ios::binary | std::ios::trunc);
  stream << contents;
  if (!stream) throw std::runtime_error("test fixture write failed");
}

void createModelPackage(const fs::path& modelRoot) {
  const fs::path directory = modelRoot / "integration-model" / "revision";
  fs::create_directories(directory);
  write(directory / "semantic.onnx", "semantic model fixture");
  write(directory / "artifact.onnx", "artifact model fixture");
  write(directory / "tags.csv",
        "tag_id,name,category,count\n1,integration_tag,0,10\n"
        "2,integration_character,4,5\n");
  const std::string manifest =
      "{\"schemaVersion\":1,\"id\":\"integration-model\","
      "\"revision\":\"sha256:" +
      tagger::inference::sha256File(directory / "semantic.onnx") +
      "\",\"artifactRevision\":\"sha256:" +
      tagger::inference::sha256File(directory / "artifact.onnx") +
      "\",\"files\":{\"semanticModel\":\"semantic.onnx\","
      "\"sourceArtifact\":\"artifact.onnx\",\"vocabulary\":\"tags.csv\"},"
      "\"vocabulary\":{\"id\":\"integration-tags\",\"revision\":\"sha256:" +
      tagger::inference::sha256File(directory / "tags.csv") +
      "\",\"tagCount\":2},\"input\":{\"width\":2,\"height\":2,"
      "\"layout\":\"nhwc\",\"tensorType\":\"float32\",\"channelOrder\":\"bgr\"},"
      "\"preprocess\":{\"version\":1,\"orientation\":\"applyExif\","
      "\"alphaComposite\":\"white\",\"fit\":\"containSquare\","
      "\"padding\":\"center\",\"resize\":\"bicubic\","
      "\"acceptedUploadEncodings\":[\"image/webp\",\"image/png\"]},"
      "\"categories\":{\"0\":{\"name\":\"general\",\"threshold\":0.35,"
      "\"candidateLimit\":64,\"displayLimit\":8,\"selection\":\"topConfidence\"},"
      "\"4\":{\"name\":\"character\",\"threshold\":0.85,"
      "\"candidateLimit\":32,\"displayLimit\":8,\"selection\":\"topConfidence\"},"
      "\"9\":{\"name\":\"rating\",\"candidateLimit\":4,"
      "\"displayLimit\":1,\"selection\":\"argmax\"}}}";
  write(directory / "manifest.json", manifest);
}

#if defined(_WIN32)
std::wstring quote(const fs::path& path) {
  return L"\"" + path.wstring() + L"\"";
}

int runBackend(const fs::path& backend, const fs::path& database,
               const fs::path& modelRoot, const fs::path& input,
               const fs::path& output, const fs::path& errors) {
  const std::wstring command =
      L"set \"TAGGER_MODEL_ROOT=" + modelRoot.wstring() + L"\" && " +
      quote(backend) + L" --stdio --database " + quote(database) + L" < " +
      quote(input) + L" > " + quote(output) + L" 2> " + quote(errors);
  return _wsystem(command.c_str());
}
#else
std::string quote(const fs::path& path) {
  std::string value = path.string();
  std::string result = "'";
  for (const char character : value) {
    if (character == '\'') result += "'\\''";
    else result.push_back(character);
  }
  result.push_back('\'');
  return result;
}

int runBackend(const fs::path& backend, const fs::path& database,
               const fs::path& modelRoot, const fs::path& input,
               const fs::path& output, const fs::path& errors) {
  const std::string command = "TAGGER_MODEL_ROOT=" + quote(modelRoot) + " " +
                              quote(backend) + " --stdio --database " + quote(database) +
                              " < " + quote(input) + " > " + quote(output) +
                              " 2> " + quote(errors);
  return std::system(command.c_str());
}
#endif

}  // namespace

int main(int argc, char** argv) {
  if (argc != 3) {
    std::cerr << "local_backend_integration_test requires backend executable and PNG fixture\n";
    return 2;
  }
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path root = fs::temp_directory_path() /
                        tagger::core::pathFromPortableUtf8(
                            "ALICE-\xe5\x9b\xbe\xe5\xba\x93-caf\xc3\xa9-\xf0\x9f\x93\x81-" +
                            std::to_string(nonce));
  try {
    fs::create_directories(root);
    {
    const fs::path input = root / "input.ndjson";
    const fs::path output = root / "output.ndjson";
    const fs::path errors = root / "stderr.log";
    const fs::path database = fs::absolute(root / "catalog.sqlite3");
    const fs::path modelRoot = fs::absolute(root / "models");
    const fs::path image = fs::absolute(root / "sample.png");
    createModelPackage(modelRoot);
    const fs::path invalidPackage =
        modelRoot / "broken-model" / "broken-revision";
    fs::create_directories(invalidPackage);
    write(invalidPackage / "manifest.json", "{ invalid json");
    fs::copy_file(fs::absolute(argv[2]), image);
    {
      std::ofstream stream(input);
      stream << R"({"v":1,"id":"00000000-0001-7000-8000-000000000001","method":"health","params":{}})"
             << '\n';
      stream << R"({"v":1,"id":"00000000-0002-7000-8000-000000000002","method":"collections.list","params":{}})"
             << '\n';
      const std::string import =
          "{\"v\":1,\"id\":\"00000000-0003-7000-8000-000000000003\","
          "\"method\":\"images.importFiles\",\"params\":{\"schemaVersion\":1,"
          "\"paths\":[\"" + tagger::core::pathToPortableUtf8(image) +
          "\"],\"importedAt\":1000}}";
      stream << import << '\n';
      std::string reused = import;
      reused.replace(reused.find("00000000-0003-7000-8000-000000000003"), 36,
                     "00000000-0004-7000-8000-000000000004");
      stream << reused << '\n';
      stream << R"({"v":1,"id":"00000000-0005-7000-8000-000000000005","method":"images.query","params":{"schemaVersion":1,"query":{"sort":{"field":"filename","direction":"asc"},"limit":10}}})"
             << '\n';
      stream << "{\"v\":1,\"id\":\"00000000-0006-7000-8000-000000000006\","
                "\"method\":\"directories.scan\",\"params\":{\"schemaVersion\":1,"
                "\"id\":\"00000000-0100-7000-8000-000000000100\",\"root\":\"" +
                    tagger::core::pathToPortableUtf8(root) +
                    "\",\"collectionId\":null,\"createdAt\":1001}}\n";
      stream << R"({"v":1,"id":"00000000-0007-7000-8000-000000000007","method":"jobs.list","params":{"schemaVersion":1,"limit":10}})"
             << '\n';
      stream << R"({"v":1,"id":"00000000-0008-7000-8000-000000000008","method":"tags.search","params":{"schemaVersion":1,"query":"integration_tag","limit":10}})"
             << '\n';
      stream << R"({"v":1,"id":"00000000-0009-7000-8000-000000000009","method":"models.list","params":{}})"
             << '\n';
    }

    require(runBackend(fs::absolute(argv[1]), database, modelRoot, input, output,
                       errors) == 0,
            "backend did not exit cleanly at EOF");

    std::ifstream stream(output);
    std::string line;
    std::size_t responseCount = 0;
    std::string importedImageId;
    std::string modelRevision;
    while (std::getline(stream, line)) {
      const Json::Value frame = parse(line);
      require(frame["v"].asInt() == 1, "backend protocol version is incorrect");
      if (frame.isMember("event")) continue;
      require(frame["ok"].asBool(), "backend stdout response is incorrect");
      const std::string id = frame["id"].asString();
      if (id == "00000000-0003-7000-8000-000000000003") {
        require(frame["result"]["imported"].asUInt64() == 1 &&
                    frame["result"]["failed"].asUInt64() == 0,
                "first image import is incorrect: " + frame["result"].toStyledString());
        importedImageId = frame["result"]["items"][0]["imageId"].asString();
      } else if (id == "00000000-0001-7000-8000-000000000001") {
        require(frame["result"]["status"].asString() == "degraded" &&
                    frame["result"]["modelDiagnostics"]
                         ["invalidPackageCount"].asUInt64() == 1 &&
                    frame["result"]["modelDiagnostics"]["issues"][0]
                         ["code"].asString() == "manifest_invalid" &&
                    frame.toStyledString().find(
                        tagger::core::pathToPortableUtf8(modelRoot)) ==
                        std::string::npos,
                "backend health did not report a path-safe degraded model state");
      } else if (id == "00000000-0004-7000-8000-000000000004") {
        require(frame["result"]["reused"].asUInt64() == 1 &&
                    frame["result"]["failed"].asUInt64() == 0,
                "repeated image import was not idempotent");
      } else if (id == "00000000-0005-7000-8000-000000000005") {
        require(frame["result"]["items"].size() == 1 &&
                    frame["result"]["items"][0]["displayName"].asString() ==
                        "sample.png",
                "imported image query is incorrect");
      } else if (id == "00000000-0006-7000-8000-000000000006") {
        require(frame["result"]["job"]["type"].asString() == "directoryScan" &&
                    frame["result"]["job"]["payload"]["rootName"].asString() ==
                        tagger::core::pathToPortableUtf8(root.filename()) &&
                    !frame["result"]["job"]["payload"].isMember("root"),
                "directory scan creation leaked or omitted public job metadata");
      } else if (id == "00000000-0007-7000-8000-000000000007") {
        require(!frame["result"]["jobs"].empty() &&
                    !frame["result"]["jobs"][0]["payload"].isMember("root"),
                "job list exposed the directory scan absolute root");
      } else if (id == "00000000-0008-7000-8000-000000000008") {
        require(frame["result"]["tags"].size() == 1 &&
                    frame["result"]["tags"][0]["name"].asString() ==
                        "integration_tag",
                "installed model vocabulary was not bootstrapped");
      } else if (id == "00000000-0009-7000-8000-000000000009") {
        require(frame["result"]["models"].size() == 1 &&
                    frame["result"]["models"][0]["modelId"].asString() ==
                        "integration-model" &&
                    frame["result"]["models"][0]["backendPreference"].size() == 4,
                "installed model registry was not exposed through the controlled DTO");
        modelRevision = frame["result"]["models"][0]["revision"].asString();
      }
      ++responseCount;
    }
    require(responseCount == 9, "backend must emit exactly one response per request");
    require(!importedImageId.empty() && !modelRevision.empty(),
            "backend did not return inference input identities");

    std::ifstream errorStream(errors);
    const std::string stderrText((std::istreambuf_iterator<char>(errorStream)),
                                 std::istreambuf_iterator<char>());
    require(stderrText.find("registered 1 installed model package") !=
                std::string::npos,
            "initial bootstrap was not reported");
    require(stderrText.find("isolated 1 invalid model package") !=
                std::string::npos &&
                stderrText.find(tagger::core::pathToPortableUtf8(modelRoot)) ==
                    std::string::npos,
            "model isolation count was not reported safely");

    const fs::path secondOutput = root / "second-output.ndjson";
    const fs::path secondErrors = root / "second-stderr.log";
    const fs::path secondInput = root / "second-input.ndjson";
    const std::string inferenceRequestId =
        "00000000-0101-7000-8000-000000000101";
    {
      std::ofstream secondStream(secondInput);
      secondStream
          << "{\"v\":1,\"id\":\"00000000-0010-7000-8000-000000000010\","
             "\"method\":\"inference.create\",\"params\":{\"schemaVersion\":1,"
             "\"id\":\"" + inferenceRequestId + "\",\"imageIds\":[\"" +
                 importedImageId + "\"],\"modelId\":\"integration-model\","
                 "\"revision\":\"" + modelRevision + "\",\"createdAt\":1002}}\n";
    }
    require(runBackend(fs::absolute(argv[1]), database, modelRoot, secondInput,
                       secondOutput, secondErrors) == 0,
            "repeated backend bootstrap did not exit cleanly");
    std::ifstream secondErrorStream(secondErrors);
    const std::string secondStderr(
        (std::istreambuf_iterator<char>(secondErrorStream)),
        std::istreambuf_iterator<char>());
    require(secondStderr.find("registered") == std::string::npos,
            "repeated bootstrap unexpectedly imported the model again");
    std::ifstream secondOutputStream(secondOutput);
    std::string secondLine;
    std::string executionId;
    while (std::getline(secondOutputStream, secondLine)) {
      const Json::Value frame = parse(secondLine);
      if (frame.isMember("event")) continue;
      require(frame["ok"].asBool() &&
                  frame["id"].asString() ==
                      "00000000-0010-7000-8000-000000000010" &&
                  frame["result"]["job"]["type"].asString() == "inference" &&
                  !frame["result"]["job"]["payload"].isMember("imageIds"),
              "production inference.create response is incorrect");
      executionId = frame["result"]["job"]["id"].asString();
    }
    require(!executionId.empty() && executionId != inferenceRequestId,
            "production inference.create did not return a server execution ID");
    secondOutputStream.close();
    require(runBackend(fs::absolute(argv[1]), database, modelRoot, secondInput,
                       secondOutput, secondErrors) == 0,
            "backend restart for inference idempotency did not exit cleanly");
    std::ifstream restartedOutputStream(secondOutput);
    std::string restartedLine;
    std::string restartedExecutionId;
    std::size_t restartedResponseCount = 0;
    while (std::getline(restartedOutputStream, restartedLine)) {
      const Json::Value frame = parse(restartedLine);
      if (frame.isMember("event")) continue;
      require(frame["ok"].asBool(),
              "restarted production inference.create returned an error");
      restartedExecutionId = frame["result"]["job"]["id"].asString();
      ++restartedResponseCount;
    }
    require(restartedResponseCount == 1 && restartedExecutionId == executionId,
            "production inference.create was not idempotent across restart");
    auto persistedDatabase =
        tagger::catalog::CatalogDatabase::open(database);
    const auto execution = persistedDatabase.findInferenceExecution(
        "catalog-loopback", inferenceRequestId);
    require(execution && execution->uuid == executionId &&
                execution->items.size() == 1 &&
                execution->items[0].input.sourceKey == importedImageId,
            "production inference.create did not persist a typed catalog execution");

    // Stage 3: End-to-end semantic embedding runtime via real alice-gallery process
    // (real TextTokenizer + OnnxTextEmbeddingEngine + OnnxImageEmbeddingEngine + embeddings.index).
    const fs::path embPkgDir = modelRoot / "embeddings" / "siglip-integration" / "v1";
    fs::create_directories(embPkgDir);
    tagger::test_onnx::writeSyntheticVisionModel(embPkgDir / "vision_model.onnx");
    tagger::test_onnx::writeSyntheticTextModel(embPkgDir / "text_model.onnx");
    tagger::test_onnx::writeSyntheticUnigramTokenizer(embPkgDir / "tokenizer.json");
    write(embPkgDir / "embedding-manifest.json",
          R"json({
            "schemaVersion": 1,
            "modelId": "siglip-integration",
            "revision": "v1",
            "displayName": "Synthetic Integration SigLIP",
            "dimension": 4,
            "files": {
              "visionModel": "vision_model.onnx",
              "textModel": "text_model.onnx",
              "tokenizer": "tokenizer.json"
            },
            "quantization": "fp16",
            "maxTokenLength": 8,
            "padToMaxLength": true,
            "preprocess": {
              "colorOrder": "rgb",
              "resizeMode": "stretch",
              "mean": [0.5, 0.5, 0.5],
              "std": [0.5, 0.5, 0.5],
              "rescale": 0.00392156862745098
            }
          })json");

    const fs::path embInput = root / "emb-input.ndjson";
    const fs::path embOutput = root / "emb-output.ndjson";
    const fs::path embErrors = root / "emb-stderr.log";
    {
      std::ofstream embStream(embInput);
      embStream << R"({"v":1,"id":"00000000-0020-7000-8000-000000000020","method":"health","params":{}})" << '\n';
      embStream << R"({"v":1,"id":"00000000-0021-7000-8000-000000000021","method":"embeddings.models.list","params":{}})" << '\n';
      embStream << "{\"v\":1,\"id\":\"00000000-0022-7000-8000-000000000022\","
                   "\"method\":\"embeddings.upsert\",\"params\":{\"schemaVersion\":1,\"items\":["
                   "{\"imageId\":\"" + importedImageId + "\",\"modelId\":\"siglip-integration\","
                   "\"modelRevision\":\"v1\",\"vector\":[0.8,0.4,0.2,0.1],\"quantization\":\"fp16\"}]}}\n";
      embStream << R"({"v":1,"id":"00000000-0023-7000-8000-000000000023","method":"embeddings.search","params":{"schemaVersion":1,"modelId":"siglip-integration","modelRevision":"v1","queryText":"sunset beach","limit":5}})" << '\n';
      embStream << "{\"v\":1,\"id\":\"00000000-0024-7000-8000-000000000024\","
                   "\"method\":\"embeddings.search\",\"params\":{\"schemaVersion\":1,"
                   "\"modelId\":\"siglip-integration\",\"modelRevision\":\"v1\","
                   "\"referenceImagePath\":\"" + tagger::core::pathToPortableUtf8(image) +
                   "\",\"limit\":5}}\n";
      embStream << R"({"v":1,"id":"00000000-0025-7000-8000-000000000025","method":"embeddings.deleteModel","params":{"schemaVersion":1,"modelId":"siglip-integration","modelRevision":"v1"}})" << '\n';
      embStream << R"({"v":1,"id":"00000000-0026-7000-8000-000000000026","method":"embeddings.index","params":{"schemaVersion":1,"modelId":"siglip-integration","modelRevision":"v1","batchSize":4,"requestedBackend":"onnxCpu"}})" << '\n';
    }
    require(runBackend(fs::absolute(argv[1]), database, modelRoot, embInput,
                       embOutput, embErrors) == 0,
            "semantic embedding backend run did not exit cleanly");
    {
      std::ifstream embOutputStream(embOutput);
      std::string embLine;
      std::size_t embResponses = 0;
      while (std::getline(embOutputStream, embLine)) {
        const Json::Value frame = parse(embLine);
        if (frame.isMember("event")) continue;
        require(frame["ok"].asBool(),
                "semantic embedding RPC failed: " + frame.toStyledString());
        const std::string id = frame["id"].asString();
        if (id == "00000000-0020-7000-8000-000000000020") {
          bool hasTextCap = false;
          bool hasIndexCap = false;
          for (const auto& cap : frame["result"]["capabilities"]) {
            if (cap.asString() == "embeddings.textSearch.v1") hasTextCap = true;
            if (cap.asString() == "embeddings.index.v1") hasIndexCap = true;
          }
          require(hasTextCap && hasIndexCap,
                  "production health did not advertise textSearch/index embedding capabilities");
        } else if (id == "00000000-0021-7000-8000-000000000021") {
          require(frame["result"]["models"].size() == 1 &&
                      frame["result"]["models"][0]["modelId"].asString() == "siglip-integration" &&
                      frame["result"]["models"][0]["installed"].asBool() &&
                      frame["result"]["models"][0]["supportsTextSearch"].asBool(),
                  "production embeddings.models.list did not discover installed synthetic package");
        } else if (id == "00000000-0023-7000-8000-000000000023") {
          require(frame["result"]["dimension"].asUInt64() == 4 &&
                      frame["result"]["hits"].size() == 1 &&
                      frame["result"]["hits"][0]["image"]["imageId"].asString() == importedImageId,
                  "production queryText semantic search failed");
        } else if (id == "00000000-0024-7000-8000-000000000024") {
          require(frame["result"]["dimension"].asUInt64() == 4 &&
                      frame["result"]["hits"].size() == 1 &&
                      frame["result"]["hits"][0]["image"]["imageId"].asString() == importedImageId,
                  "production referenceImagePath semantic search failed");
        } else if (id == "00000000-0026-7000-8000-000000000026") {
          require(!frame["result"]["alreadyIndexed"].asBool() &&
                      frame["result"]["missingCount"].asUInt64() == 1 &&
                      frame["result"]["job"]["type"].asString() == "embeddings.index",
                  "production embeddings.index did not create job");
        }
        ++embResponses;
      }
      require(embResponses == 7, "expected 7 semantic embedding RPC responses");
    }
    }

    fs::remove_all(root);
    std::cout << "local_backend_integration_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::error_code ignored;
    fs::remove_all(root, ignored);
    std::cerr << "local_backend_integration_test failed: " << error.what() << '\n';
    return 1;
  }
}
