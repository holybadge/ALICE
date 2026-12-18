#include "tagger/service/model_install_worker.hpp"

#include <json/json.h>

#include <chrono>
#include <memory>
#include <span>
#include <stdexcept>

#include "tagger/catalog/catalog_database.hpp"
#include "tagger/inference/model_registry.hpp"
#include "tagger/service/model_catalog_bootstrap.hpp"

namespace tagger::service {
namespace {
std::int64_t nowMilliseconds() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

Json::Value parse(std::string_view text) {
  Json::CharReaderBuilder builder;
  builder["collectComments"] = false;
  builder["rejectDupKeys"] = true;
  builder["failIfExtra"] = true;
  std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  Json::Value value;
  std::string errors;
  if (!reader->parse(text.data(), text.data() + text.size(), &value, &errors) ||
      !value.isObject() || !value["sourceKind"].isString()) {
    throw std::invalid_argument("model install payload is invalid JSON");
  }
  return value;
}

std::string write(const Json::Value& value) {
  Json::StreamWriterBuilder builder;
  builder["indentation"] = "";
  builder["commentStyle"] = "None";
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

void emit(const ModelInstallWorker::EventSink& sink, const catalog::Job& job) {
  if (!sink) return;
  Json::Value value(Json::objectValue);
  value["id"] = job.uuid;
  value["type"] = job.type;
  value["status"] = statusName(job.status);
  value["completed"] = Json::UInt64(job.completed);
  value["total"] = Json::UInt64(job.total);
  value["updatedAt"] = Json::Int64(job.updatedAt);
  value["errorCode"] = job.errorCode ? Json::Value(*job.errorCode) : Json::Value();
  value["errorMessage"] =
      job.errorMessage ? Json::Value(*job.errorMessage) : Json::Value();
  sink("job.updated", write(value));
}
}  // namespace

ModelInstallWorker::ModelInstallWorker(std::filesystem::path databasePath,
                                       std::filesystem::path modelRoot,
                                       EventSink eventSink,
                                       InstalledCallback onInstalled)
    : databasePath_(std::move(databasePath)),
      modelRoot_(std::move(modelRoot)),
      eventSink_(std::move(eventSink)),
      onInstalled_(std::move(onInstalled)) {}

ModelInstallWorker::~ModelInstallWorker() { stop(); }

void ModelInstallWorker::start() {
  if (thread_.joinable()) return;
  stopping_ = false;
  thread_ = std::thread([this] { run(); });
}

void ModelInstallWorker::notify() {
  {
    std::lock_guard lock(mutex_);
    wakeRequested_ = true;
  }
  wake_.notify_one();
}

void ModelInstallWorker::stop() {
  {
    std::lock_guard lock(mutex_);
    stopping_ = true;
    wakeRequested_ = true;
  }
  wake_.notify_all();
  if (thread_.joinable()) thread_.join();
}

void ModelInstallWorker::run() {
  try {
    auto db = catalog::CatalogDatabase::open(databasePath_);
    while (!stopping_) {
      auto job = db.claimNextJobOfType(kModelInstallJobType, nowMilliseconds());
      if (job) {
        try {
          const Json::Value payload = parse(job->payloadJson);
          const std::vector<inference::InferenceBackend> backends{
              inference::InferenceBackend::tensorRt,
              inference::InferenceBackend::windowsMl,
              inference::InferenceBackend::onnxCuda,
              inference::InferenceBackend::onnxCpu};
          inference::InstalledModelPackage installed = [&] {
            const std::string sourceKind = payload["sourceKind"].asString();
            if (sourceKind == "manifest" && payload["manifestPath"].isString()) {
              return inference::installModelPackage(
                  modelRoot_, payload["manifestPath"].asString(), backends);
            }
            if (sourceKind == "repository" &&
                payload["sourceDirectory"].isString() &&
                payload["profile"].isString()) {
              return inference::installModelRepository(
                  modelRoot_, payload["sourceDirectory"].asString(),
                  payload["profile"].asString(), backends);
            }
            throw std::invalid_argument("model install payload source is invalid");
          }();
          const auto current = db.findJob(job->uuid);
          if (!current || current->status != catalog::JobStatus::running) continue;
          const bool hotReloaded = static_cast<bool>(onInstalled_);
          if (hotReloaded) {
            static_cast<void>(bootstrapModelCatalog(
                db,
                std::span<const inference::ManifestModelPackage>(&installed.package, 1),
                nowMilliseconds()));
            onInstalled_();
          }
          Json::Value publicPayload(Json::objectValue);
          publicPayload["sourceName"] = payload["sourceName"];
          publicPayload["modelId"] = installed.package.manifest.modelId;
          publicPayload["revision"] =
              installed.package.manifest.semanticModelRevision;
          publicPayload["requiresRestart"] = !hotReloaded;
          db.updateJobPayload(job->uuid, 1, write(publicPayload), nowMilliseconds());
          db.updateJobProgress(job->uuid, 1, 1, nowMilliseconds());
          db.succeedJob(job->uuid, nowMilliseconds());
          if (const auto done = db.findJob(job->uuid)) emit(eventSink_, *done);
        } catch (const std::exception&) {
          bool databaseFailure = false;
          try {
            const auto current = db.findJob(job->uuid);
            if (current && current->status == catalog::JobStatus::running) {
              db.failJob(job->uuid, "model_install_failed",
                         "model package installation failed", nowMilliseconds());
              if (const auto failed = db.findJob(job->uuid)) emit(eventSink_, *failed);
            }
          } catch (const std::exception&) {
            // A locked or unavailable catalog must not terminate this worker
            // thread. Exit so a backend restart can recover the running job;
            // continuing would leave it permanently claimed in this process.
            databaseFailure = true;
          }
          if (databaseFailure) break;
        }
        continue;
      }
      std::unique_lock lock(mutex_);
      wake_.wait_for(lock, std::chrono::milliseconds(250),
                     [this] { return stopping_.load() || wakeRequested_; });
      wakeRequested_ = false;
    }
  } catch (const std::exception&) {
    // Worker failures are isolated from the RPC process. A later backend
    // restart calls recoverRunningJobs and retries any claimed job.
  }
}
}  // namespace tagger::service
