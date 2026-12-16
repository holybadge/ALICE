#include "tagger/service/desktop_image_import.hpp"
#include "tagger/service/thumbnail_worker.hpp"

#include <json/json.h>

#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

#include "tagger/core/uuid.hpp"
#include "tagger/inference/image_decoder.hpp"

namespace {
namespace fs = std::filesystem;
using namespace std::chrono_literals;

class SlowThumbnailCache final : public tagger::service::ThumbnailCache {
 public:
  std::optional<tagger::service::CachedThumbnail> read(
      const tagger::catalog::DesktopImageAssetReference&,
      tagger::service::ThumbnailProfile) const override {
    return std::nullopt;
  }

  void create(
      const tagger::catalog::DesktopImageAssetReference&,
      tagger::service::ThumbnailProfile profile) const override {
    lastProfile_.store(static_cast<int>(profile));
    const int active = active_.fetch_add(1) + 1;
    int observed = maximumActive_.load();
    while (active > observed &&
           !maximumActive_.compare_exchange_weak(observed, active)) {
    }
    const auto rendezvousDeadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (active_.load() < 6 &&
           std::chrono::steady_clock::now() < rendezvousDeadline) {
      std::this_thread::sleep_for(1ms);
    }
    std::this_thread::sleep_for(20ms);
    active_.fetch_sub(1);
  }

  tagger::service::RenderedPreview renderPreview(
      const tagger::catalog::DesktopImageAssetReference&) const override {
    return {};
  }

  void erase(const tagger::catalog::DesktopImageAssetReference&) const noexcept override {}

  [[nodiscard]] int maximumActive() const { return maximumActive_.load(); }
  [[nodiscard]] tagger::service::ThumbnailProfile lastProfile() const {
    return static_cast<tagger::service::ThumbnailProfile>(lastProfile_.load());
  }

 private:
  mutable std::atomic<int> active_{0};
  mutable std::atomic<int> maximumActive_{0};
  mutable std::atomic<int> lastProfile_{
      static_cast<int>(tagger::service::ThumbnailProfile::balanced)};
};

void require(bool condition, std::string_view message) {
  if (!condition) throw std::runtime_error(std::string(message));
}

std::string uuid(std::uint64_t timestamp, std::uint8_t discriminator) {
  std::array<std::uint8_t, 10> random{};
  random.back() = discriminator;
  return tagger::core::uuidV7FromParts(timestamp, random);
}

tagger::catalog::Job awaitTerminal(tagger::catalog::CatalogDatabase& database,
                                   std::string_view id) {
  for (int attempt = 0; attempt < 200; ++attempt) {
    const auto job = database.findJob(id);
    if (job && (job->status == tagger::catalog::JobStatus::succeeded ||
                job->status == tagger::catalog::JobStatus::failed)) {
      return *job;
    }
    std::this_thread::sleep_for(10ms);
  }
  throw std::runtime_error("thumbnail job did not reach a terminal state");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "thumbnail_worker_test requires a PNG fixture\n";
    return 2;
  }
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path root = fs::temp_directory_path() /
                        ("tagger-thumbnail-" + std::to_string(nonce));
  try {
    fs::create_directories(root);
    const auto economySpec = tagger::service::thumbnailProfileSpec(
        tagger::service::ThumbnailProfile::economy);
    const auto balancedSpec = tagger::service::thumbnailProfileSpec(
        tagger::service::ThumbnailProfile::balanced);
    const auto qualitySpec = tagger::service::thumbnailProfileSpec(
        tagger::service::ThumbnailProfile::quality);
    require(economySpec.maximumEdge == 384 && economySpec.jpegQuality == 50 &&
                balancedSpec.maximumEdge == 640 && balancedSpec.jpegQuality == 58 &&
                qualitySpec.maximumEdge == 768 && qualitySpec.jpegQuality == 70,
            "thumbnail profile specifications changed unexpectedly");
    const fs::path source = fs::absolute(root / "source.png");
    fs::copy_file(fs::absolute(argv[1]), source);
    const fs::path databasePath = fs::absolute(root / "catalog.sqlite3");
    {
    auto database = tagger::catalog::CatalogDatabase::open(databasePath);
    const auto imported = tagger::service::importDesktopImage(
        database, tagger::inference::opencvImageDecoder(), source, std::nullopt,
        1000);
    const auto asset = database.findDesktopImageAsset(imported.persisted.imageUuid);
    require(asset.has_value(), "imported desktop asset was not found");

#if defined(TAGGER_TEST_VIPS_CACHE)
    auto cache = tagger::service::createVipsThumbnailCache(
        fs::absolute(root / "cache"));
#else
    auto cache = tagger::service::createOpenCvThumbnailCache(
        fs::absolute(root / "cache"), tagger::inference::opencvImageDecoder());
#endif
    require(!cache->read(*asset), "thumbnail unexpectedly existed before creation");
    require(!cache->resolvePath(*asset),
            "thumbnail path unexpectedly resolved before creation");
    cache->create(*asset);
    const auto direct = cache->read(*asset);
    const auto resolved = cache->resolvePath(*asset);
    require(direct && direct->mimeType == "image/jpeg" &&
                direct->bytes.size() > 2 && direct->bytes[0] == 0xff &&
                direct->bytes[1] == 0xd8,
            "thumbnail cache did not contain a JPEG");
    require(resolved && resolved->mimeType == "image/jpeg" &&
                resolved->fileSize == direct->bytes.size() &&
                fs::is_regular_file(resolved->path),
            "thumbnail resolvePath did not match cached JPEG on disk");
    const fs::path directPath = fs::absolute(root / "thumbnail.jpg");
    {
      std::ofstream stream(directPath, std::ios::binary);
      stream.write(reinterpret_cast<const char*>(direct->bytes.data()),
                   static_cast<std::streamsize>(direct->bytes.size()));
    }
    const auto decoded =
        tagger::inference::opencvImageDecoder().decodeFirstFrame(directPath);
    require(std::max(decoded.width, decoded.height) <=
                tagger::service::kThumbnailMaximumEdge,
            "thumbnail maximum edge is too large");
    require(decoded.width <= decoded.height *
                                 tagger::service::kThumbnailMaximumAspectRatio &&
                decoded.height <= decoded.width *
                                      tagger::service::kThumbnailMaximumAspectRatio,
            "thumbnail aspect ratio exceeds the visible UI range");
    require(!cache->read(*asset, tagger::service::ThumbnailProfile::economy) &&
                !cache->read(*asset, tagger::service::ThumbnailProfile::quality),
            "thumbnail profiles unexpectedly shared a cache identity");
    cache->create(*asset, tagger::service::ThumbnailProfile::economy);
    cache->create(*asset, tagger::service::ThumbnailProfile::quality);
    require(cache->read(*asset, tagger::service::ThumbnailProfile::economy) &&
                cache->read(*asset, tagger::service::ThumbnailProfile::quality),
            "thumbnail profile cache entries were not created independently");
    cache->erase(*asset);
    require(!cache->read(*asset, tagger::service::ThumbnailProfile::economy) &&
                !cache->read(*asset, tagger::service::ThumbnailProfile::balanced) &&
                !cache->read(*asset, tagger::service::ThumbnailProfile::quality),
            "thumbnail erase did not remove every profile");
    cache->create(*asset);

    const auto originalTime = fs::last_write_time(source);
    fs::last_write_time(source, originalTime + 2s);
    require(!cache->read(*asset),
            "thumbnail identity did not include current source modification time");

    Json::Value payload(Json::objectValue);
    payload["imageIds"] = Json::arrayValue;
    payload["imageIds"].append(imported.persisted.imageUuid);
    Json::StreamWriterBuilder builder;
    builder["indentation"] = "";
    tagger::catalog::NewJob job;
    job.uuid = uuid(1001, 1);
    job.type = std::string(tagger::service::kThumbnailJobType);
    job.total = 1;
    job.payloadJson = Json::writeString(builder, payload);
    job.createdAt = 1001;
    static_cast<void>(database.createJob(job));

    std::atomic<std::size_t> eventCount = 0;
    tagger::service::ThumbnailWorker worker(
        databasePath, *cache,
        [&eventCount](std::string_view event, std::string_view) {
          if (event == "job.updated") ++eventCount;
        });
    worker.start();
    worker.notify();
    const auto terminal = awaitTerminal(database, job.uuid);
    require(terminal.status == tagger::catalog::JobStatus::succeeded &&
                terminal.completed == 1 && terminal.total == 1,
            "thumbnail worker progress is incorrect");
    require(eventCount.load() >= 3,
            "thumbnail worker did not emit lifecycle events");
    worker.stop();

    Json::Value parallelPayload(Json::objectValue);
    parallelPayload["imageIds"] = Json::arrayValue;
    parallelPayload["profile"] = "quality";
    for (int index = 0; index < 8; ++index) {
      const fs::path copy = fs::absolute(
          root / ("parallel-" + std::to_string(index) + ".png"));
      fs::copy_file(source, copy);
      const auto item = tagger::service::importDesktopImage(
          database, tagger::inference::opencvImageDecoder(), copy,
          std::nullopt, 2000 + index);
      parallelPayload["imageIds"].append(item.persisted.imageUuid);
    }
    tagger::catalog::NewJob parallelJob;
    parallelJob.uuid = uuid(2009, 2);
    parallelJob.type = std::string(tagger::service::kThumbnailJobType);
    parallelJob.total = 8;
    parallelJob.payloadJson = Json::writeString(builder, parallelPayload);
    parallelJob.createdAt = 2009;
    static_cast<void>(database.createJob(parallelJob));

    SlowThumbnailCache slowCache;
    std::atomic<bool> emittedIntermediateProgress = false;
    tagger::service::ThumbnailWorker parallelWorker(
        databasePath, slowCache,
        [&emittedIntermediateProgress](std::string_view event,
                                       std::string_view data) {
          if (event == "job.updated" &&
              data.find("\"status\":\"running\"") != std::string_view::npos &&
              data.find("\"completed\":6") != std::string_view::npos) {
            emittedIntermediateProgress = true;
          }
        });
    parallelWorker.start();
    parallelWorker.notify();
    const auto parallelTerminal = awaitTerminal(database, parallelJob.uuid);
    parallelWorker.stop();
    require(parallelTerminal.status == tagger::catalog::JobStatus::succeeded &&
                parallelTerminal.completed == 8,
            "parallel thumbnail job did not complete");
    require(slowCache.maximumActive() == 6,
            "thumbnail generation did not use bounded six-way concurrency");
    require(slowCache.lastProfile() == tagger::service::ThumbnailProfile::quality,
            "thumbnail worker ignored the requested profile");
    require(emittedIntermediateProgress.load(),
            "thumbnail worker did not publish incremental readiness");

    for (const auto& entry : fs::recursive_directory_iterator(root / "cache")) {
      require(entry.path().filename().string().find(".tmp-") == std::string::npos,
              "thumbnail cache left a temporary file");
    }
    }
    fs::remove_all(root);
    std::cout << "thumbnail_worker_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::error_code ignored;
    fs::remove_all(root, ignored);
    std::cerr << "thumbnail_worker_test failed: " << error.what() << '\n';
    return 1;
  }
}
