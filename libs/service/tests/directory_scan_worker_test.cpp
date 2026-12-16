#include "tagger/service/directory_scan_worker.hpp"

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

void require(bool condition, std::string_view message) {
  if (!condition) throw std::runtime_error(std::string(message));
}

class ConcurrentProbeDecoder final : public tagger::inference::ImageDecoder {
 public:
  explicit ConcurrentProbeDecoder(const tagger::inference::ImageDecoder& delegate)
      : delegate_(delegate) {}

  tagger::inference::InspectedImageFile inspect(
      const fs::path& path,
      const tagger::inference::ImageDecodeLimits& limits) const override {
    Activity activity(*this);
    return delegate_.inspect(path, limits);
  }

  tagger::inference::DecodedImage decodeFirstFrame(
      const fs::path& path,
      const tagger::inference::ImageDecodeLimits& limits) const override {
    Activity activity(*this);
    ++decodeCalls_;
    return delegate_.decodeFirstFrame(path, limits);
  }

  [[nodiscard]] int peak() const { return peak_.load(); }
  [[nodiscard]] int decodeCalls() const { return decodeCalls_.load(); }

 private:
  class Activity {
   public:
    explicit Activity(const ConcurrentProbeDecoder& owner) : owner_(owner) {
      const int active = owner_.active_.fetch_add(1) + 1;
      int peak = owner_.peak_.load();
      while (peak < active &&
             !owner_.peak_.compare_exchange_weak(peak, active)) {}
      std::this_thread::sleep_for(8ms);
    }
    ~Activity() { owner_.active_.fetch_sub(1); }

   private:
    const ConcurrentProbeDecoder& owner_;
  };

  const tagger::inference::ImageDecoder& delegate_;
  mutable std::atomic<int> active_{0};
  mutable std::atomic<int> peak_{0};
  mutable std::atomic<int> decodeCalls_{0};
};

std::string uuid(std::uint64_t timestamp, std::uint8_t discriminator) {
  std::array<std::uint8_t, 10> random{};
  random.back() = discriminator;
  return tagger::core::uuidV7FromParts(timestamp, random);
}

tagger::catalog::NewJob scanJob(std::string id, const fs::path& root,
                                std::int64_t createdAt,
                                std::optional<std::string> collection = std::nullopt) {
  Json::Value payload(Json::objectValue);
  payload["root"] = root.generic_string();
  payload["collectionId"] = collection ? Json::Value(*collection) : Json::Value();
  payload["importedAt"] = Json::Int64(createdAt);
  Json::StreamWriterBuilder builder;
  builder["indentation"] = "";
  tagger::catalog::NewJob job;
  job.uuid = std::move(id);
  job.type = std::string(tagger::service::kDirectoryScanJobType);
  job.payloadJson = Json::writeString(builder, payload);
  job.createdAt = createdAt;
  return job;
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
  throw std::runtime_error("directory scan did not reach a terminal state");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "directory_scan_worker_test requires a PNG fixture\n";
    return 2;
  }
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path root = fs::temp_directory_path() /
                        ("tagger-directory-scan-" + std::to_string(nonce));
  try {
    const fs::path images = fs::absolute(root / "images");
    fs::create_directories(images / "nested");
    fs::copy_file(fs::absolute(argv[1]), images / "b.png");
    fs::copy_file(fs::absolute(argv[1]), images / "nested" / "a.png");
    for (int index = 0; index < 32; ++index) {
      fs::copy_file(fs::absolute(argv[1]),
                    images / ("bulk-" + std::to_string(index) + ".png"));
    }
    std::ofstream(images / "not-an-image.png") << "invalid";
    std::error_code symlinkError;
    fs::create_directory_symlink(images / "nested", images / "linked", symlinkError);

    const fs::path databasePath = fs::absolute(root / "catalog.sqlite3");
    {
    auto database = tagger::catalog::CatalogDatabase::open(databasePath);
    const std::string unrelated = uuid(1000, 1);
    tagger::catalog::NewJob other;
    other.uuid = unrelated;
    other.type = "inference";
    other.payloadJson = "{}";
    other.createdAt = 1000;
    static_cast<void>(database.createJob(other));

    std::atomic<std::size_t> eventCount = 0;
    ConcurrentProbeDecoder decoder(tagger::inference::opencvImageDecoder());
    tagger::service::DirectoryScanWorker worker(
        databasePath, decoder,
        [&eventCount](std::string_view event, std::string_view) {
          if (event == "job.updated") ++eventCount;
        });
    worker.start();

    const std::string firstId = uuid(1001, 2);
    static_cast<void>(database.createJob(scanJob(firstId, images, 1001)));
    worker.notify();
    const auto first = awaitTerminal(database, firstId);
    require(first.status == tagger::catalog::JobStatus::succeeded &&
                first.completed == 35 && first.total == 35,
            "first directory scan progress is incorrect");
    require(database.findJob(unrelated)->status ==
                tagger::catalog::JobStatus::queued,
            "directory scan worker claimed an unrelated job");
    require(decoder.peak() >= 2,
            "directory scan did not prepare images concurrently");
    require(decoder.peak() <= 4,
            "directory scan exceeded the bounded preparation concurrency");

    tagger::catalog::CatalogImageQuery query;
    query.limit = 100;
    const auto firstPage = database.queryImages(query);
    require(firstPage.items.size() == 34,
            "directory scan did not import exactly the valid non-symlink files");
    require(decoder.decodeCalls() == 34, "first scan did not decode each valid file once");

    const std::string secondId = uuid(1002, 3);
    const auto collection = uuid(1002, 8);
    static_cast<void>(database.createCollection(collection, "Repeated scan", 1002));
    static_cast<void>(database.createJob(scanJob(secondId, images, 1002, collection)));
    worker.notify();
    const auto second = awaitTerminal(database, secondId);
    require(second.status == tagger::catalog::JobStatus::succeeded,
            "repeated directory scan failed");
    require(database.queryImages(query).items.size() == 34,
            "repeated directory scan was not idempotent");
    require(decoder.decodeCalls() == 34 && database.collectionImageCount(collection) == 34,
            "repeated scan decoded unchanged files or lost new membership");
    fs::last_write_time(images / "nested" / "a.png",
                        fs::last_write_time(images / "nested" / "a.png") + 2s);
    fs::remove(images / "b.png");
    const std::string reconcileId = uuid(1003, 4);
    static_cast<void>(database.createJob(scanJob(reconcileId, images, 1003)));
    worker.notify();
    require(awaitTerminal(database, reconcileId).status ==
                tagger::catalog::JobStatus::succeeded,
            "availability reconciliation scan failed");
    require(decoder.decodeCalls() == 35,
            "scan did not reanalyze exactly the changed source");
    tagger::catalog::CatalogImageQuery missingQuery;
    missingQuery.limit = 100;
    missingQuery.availability = {"missing"};
    const auto missingCount = database.queryImages(missingQuery).items.size();
    if (missingCount != 1) {
      tagger::catalog::CatalogImageQuery diagnosticQuery;
      diagnosticQuery.limit = 100;
      const auto diagnosticPage = database.queryImages(diagnosticQuery);
      std::string removedAvailability = "not_found";
      for (const auto& image : diagnosticPage.items) {
        if (image.displayName == "b.png") {
          removedAvailability = image.availability;
          break;
        }
      }
      throw std::runtime_error(
          "removed source was not reconciled as missing (missing=" +
          std::to_string(missingCount) + ", actual=" + removedAvailability +
          ")");
    }
    fs::copy_file(fs::absolute(argv[1]), images / "b.png");
    const auto restoredId = uuid(1004, 5);
    static_cast<void>(database.createJob(scanJob(restoredId, images, 1004)));
    worker.notify();
    require(awaitTerminal(database, restoredId).status ==
                tagger::catalog::JobStatus::succeeded && decoder.decodeCalls() == 36 &&
                database.queryImages(missingQuery).items.empty(),
            "restored missing source was not completely validated and made available");
    require(eventCount.load() >= 6, "directory scan did not emit lifecycle events");

    worker.stop();
    }
    fs::remove_all(root);
    std::cout << "directory_scan_worker_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::error_code ignored;
    fs::remove_all(root, ignored);
    std::cerr << "directory_scan_worker_test failed: " << error.what() << '\n';
    return 1;
  }
}
