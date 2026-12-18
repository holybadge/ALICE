#include "tagger/service/directory_scan_worker.hpp"

#include <json/json.h>

#include <algorithm>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <unordered_set>
#include <vector>

#include "tagger/core/portable_path.hpp"
#include "tagger/service/desktop_image_import.hpp"

namespace tagger::service {
namespace {

std::int64_t nowMilliseconds() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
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
    throw std::invalid_argument("directory scan payload is invalid JSON");
  }
  return value;
}

std::string writeJson(const Json::Value& value) {
  Json::StreamWriterBuilder builder;
  builder["indentation"] = "";
  builder["commentStyle"] = "None";
  return Json::writeString(builder, value);
}

bool supportedExtension(const std::filesystem::path& path) {
  const std::string extension = core::asciiFoldForLookup(
      core::pathToPortableUtf8(path.extension()));
  static const std::set<std::string, std::less<>> supported = {
      ".jpg", ".jpeg", ".png", ".gif", ".webp"};
  return supported.contains(extension);
}

std::vector<std::filesystem::path> enumerateFiles(
    const std::filesystem::path& root) {
  std::error_code error;
  const auto ioRoot = core::pathForDirectoryTraversal(root);
  const auto rootStatus = std::filesystem::symlink_status(ioRoot, error);
  if (error || !std::filesystem::is_directory(rootStatus) ||
      std::filesystem::is_symlink(rootStatus)) {
    throw std::invalid_argument(
        "directory scan root must be a non-symlink directory");
  }

  std::vector<std::filesystem::path> files;
  std::filesystem::recursive_directory_iterator iterator(
      ioRoot, std::filesystem::directory_options::skip_permission_denied, error);
  const std::filesystem::recursive_directory_iterator end;
  while (!error && iterator != end) {
    const auto status = iterator->symlink_status(error);
    if (error) {
      error.clear();
      iterator.increment(error);
      continue;
    }
    if (std::filesystem::is_symlink(status)) {
      if (std::filesystem::is_directory(status)) iterator.disable_recursion_pending();
    } else if (std::filesystem::is_regular_file(status) &&
               supportedExtension(iterator->path())) {
      files.push_back(iterator->path());
    }
    iterator.increment(error);
    if (error) error.clear();
  }
  std::ranges::sort(files, [](const auto& left, const auto& right) {
    return core::pathToPortableUtf8(left) < core::pathToPortableUtf8(right);
  });
  return files;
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

DirectoryScanWorker::DirectoryScanWorker(
    std::filesystem::path databasePath,
    const inference::ImageDecoder& imageDecoder,
    EventSink eventSink)
    : databasePath_(std::move(databasePath)),
      imageDecoder_(imageDecoder),
      eventSink_(std::move(eventSink)) {}

DirectoryScanWorker::~DirectoryScanWorker() { stop(); }

void DirectoryScanWorker::start() {
  if (thread_.joinable()) return;
  stopping_ = false;
  thread_ = std::thread([this] { run(); });
}

void DirectoryScanWorker::notify() {
  {
    std::lock_guard lock(mutex_);
    wakeRequested_ = true;
  }
  wake_.notify_one();
}

void DirectoryScanWorker::stop() {
  {
    std::lock_guard lock(mutex_);
    stopping_ = true;
    wakeRequested_ = true;
  }
  wake_.notify_all();
  if (thread_.joinable()) thread_.join();
}

void DirectoryScanWorker::emitJob(const catalog::Job& job) const {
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

void DirectoryScanWorker::process(catalog::CatalogDatabase& database,
                                  const catalog::Job& job) {
  const Json::Value payload = parseJson(job.payloadJson);
  if (!payload.isObject() || payload.getMemberNames().size() < 3 ||
      !payload["root"].isString() || !payload["importedAt"].isInt64() ||
      !payload.isMember("collectionId")) {
    throw std::invalid_argument("directory scan payload is invalid");
  }
  static const std::set<std::string, std::less<>> allowed = {
      "root", "collectionId", "importedAt"};
  for (const auto& name : payload.getMemberNames()) {
    if (!allowed.contains(name)) {
      throw std::invalid_argument("directory scan payload has an unknown field");
    }
  }
  const std::filesystem::path root =
      core::pathFromPortableUtf8(payload["root"].asString());
  if (!root.is_absolute()) {
    throw std::invalid_argument("directory scan root must be absolute");
  }
  std::optional<std::string> collectionId;
  if (!payload["collectionId"].isNull()) {
    if (!payload["collectionId"].isString()) {
      throw std::invalid_argument("directory scan collectionId is invalid");
    }
    collectionId = payload["collectionId"].asString();
  }

  const auto files = enumerateFiles(root);
  database.updateJobProgress(job.uuid, 0, files.size(), nowMilliseconds());
  if (const auto current = database.findJob(job.uuid)) emitJob(*current);

  constexpr std::size_t kPersistenceBatchSize = 32;
  std::unordered_set<std::string> verifiedAvailablePaths;
  verifiedAvailablePaths.reserve(files.size());
  std::uint64_t completed = 0;
  for (std::size_t offset = 0; offset < files.size();
       offset += kPersistenceBatchSize) {
    if (stopping_) return;
    const auto current = database.findJob(job.uuid);
    if (!current || current->status != catalog::JobStatus::running) return;

    const std::size_t end =
        std::min(files.size(), offset + kPersistenceBatchSize);
    const std::vector<std::filesystem::path> batchPaths(
        files.begin() + static_cast<std::ptrdiff_t>(offset),
        files.begin() + static_cast<std::ptrdiff_t>(end));
    auto reusable = findReusableDesktopImages(database, batchPaths,
                                               payload["importedAt"].asInt64());
    auto preparedImages = prepareDesktopImages(
        imageDecoder_, batchPaths, std::move(reusable),
        payload["importedAt"].asInt64(), nullptr, [this, &database, &job] {
          if (stopping_) return false;
          const auto current = database.findJob(job.uuid);
          return current && current->status == catalog::JobStatus::running;
        });
    if (stopping_) return;
    const auto afterPreparation = database.findJob(job.uuid);
    if (!afterPreparation || afterPreparation->status != catalog::JobStatus::running) return;
    std::vector<std::string> candidateNormalizedPaths(preparedImages.size());
    for (std::size_t index = 0; index < preparedImages.size(); ++index) {
      if (preparedImages[index]) {
        candidateNormalizedPaths[index] =
            core::pathToPortableUtf8(preparedImages[index]->asset.normalizedPath);
      }
    }
    const auto persisted = persistPreparedDesktopImages(
        database, imageDecoder_, std::move(preparedImages),
        collectionId ? std::optional<std::string_view>(*collectionId)
                     : std::nullopt);
    for (std::size_t index = 0; index < persisted.size(); ++index) {
      if (persisted[index] && !candidateNormalizedPaths[index].empty()) {
        verifiedAvailablePaths.insert(std::move(candidateNormalizedPaths[index]));
      }
    }
    completed += end - offset;
    database.updateJobProgress(job.uuid, completed, files.size(), nowMilliseconds());
    if (const auto progressed = database.findJob(job.uuid)) emitJob(*progressed);
  }
  if (stopping_) return;
  const auto current = database.findJob(job.uuid);
  if (!current || current->status != catalog::JobStatus::running) return;
  const auto now = nowMilliseconds();
  std::error_code normalizedRootError;
  const auto normalizedRoot =
      std::filesystem::weakly_canonical(core::pathForFilesystem(root), normalizedRootError);
  if (normalizedRootError || !normalizedRoot.is_absolute()) {
    throw std::runtime_error("directory scan root could not be normalized");
  }
  std::vector<catalog::DesktopImageAvailabilityUpdate> availabilityUpdates;
  for (const auto& asset :
       database.listDesktopImageAvailabilityUnderPrefix(normalizedRoot)) {
    const auto relative =
        asset.normalizedPath.lexically_relative(normalizedRoot);
    if (relative.empty() || relative.is_absolute() ||
        *relative.begin() == std::filesystem::path("..")) {
      continue;
    }
    std::string_view availability;
    if (verifiedAvailablePaths.contains(
            core::pathToPortableUtf8(asset.normalizedPath))) {
      availability = "available";
    } else {
      std::error_code statusError;
      const auto status = std::filesystem::status(
          core::pathForFilesystem(asset.normalizedPath), statusError);
      const auto statusCondition = statusError.default_error_condition();
      const bool missing =
          !statusError
              ? !std::filesystem::exists(status)
              : statusCondition == std::make_error_condition(
                                       std::errc::no_such_file_or_directory) ||
                    statusCondition == std::make_error_condition(
                                           std::errc::not_a_directory);
      availability = missing ? "missing"
                             : statusError
                                   ? "permission_denied"
                                   : std::filesystem::is_regular_file(status)
                                         ? "available"
                                         : "missing";
    }
    if (asset.availability != availability || !asset.assetsMatch) {
      availabilityUpdates.push_back(
          {asset.imageUuid, std::string(availability)});
    }
  }
  database.updateDesktopImageAvailabilityBatch(availabilityUpdates, now);
  database.succeedJob(job.uuid, now);
  if (const auto succeeded = database.findJob(job.uuid)) emitJob(*succeeded);
}

void DirectoryScanWorker::run() {
  try {
    auto database = catalog::CatalogDatabase::open(databasePath_);
    while (!stopping_) {
      const auto job = database.claimNextJobOfType(kDirectoryScanJobType,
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
          database.failJob(job->uuid, "directory_scan_failed",
                           "Directory scan could not be completed.",
                           nowMilliseconds());
          if (const auto failed = database.findJob(job->uuid)) emitJob(*failed);
        }
      }
    }
  } catch (const std::exception&) {
    // Startup owns fatal diagnostics; worker failures remain represented by jobs.
  }
}

}  // namespace tagger::service
