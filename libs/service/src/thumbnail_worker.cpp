#include "tagger/core/portable_path.hpp"
#include "tagger/service/thumbnail_worker.hpp"

#include <json/json.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <future>
#include <memory>

#include <stdexcept>
#include <string>
#include <vector>

namespace tagger::service {
namespace {

std::int64_t nowMilliseconds() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::size_t generationConcurrency() {
  constexpr std::size_t fallback = 6;
  const char* raw = std::getenv("TAGGER_THUMBNAIL_CONCURRENCY");
  if (!raw || *raw == '\0') return fallback;
  std::size_t value = 0;
  const std::string_view input(raw);
  const auto [end, error] = std::from_chars(
      input.data(), input.data() + input.size(), value);
  return error == std::errc{} && end == input.data() + input.size() &&
                 value >= 1 && value <= 8
             ? value
             : fallback;
}

Json::Value parseJson(std::string_view json) {
  Json::CharReaderBuilder builder;
  builder["collectComments"] = false;
  builder["rejectDupKeys"] = true;
  builder["failIfExtra"] = true;
  std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  Json::Value value;
  std::string errors;
  if (!reader->parse(json.data(), json.data() + json.size(), &value, &errors)) {
    throw std::invalid_argument("thumbnail payload is invalid JSON");
  }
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
  throw std::logic_error("invalid job status");
}

}  // namespace

ThumbnailWorker::ThumbnailWorker(std::filesystem::path databasePath,
                                 const ThumbnailCache& cache,
                                 EventSink eventSink)
    : databasePath_(std::move(databasePath)),
      cache_(cache),
      eventSink_(std::move(eventSink)) {}

ThumbnailWorker::~ThumbnailWorker() { stop(); }

void ThumbnailWorker::start() {
  if (thread_.joinable()) return;
  stopping_ = false;
  thread_ = std::thread([this] { run(); });
}

void ThumbnailWorker::notify() {
  {
    std::lock_guard lock(mutex_);
    wakeRequested_ = true;
  }
  wake_.notify_one();
}

void ThumbnailWorker::stop() {
  {
    std::lock_guard lock(mutex_);
    stopping_ = true;
    wakeRequested_ = true;
  }
  wake_.notify_all();
  if (thread_.joinable()) thread_.join();
}

void ThumbnailWorker::emitJob(const catalog::Job& job) const {
  if (!eventSink_) return;
  Json::Value value(Json::objectValue);
  value["id"] = job.uuid;
  value["type"] = job.type;
  value["status"] = statusName(job.status);
  value["completed"] = Json::UInt64(job.completed);
  value["total"] = Json::UInt64(job.total);
  value["updatedAt"] = Json::Int64(job.updatedAt);
  eventSink_("job.updated", writeJson(value));
}

void ThumbnailWorker::process(catalog::CatalogDatabase& database,
                              const catalog::Job& job) {
  const Json::Value payload = parseJson(job.payloadJson);
  if (!payload.isObject() || payload.getMemberNames().size() > 2 ||
      !payload["imageIds"].isArray() || payload["imageIds"].empty() ||
      payload["imageIds"].size() > 100 ||
      (payload.isMember("profile") && !payload["profile"].isString())) {
    throw std::invalid_argument("thumbnail payload is invalid");
  }
  for (const auto& member : payload.getMemberNames()) {
    if (member != "imageIds" && member != "profile") {
      throw std::invalid_argument("thumbnail payload is invalid");
    }
  }
  const auto profile = thumbnailProfileFromName(
      payload.get("profile", "balanced").asString());
  const std::uint64_t total = payload["imageIds"].size();
  database.updateJobProgress(job.uuid, 0, total, nowMilliseconds());
  if (const auto current = database.findJob(job.uuid)) emitJob(*current);
  std::vector<std::string> imageIds;
  imageIds.reserve(static_cast<std::size_t>(total));
  for (const auto& value : payload["imageIds"]) {
    if (!value.isString()) {
      throw std::invalid_argument("thumbnail image ID is invalid");
    }
    imageIds.push_back(value.asString());
  }

  std::uint64_t completed = 0;
  const std::size_t concurrency = generationConcurrency();
  constexpr std::uint64_t progressBatchSize = 6;
  std::uint64_t nextProgress = progressBatchSize;
  while (completed < total) {
    if (stopping_) return;
    const auto current = database.findJob(job.uuid);
    if (!current || current->status != catalog::JobStatus::running) return;

    const std::uint64_t end = std::min<std::uint64_t>(
        total, completed + concurrency);
    std::vector<std::future<void>> tasks;
    tasks.reserve(static_cast<std::size_t>(end - completed));
    for (std::uint64_t index = completed; index < end; ++index) {
      try {
        auto asset = database.findDesktopImageAsset(
            imageIds[static_cast<std::size_t>(index)]);
        if (asset) {
          std::error_code statusError;
          const auto fileStatus =
              std::filesystem::status(core::pathForFilesystem(asset->normalizedPath), statusError);
          if (statusError == std::errc::no_such_file_or_directory ||
              (!statusError && !std::filesystem::is_regular_file(fileStatus))) {
            database.updateDesktopImageAvailability(
                asset->imageUuid, "missing", nowMilliseconds());
            if (eventSink_) {
              Json::Value payload(Json::objectValue);
              payload["imageId"] = asset->imageUuid;
              payload["availability"] = "missing";
              eventSink_("image.availability.changed", writeJson(payload));
            }
            continue;
          }
          tasks.push_back(std::async(
              std::launch::async,
              [this, asset = std::move(*asset), profile] {
                try {
                  cache_.create(asset, profile);
                } catch (const std::exception&) {
                  // One missing or corrupt source does not prevent the batch.
                }
              }));
        }
      } catch (const std::exception&) {
        // One missing catalog item does not prevent the batch.
      }
    }
    for (auto& task : tasks) {
      task.get();
    }
    completed = end;
    if (completed == total || completed >= nextProgress) {
      database.updateJobProgress(job.uuid, completed, total, nowMilliseconds());
      if (const auto progress = database.findJob(job.uuid)) emitJob(*progress);
      while (nextProgress <= completed) nextProgress += progressBatchSize;
    }
  }
  if (stopping_) return;
  const auto current = database.findJob(job.uuid);
  if (!current || current->status != catalog::JobStatus::running) return;
  database.succeedJob(job.uuid, nowMilliseconds());
  if (const auto succeeded = database.findJob(job.uuid)) emitJob(*succeeded);
}

void ThumbnailWorker::run() {
  try {
    auto database = catalog::CatalogDatabase::open(databasePath_);
    while (!stopping_) {
      const auto job = database.claimNextJobOfType(kThumbnailJobType,
                                                   nowMilliseconds());
      if (!job) {
        std::unique_lock lock(mutex_);
        wake_.wait_for(lock, std::chrono::seconds(1),
                       [this] { return stopping_.load() || wakeRequested_; });
        wakeRequested_ = false;
        continue;
      }
      emitJob(*job);
      try {
        process(database, *job);
      } catch (const std::exception&) {
        if (stopping_) continue;
        const auto current = database.findJob(job->uuid);
        if (current && current->status == catalog::JobStatus::running) {
          database.failJob(job->uuid, "thumbnail_generation_failed",
                           "Thumbnails could not be generated.",
                           nowMilliseconds());
          if (const auto failed = database.findJob(job->uuid)) emitJob(*failed);
        }
      }
    }
  } catch (const std::exception&) {
  }
}

}  // namespace tagger::service
