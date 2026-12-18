#include "tagger/service/duplicate_detection_worker.hpp"

#include <json/json.h>
#include <openssl/evp.h>
#include <openssl/sha.h>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <numeric>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "tagger/catalog/catalog_database.hpp"
#include "tagger/core/uuid.hpp"
#include "tagger/service/desktop_asset.hpp"

namespace tagger::service {
namespace {

using catalog::ImageFingerprint;

struct ComputedFingerprint {
  std::string imageId;
  std::vector<std::uint8_t> exact;
  std::uint64_t phash = 0;
  std::uint64_t dhash = 0;
  std::uint64_t centerPhash = 0;
  double mean = 0.0;
  double deviation = 0.0;
};

enum class DuplicateStandard { strict, variants };

DuplicateStandard parseStandard(const Json::Value& value) {
  if (value == "strict") return DuplicateStandard::strict;
  if (value == "variants") return DuplicateStandard::variants;
  throw std::invalid_argument("duplicate detection standard is invalid");
}

std::int64_t nowMilliseconds() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

Json::Value parsePayload(std::string_view json) {
  Json::CharReaderBuilder builder;
  builder["collectComments"] = false;
  builder["rejectDupKeys"] = true;
  builder["failIfExtra"] = true;
  std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  Json::Value value;
  std::string errors;
  if (!reader->parse(json.data(), json.data() + json.size(), &value, &errors) ||
      !value.isObject() ||
      (value.getMemberNames() != std::vector<std::string>{"imageIds"} &&
       value.getMemberNames() != std::vector<std::string>{"imageIds", "standard"}) ||
      !value["imageIds"].isArray() || value["imageIds"].size() < 2 ||
      value["imageIds"].size() > 10000) {
    throw std::invalid_argument("duplicate detection payload is invalid");
  }
  if (value.isMember("standard")) static_cast<void>(parseStandard(value["standard"]));
  return value;
}

std::string writeJson(const Json::Value& value) {
  Json::StreamWriterBuilder builder;
  builder["indentation"] = "";
  return Json::writeString(builder, value);
}

std::string statusName(catalog::JobStatus status) {
  switch (status) {
    case catalog::JobStatus::queued: return "queued";
    case catalog::JobStatus::running: return "running";
    case catalog::JobStatus::paused: return "paused";
    case catalog::JobStatus::succeeded: return "succeeded";
    case catalog::JobStatus::failed: return "failed";
    case catalog::JobStatus::cancelled: return "cancelled";
  }
  throw std::logic_error("invalid duplicate detection job status");
}

std::vector<std::uint8_t> sha256File(const std::filesystem::path& path) {
  std::error_code error;
  const auto status = std::filesystem::symlink_status(path, error);
  if (error || !std::filesystem::is_regular_file(status) ||
      std::filesystem::is_symlink(status)) {
    throw std::runtime_error("duplicate source is not a regular file");
  }
  std::ifstream stream(path, std::ios::binary);
  if (!stream) throw std::runtime_error("duplicate source could not be opened");
  std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(
      EVP_MD_CTX_new(), EVP_MD_CTX_free);
  if (!context || EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr) != 1) {
    throw std::runtime_error("SHA-256 initialization failed");
  }
  std::vector<char> buffer(1024 * 1024);
  while (stream) {
    stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    const auto count = stream.gcount();
    if (count > 0 &&
        EVP_DigestUpdate(context.get(), buffer.data(),
                         static_cast<std::size_t>(count)) != 1) {
      throw std::runtime_error("SHA-256 update failed");
    }
  }
  if (!stream.eof()) throw std::runtime_error("duplicate source could not be read");
  std::vector<std::uint8_t> result(SHA256_DIGEST_LENGTH);
  unsigned int digestSize = 0;
  if (EVP_DigestFinal_ex(context.get(), result.data(), &digestSize) != 1 ||
      digestSize != result.size()) {
    throw std::runtime_error("SHA-256 finalization failed");
  }
  return result;
}

cv::Mat grayscale(const inference::DecodedImage& image) {
  int type = CV_8UC1;
  std::size_t channels = 1;
  if (image.pixelFormat == inference::PixelFormat::bgr8) {
    type = CV_8UC3;
    channels = 3;
  } else if (image.pixelFormat == inference::PixelFormat::bgra8) {
    type = CV_8UC4;
    channels = 4;
  }
  if (image.width == 0 || image.height == 0 ||
      image.pixels.size() != static_cast<std::uint64_t>(image.width) *
                                 image.height * channels) {
    throw std::invalid_argument("duplicate decoded image is invalid");
  }
  cv::Mat source(static_cast<int>(image.height), static_cast<int>(image.width),
                 type, const_cast<std::uint8_t*>(image.pixels.data()));
  cv::Mat gray;
  if (channels == 1) gray = source.clone();
  else if (channels == 3) cv::cvtColor(source, gray, cv::COLOR_BGR2GRAY);
  else cv::cvtColor(source, gray, cv::COLOR_BGRA2GRAY);
  return gray;
}

std::uint64_t perceptualHash(const cv::Mat& gray) {
  cv::Mat resized;
  cv::resize(gray, resized, {32, 32}, 0.0, 0.0, cv::INTER_AREA);
  cv::Mat values;
  resized.convertTo(values, CV_32F);
  cv::dct(values, values);
  std::array<float, 63> coefficients{};
  std::size_t offset = 0;
  for (int row = 0; row < 8; ++row) {
    for (int column = 0; column < 8; ++column) {
      if (row != 0 || column != 0) coefficients[offset++] = values.at<float>(row, column);
    }
  }
  auto medianValues = coefficients;
  std::nth_element(medianValues.begin(), medianValues.begin() + 31,
                   medianValues.end());
  const float median = medianValues[31];
  std::uint64_t result = 0;
  for (std::size_t index = 0; index < coefficients.size(); ++index) {
    if (coefficients[index] > median) result |= std::uint64_t{1} << index;
  }
  return result;
}

std::uint64_t differenceHash(const cv::Mat& gray) {
  cv::Mat resized;
  cv::resize(gray, resized, {9, 8}, 0.0, 0.0, cv::INTER_AREA);
  std::uint64_t result = 0;
  int bit = 0;
  for (int row = 0; row < 8; ++row) {
    for (int column = 0; column < 8; ++column, ++bit) {
      if (resized.at<std::uint8_t>(row, column) >
          resized.at<std::uint8_t>(row, column + 1)) {
        result |= std::uint64_t{1} << bit;
      }
    }
  }
  return result;
}

ComputedFingerprint computeFingerprint(
    const catalog::DesktopImageAssetReference& asset,
    const inference::ImageDecoder& decoder) {
  const auto decoded = decoder.decodeFirstFrame(asset.normalizedPath);
  const cv::Mat gray = grayscale(decoded);
  cv::Scalar mean;
  cv::Scalar deviation;
  cv::meanStdDev(gray, mean, deviation);
  const int side = std::min(gray.cols, gray.rows);
  const cv::Rect center((gray.cols - side) / 2, (gray.rows - side) / 2, side, side);
  return {asset.imageUuid, sha256File(asset.normalizedPath), perceptualHash(gray),
          differenceHash(gray), perceptualHash(gray(center)), mean[0],
          deviation[0]};
}

std::optional<ComputedFingerprint> reusableFingerprint(
    const catalog::DesktopImageAssetReference& asset,
    const std::optional<ImageFingerprint>& stored) {
  if (!stored || stored->exactHashAlgorithm != "sha256" ||
      stored->analysisVersion != kDuplicateFingerprintVersion ||
      stored->contentHash.size() != SHA256_DIGEST_LENGTH ||
      !asset.fileSize || !asset.modifiedAt ||
      !stored->perceptualHash || !stored->differenceHash ||
      !stored->centerPerceptualHash || !stored->mean || !stored->deviation ||
      stored->sourceFileSize != asset.fileSize ||
      stored->sourceModifiedAt != asset.modifiedAt ||
      !desktopAssetMatchesCurrentFile(asset)) {
    return std::nullopt;
  }
  return ComputedFingerprint{
      asset.imageUuid, stored->contentHash, *stored->perceptualHash,
      *stored->differenceHash, *stored->centerPerceptualHash, *stored->mean,
      *stored->deviation};
}

std::string hex(std::span<const std::uint8_t> bytes) {
  constexpr char digits[] = "0123456789abcdef";
  std::string result;
  result.reserve(bytes.size() * 2);
  for (const auto byte : bytes) {
    result.push_back(digits[byte >> 4]);
    result.push_back(digits[byte & 0x0f]);
  }
  return result;
}

std::string stableGroupId(std::string_view algorithm,
                          const std::vector<std::string>& members) {
  std::string identity(algorithm);
  for (const auto& member : members) {
    identity.push_back('\0');
    identity.append(member);
  }
  std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
  SHA256(reinterpret_cast<const unsigned char*>(identity.data()), identity.size(),
         digest.data());
  std::array<std::uint8_t, 10> random{};
  std::copy_n(digest.begin(), random.size(), random.begin());
  return core::uuidV7FromParts(1700000000000ULL, random);
}

void createGroupIfMissing(catalog::CatalogDatabase& database,
                          std::string_view algorithm,
                          const std::vector<ComputedFingerprint>& fingerprints,
                          std::vector<std::size_t> members,
                          std::int64_t createdAt) {
  std::sort(members.begin(), members.end(), [&](auto left, auto right) {
    return fingerprints[left].imageId < fingerprints[right].imageId;
  });
  std::size_t cursor = 0;
  while (cursor < members.size()) {
    std::vector<std::size_t> chunk;
    if (cursor != 0) chunk.push_back(members.front());
    const std::size_t capacity = 100 - chunk.size();
    const std::size_t end = std::min(members.size(), cursor + capacity);
    chunk.insert(chunk.end(), members.begin() + static_cast<std::ptrdiff_t>(cursor),
                 members.begin() + static_cast<std::ptrdiff_t>(end));
    cursor = end;
    std::vector<std::string> ids;
    for (const auto member : chunk) {
      ids.push_back(fingerprints[member].imageId);
    }
    if (ids.size() < 2) continue;
    if (std::unordered_set<std::string>(ids.begin(), ids.end()).size() !=
        ids.size()) {
      throw std::logic_error("duplicate candidate chunk contains repeated images");
    }
    const std::string groupId = stableGroupId(algorithm, ids);
    if (database.findDuplicateGroup(groupId)) continue;
    std::vector<catalog::DuplicateImageMatch> matches;
    matches.reserve(ids.size());
    const auto& anchor = fingerprints[chunk.front()];
    for (const auto member : chunk) {
      const auto& value = fingerprints[member];
      double distance = 0.0;
      if (algorithm != "sha256-exact") {
        distance = static_cast<double>(
            std::popcount(anchor.phash ^ value.phash) +
            std::popcount(anchor.dhash ^ value.dhash) +
            std::popcount(anchor.centerPhash ^ value.centerPhash)) / 192.0;
      }
      matches.push_back({value.imageId, distance});
    }
    try {
      static_cast<void>(database.createDuplicateGroup(
          {groupId, std::string(algorithm), kDuplicateFingerprintVersion,
           std::move(matches), std::nullopt, createdAt}));
    } catch (const std::invalid_argument&) {
      if (ids.size() <= 2) continue;
      for (std::size_t left = 0; left < chunk.size(); ++left) {
        for (std::size_t right = left + 1; right < chunk.size(); ++right) {
          const auto& a = fingerprints[chunk[left]];
          const auto& b = fingerprints[chunk[right]];
          if (algorithm != "sha256-exact" && a.exact == b.exact) continue;
          if (database.isDuplicatePairExcluded(a.imageId, b.imageId)) continue;
          const std::vector<std::string> pairIds{a.imageId, b.imageId};
          const std::string pairId = stableGroupId(algorithm, pairIds);
          if (database.findDuplicateGroup(pairId)) continue;
          double distance = 0.0;
          if (algorithm != "sha256-exact") {
            distance = static_cast<double>(
                std::popcount(a.phash ^ b.phash) +
                std::popcount(a.dhash ^ b.dhash) +
                std::popcount(a.centerPhash ^ b.centerPhash)) / 192.0;
          }
          static_cast<void>(database.createDuplicateGroup(
              {pairId, std::string(algorithm), kDuplicateFingerprintVersion,
               {{a.imageId, 0.0}, {b.imageId, distance}}, std::nullopt,
               createdAt}));
        }
      }
    } catch (const std::exception& error) {
      std::cerr << "failed to persist " << algorithm << " group " << groupId
                << " with " << ids.size() << " members: " << error.what()
                << '\n';
      throw;
    }
  }
}

class DisjointSet {
 public:
  explicit DisjointSet(std::size_t size) : parent_(size), rank_(size) {
    std::iota(parent_.begin(), parent_.end(), 0);
  }
  std::size_t find(std::size_t value) {
    if (parent_[value] != value) parent_[value] = find(parent_[value]);
    return parent_[value];
  }
  void merge(std::size_t left, std::size_t right) {
    left = find(left); right = find(right);
    if (left == right) return;
    if (rank_[left] < rank_[right]) std::swap(left, right);
    parent_[right] = left;
    if (rank_[left] == rank_[right]) ++rank_[left];
  }
 private:
  std::vector<std::size_t> parent_;
  std::vector<std::uint8_t> rank_;
};

void discoverGroups(catalog::CatalogDatabase& database,
                    const std::vector<ComputedFingerprint>& fingerprints,
                    DuplicateStandard standard,
                    std::int64_t createdAt) {
  std::map<std::string, std::vector<std::size_t>> exact;
  for (std::size_t index = 0; index < fingerprints.size(); ++index) {
    exact[hex(fingerprints[index].exact)].push_back(index);
  }
  for (const auto& [_, members] : exact) {
    if (members.size() < 2) continue;
    createGroupIfMissing(database, "sha256-exact", fingerprints, members, createdAt);
  }

  std::unordered_map<std::uint64_t, std::vector<std::size_t>> buckets;
  const auto addBands = [&](std::size_t index, std::uint64_t hash, int family) {
    for (int band = 0; band < 4; ++band) {
      const auto value = static_cast<std::uint16_t>(hash >> (band * 16));
      const std::uint64_t key = (static_cast<std::uint64_t>(family) << 48) |
                                (static_cast<std::uint64_t>(band) << 32) | value;
      buckets[key].push_back(index);
    }
  };
  for (std::size_t index = 0; index < fingerprints.size(); ++index) {
    addBands(index, fingerprints[index].phash, 0);
    addBands(index, fingerprints[index].dhash, 1);
    addBands(index, fingerprints[index].centerPhash, 2);
  }
  std::unordered_set<std::uint64_t> pairs;
  pairs.reserve(std::min<std::size_t>(fingerprints.size() * 48, 1'000'000));
  for (const auto& [_, members] : buckets) {
    if (members.size() > 512) continue;
    for (std::size_t i = 0; i < members.size(); ++i) {
      for (std::size_t j = i + 1; j < members.size(); ++j) {
        const auto [left, right] = std::minmax(members[i], members[j]);
        if (fingerprints[left].exact != fingerprints[right].exact) {
          pairs.insert((static_cast<std::uint64_t>(left) << 32) |
                       static_cast<std::uint64_t>(right));
        }
      }
    }
  }
  DisjointSet sets(fingerprints.size());
  for (const std::uint64_t packed : pairs) {
    const auto left = static_cast<std::size_t>(packed >> 32);
    const auto right = static_cast<std::size_t>(packed & 0xffffffffULL);
    const auto& a = fingerprints[left];
    const auto& b = fingerprints[right];
    const int p = std::popcount(a.phash ^ b.phash);
    const int d = std::popcount(a.dhash ^ b.dhash);
    const int c = std::popcount(a.centerPhash ^ b.centerPhash);
    const bool strict = std::abs(a.mean - b.mean) <= 20.0 &&
                        std::abs(a.deviation - b.deviation) <= 20.0 &&
                        ((p <= 8 && (d <= 10 || c <= 8)) ||
                         (c <= 6 && d <= 12));
    const bool variants = std::abs(a.mean - b.mean) <= 30.0 &&
                          std::abs(a.deviation - b.deviation) <= 30.0 &&
                          ((p <= 14 && (d <= 18 || c <= 14)) ||
                           (c <= 10 && d <= 20));
    if ((standard == DuplicateStandard::strict ? strict : variants)) {
      if (!database.isDuplicatePairExcluded(a.imageId, b.imageId)) {
        sets.merge(left, right);
      }
    }
  }
  std::map<std::size_t, std::vector<std::size_t>> components;
  for (std::size_t index = 0; index < fingerprints.size(); ++index) {
    components[sets.find(index)].push_back(index);
  }
  for (auto& [_, members] : components) {
    if (members.size() >= 2) {
      createGroupIfMissing(database,
                           standard == DuplicateStandard::strict
                               ? "phash-dhash-center-strict"
                               : "phash-dhash-center-variants",
                           fingerprints,
                           std::move(members), createdAt);
    }
  }
}

}  // namespace

DuplicateDetectionWorker::DuplicateDetectionWorker(
    std::filesystem::path databasePath, const inference::ImageDecoder& decoder,
    EventSink eventSink)
    : databasePath_(std::move(databasePath)), decoder_(decoder),
      eventSink_(std::move(eventSink)) {}

DuplicateDetectionWorker::~DuplicateDetectionWorker() { stop(); }

void DuplicateDetectionWorker::start() {
  if (thread_.joinable()) return;
  stopping_ = false;
  thread_ = std::thread([this] { run(); });
}

void DuplicateDetectionWorker::notify() {
  {
    std::lock_guard lock(mutex_);
    wakeRequested_ = true;
  }
  wake_.notify_one();
}

void DuplicateDetectionWorker::stop() {
  {
    std::lock_guard lock(mutex_);
    stopping_ = true;
    wakeRequested_ = true;
  }
  wake_.notify_all();
  if (thread_.joinable()) thread_.join();
}

void DuplicateDetectionWorker::run() {
  try {
    auto database = catalog::CatalogDatabase::open(databasePath_);
    const auto emit = [&](const catalog::Job& job) {
      if (!eventSink_) return;
      Json::Value value(Json::objectValue);
      value["id"] = job.uuid;
      value["type"] = job.type;
      value["status"] = statusName(job.status);
      value["completed"] = Json::UInt64(job.completed);
      value["total"] = Json::UInt64(job.total);
      value["updatedAt"] = Json::Int64(job.updatedAt);
      eventSink_("job.updated", writeJson(value));
    };
    while (!stopping_) {
      const auto job = database.claimNextJobOfType(kDuplicateDetectionJobType,
                                                    nowMilliseconds());
      if (!job) {
        std::unique_lock lock(mutex_);
        wake_.wait_for(lock, std::chrono::seconds(1),
                       [this] { return stopping_.load() || wakeRequested_; });
        wakeRequested_ = false;
        continue;
      }
      emit(*job);
      try {
        const Json::Value payload = parsePayload(job->payloadJson);
        const DuplicateStandard standard = payload.isMember("standard")
            ? parseStandard(payload["standard"])
            : DuplicateStandard::strict;
        std::vector<ComputedFingerprint> fingerprints;
        fingerprints.reserve(payload["imageIds"].size());
        std::uint64_t completed = 0;
        for (const auto& value : payload["imageIds"]) {
          if (stopping_) return;
          const auto current = database.findJob(job->uuid);
          if (!current || current->status != catalog::JobStatus::running) break;
          if (!value.isString()) throw std::invalid_argument("duplicate image ID is invalid");
          try {
            const auto asset = database.findDesktopImageAsset(value.asString());
            if (asset && desktopAssetMatchesCurrentFile(*asset)) {
              auto fingerprint = reusableFingerprint(
                  *asset, database.findImageFingerprint(asset->imageUuid));
              if (!fingerprint) {
                fingerprint = computeFingerprint(*asset, decoder_);
                ImageFingerprint stored{
                    fingerprint->imageId, "sha256", fingerprint->exact,
                    fingerprint->phash, fingerprint->dhash,
                    fingerprint->centerPhash, kDuplicateFingerprintVersion,
                    nowMilliseconds()};
                stored.sourceFileSize = asset->fileSize;
                stored.sourceModifiedAt = asset->modifiedAt;
                stored.mean = fingerprint->mean;
                stored.deviation = fingerprint->deviation;
                database.updateImageFingerprint(stored);
              }
              fingerprints.push_back(std::move(*fingerprint));
            }
          } catch (const std::exception&) {
            // Missing, corrupt, or unsupported assets are isolated per image.
          }
          ++completed;
          if (completed == job->total || completed % 4 == 0) {
            database.updateJobProgress(job->uuid, completed, job->total,
                                       nowMilliseconds());
          }
        }
        const auto current = database.findJob(job->uuid);
        if (!current || current->status != catalog::JobStatus::running) continue;
        if (fingerprints.size() >= 2) {
          discoverGroups(database, fingerprints, standard, nowMilliseconds());
        }
        database.succeedJob(job->uuid, nowMilliseconds());
        if (const auto succeeded = database.findJob(job->uuid)) emit(*succeeded);
      } catch (const std::exception& error) {
        std::cerr << "duplicate detection job " << job->uuid
                  << " failed: " << error.what() << '\n';
        const auto current = database.findJob(job->uuid);
        if (current && current->status == catalog::JobStatus::running) {
          database.failJob(job->uuid, "duplicate_detection_failed",
                           "Duplicate candidates could not be generated.",
                           nowMilliseconds());
          if (const auto failed = database.findJob(job->uuid)) emit(*failed);
        }
      }
    }
  } catch (const std::exception& error) {
    std::cerr << "duplicate detection worker stopped: " << error.what() << '\n';
  }
}

}  // namespace tagger::service
