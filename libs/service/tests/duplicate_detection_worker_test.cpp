#include "tagger/service/duplicate_detection_worker.hpp"

#include <json/json.h>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <array>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <vector>

#include "tagger/core/uuid.hpp"
#include "tagger/service/desktop_image_import.hpp"
#include "tagger/service/local_service.hpp"

namespace {
namespace fs = std::filesystem;
using namespace std::chrono_literals;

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
  for (int attempt = 0; attempt < 2000; ++attempt) {
    const auto job = database.findJob(id);
    if (job && (job->status == tagger::catalog::JobStatus::succeeded ||
                job->status == tagger::catalog::JobStatus::failed)) {
      return *job;
    }
    std::this_thread::sleep_for(10ms);
  }
  throw std::runtime_error("duplicate detection job did not finish");
}

std::string payload(const std::vector<std::string>& imageIds,
                    std::string_view standard = "strict") {
  Json::Value value(Json::objectValue);
  value["imageIds"] = Json::arrayValue;
  for (const auto& id : imageIds) value["imageIds"].append(id);
  value["standard"] = std::string(standard);
  Json::StreamWriterBuilder builder;
  builder["indentation"] = "";
  return Json::writeString(builder, value);
}

bool containsAll(const tagger::catalog::DuplicateGroup& group,
                 std::initializer_list<std::string_view> ids) {
  for (const auto id : ids) {
    if (std::ranges::none_of(group.members, [&](const auto& member) {
          return member.imageUuid == id;
        })) return false;
  }
  return true;
}

class CountingDecoder final : public tagger::inference::ImageDecoder {
 public:
  explicit CountingDecoder(const tagger::inference::ImageDecoder& delegate)
      : delegate_(delegate) {}

  tagger::inference::InspectedImageFile inspect(
      const fs::path& path,
      const tagger::inference::ImageDecodeLimits& limits) const override {
    return delegate_.inspect(path, limits);
  }

  tagger::inference::DecodedImage decodeFirstFrame(
      const fs::path& path,
      const tagger::inference::ImageDecodeLimits& limits) const override {
    ++decodeCount;
    return delegate_.decodeFirstFrame(path, limits);
  }

  mutable std::size_t decodeCount = 0;

 private:
  const tagger::inference::ImageDecoder& delegate_;
};

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "duplicate_detection_worker_test requires an image fixture\n";
    return 2;
  }
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path root = fs::temp_directory_path() /
                        ("tagger-duplicate-worker-" + std::to_string(nonce));
  try {
    fs::create_directories(root);
    {
    const fs::path firstPath = fs::absolute(root / "first.png");
    const fs::path secondPath = fs::absolute(root / "second.png");
    fs::copy_file(fs::absolute(argv[1]), firstPath);
    fs::copy_file(fs::absolute(argv[1]), secondPath);

    const cv::Mat original = cv::imread(firstPath.string(), cv::IMREAD_COLOR);
    require(!original.empty(), "duplicate fixture could not be decoded");
    cv::Mat resized;
    cv::resize(original, resized,
               {std::max(8, original.cols * 2), std::max(8, original.rows * 2)},
               0.0, 0.0, cv::INTER_CUBIC);
    const fs::path variantPath = fs::absolute(root / "variant.jpg");
    require(cv::imwrite(variantPath.string(), resized,
                        {cv::IMWRITE_JPEG_QUALITY, 72}),
            "duplicate variant could not be encoded");
    cv::Mat unrelated(original.rows, original.cols, CV_8UC3,
                      cv::Scalar(15, 220, 40));
    const fs::path unrelatedPath = fs::absolute(root / "unrelated.png");
    require(cv::imwrite(unrelatedPath.string(), unrelated),
            "unrelated fixture could not be encoded");

    const fs::path databasePath = fs::absolute(root / "catalog.sqlite3");
    auto database = tagger::catalog::CatalogDatabase::open(databasePath);
    const auto& decoder = tagger::inference::opencvImageDecoder();
    const auto first = tagger::service::importDesktopImage(
        database, decoder, firstPath, std::nullopt, 1000).persisted.imageUuid;
    const auto second = tagger::service::importDesktopImage(
        database, decoder, secondPath, std::nullopt, 1001).persisted.imageUuid;
    const auto variant = tagger::service::importDesktopImage(
        database, decoder, variantPath, std::nullopt, 1002).persisted.imageUuid;
    const auto unrelatedId = tagger::service::importDesktopImage(
        database, decoder, unrelatedPath, std::nullopt, 1003).persisted.imageUuid;
    const std::vector<std::string> imageIds{first, second, variant, unrelatedId};
    database.excludeDuplicatePair(first, variant, 1004);

    std::size_t eventCount = 0;
    CountingDecoder countingDecoder(decoder);
    tagger::service::DuplicateDetectionWorker worker(
        databasePath, countingDecoder,
        [&](std::string_view event, std::string_view) {
          if (event == "job.updated") ++eventCount;
        });
    worker.start();
    tagger::catalog::NewJob job;
    job.uuid = uuid(2000, 1);
    job.type = std::string(tagger::service::kDuplicateDetectionJobType);
    job.total = imageIds.size();
    job.payloadJson = payload(imageIds);
    job.createdAt = 2000;
    static_cast<void>(database.createJob(job));
    worker.notify();
    const auto terminal = awaitTerminal(database, job.uuid);
    require(terminal.status == tagger::catalog::JobStatus::succeeded &&
                terminal.completed == imageIds.size(),
            "duplicate detection job did not succeed");
    require(countingDecoder.decodeCount == imageIds.size(),
            "initial duplicate scan did not decode every image");
    tagger::service::LocalService service(database, &countingDecoder);
    std::istringstream response(service.searchFingerprintsJson(
        "{\"schemaVersion\":1,\"imageId\":\"" + first + "\",\"limit\":10}"));
    Json::Value matches;
    response >> matches;
    const auto& hits = matches["hits"];
    require(matches["referenceIndexed"].asBool() && matches["compared"].asUInt() == 2 &&
                hits.size() == 2 && hits[0]["image"]["imageId"].asString() == second &&
                hits[0]["sameContentHash"].asBool() && hits[0]["differingBits"].asInt() == 0 &&
                hits[1]["image"]["imageId"].asString() == unrelatedId &&
                !hits[1]["sameContentHash"].asBool() && countingDecoder.decodeCount == imageIds.size(),
            "similarity search did not reuse worker fingerprints or honor pair exclusions");
    const auto groups = database.listDuplicateGroups(
        tagger::catalog::DuplicateGroupStatus::candidate, 100);
    require(std::ranges::any_of(groups, [&](const auto& group) {
              return group.algorithm == "sha256-exact" &&
                     containsAll(group, {first, second});
            }),
            "exact duplicate group was not created");
    require(std::ranges::any_of(groups, [&](const auto& group) {
              return group.algorithm == "phash-dhash-center-strict" &&
                     containsAll(group, {second, variant});
            }),
            "visual duplicate candidate was not created");
    require(std::ranges::none_of(groups, [&](const auto& group) {
              return group.algorithm == "phash-dhash-center-strict" &&
                     containsAll(group, {first, variant});
            }),
            "excluded visual pair was recreated");
    require(std::ranges::none_of(groups, [&](const auto& group) {
              return containsAll(group, {first, unrelatedId});
            }),
            "unrelated image was included in a duplicate group");

    tagger::catalog::NewJob repeated = job;
    repeated.uuid = uuid(2001, 2);
    repeated.createdAt = 2001;
    static_cast<void>(database.createJob(repeated));
    worker.notify();
    require(awaitTerminal(database, repeated.uuid).status ==
                tagger::catalog::JobStatus::succeeded,
            "repeated duplicate detection failed");
    require(database.listDuplicateGroups(
                tagger::catalog::DuplicateGroupStatus::candidate, 100).size() ==
                groups.size(),
            "repeated duplicate detection created duplicate groups");
    require(countingDecoder.decodeCount == imageIds.size(),
            "repeated duplicate scan did not reuse cached fingerprints");

    tagger::catalog::NewJob variantsJob;
    variantsJob.uuid = uuid(2002, 3);
    variantsJob.type = std::string(tagger::service::kDuplicateDetectionJobType);
    variantsJob.total = 2;
    variantsJob.payloadJson = payload({second, variant}, "variants");
    variantsJob.createdAt = 2002;
    static_cast<void>(database.createJob(variantsJob));
    worker.notify();
    require(awaitTerminal(database, variantsJob.uuid).status ==
                tagger::catalog::JobStatus::succeeded,
            "variant-standard duplicate detection failed");
    require(std::ranges::any_of(database.listDuplicateGroups(
                tagger::catalog::DuplicateGroupStatus::candidate, 100),
              [&](const auto& group) {
                return group.algorithm == "phash-dhash-center-variants" &&
                       containsAll(group, {second, variant});
              }),
            "variant-standard candidate was not created");

    fs::last_write_time(unrelatedPath,
                        fs::last_write_time(unrelatedPath) + 2s);
    tagger::catalog::NewJob changedAssetJob;
    changedAssetJob.uuid = uuid(2003, 4);
    changedAssetJob.type = std::string(tagger::service::kDuplicateDetectionJobType);
    changedAssetJob.total = 2;
    changedAssetJob.payloadJson = payload({first, unrelatedId});
    changedAssetJob.createdAt = 2003;
    static_cast<void>(database.createJob(changedAssetJob));
    worker.notify();
    require(awaitTerminal(database, changedAssetJob.uuid).status ==
                tagger::catalog::JobStatus::succeeded,
            "changed asset duplicate detection failed");
    require(countingDecoder.decodeCount == imageIds.size(),
            "changed asset bypassed catalog identity validation");

    cv::Mat largeGroupSource(48, 64, CV_8UC3);
    for (int row = 0; row < largeGroupSource.rows; ++row) {
      for (int column = 0; column < largeGroupSource.cols; ++column) {
        largeGroupSource.at<cv::Vec3b>(row, column) = cv::Vec3b(
            static_cast<std::uint8_t>((row * 5 + column * 3) % 256),
            static_cast<std::uint8_t>((row * 11 + column) % 256),
            static_cast<std::uint8_t>((row + column * 7) % 256));
      }
    }
    const fs::path largeGroupBase = fs::absolute(root / "large-group-0.png");
    require(cv::imwrite(largeGroupBase.string(), largeGroupSource),
            "large exact group fixture could not be encoded");
    std::vector<std::string> largeGroupIds;
    largeGroupIds.reserve(101);
    for (int index = 0; index < 101; ++index) {
      const fs::path path = fs::absolute(
          root / ("large-group-" + std::to_string(index) + ".png"));
      if (index != 0) fs::copy_file(largeGroupBase, path);
      largeGroupIds.push_back(tagger::service::importDesktopImage(
          database, decoder, path, std::nullopt, 3000 + index).persisted.imageUuid);
    }
    tagger::catalog::NewJob largeGroupJob;
    largeGroupJob.uuid = uuid(4000, 3);
    largeGroupJob.type = std::string(tagger::service::kDuplicateDetectionJobType);
    largeGroupJob.total = largeGroupIds.size();
    largeGroupJob.payloadJson = payload(largeGroupIds);
    largeGroupJob.createdAt = 4000;
    static_cast<void>(database.createJob(largeGroupJob));
    worker.notify();
    require(awaitTerminal(database, largeGroupJob.uuid).status ==
                tagger::catalog::JobStatus::succeeded,
            "large duplicate detection job failed");
    const std::unordered_set<std::string> expectedLargeGroupIds(
        largeGroupIds.begin(), largeGroupIds.end());
    std::unordered_set<std::string> coveredLargeGroupIds;
    std::size_t largeExactGroupCount = 0;
    for (const auto& group : database.listDuplicateGroups(
             tagger::catalog::DuplicateGroupStatus::candidate, 500)) {
      if (group.algorithm != "sha256-exact" ||
          std::ranges::none_of(group.members, [&](const auto& member) {
            return expectedLargeGroupIds.contains(member.imageUuid);
          })) {
        continue;
      }
      ++largeExactGroupCount;
      require(group.members.size() <= 100,
              "duplicate group exceeded repository member limit");
      for (const auto& member : group.members) {
        coveredLargeGroupIds.insert(member.imageUuid);
      }
    }
    require(largeExactGroupCount == 2 &&
                coveredLargeGroupIds.size() == largeGroupIds.size(),
            "large exact duplicate group chunking orphaned members");
    require(eventCount >= 4, "duplicate worker did not emit lifecycle events");
    worker.stop();
    }
    fs::remove_all(root);
    std::cout << "duplicate_detection_worker_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::error_code ignored;
    fs::remove_all(root, ignored);
    std::cerr << "duplicate_detection_worker_test failed: " << error.what() << '\n';
    return 1;
  }
}
