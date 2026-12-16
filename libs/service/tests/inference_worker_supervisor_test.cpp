#include "tagger/service/inference_worker_supervisor.hpp"

#include <json/json.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "tagger/catalog/catalog_database.hpp"
#include "tagger/core/uuid.hpp"
#include "tagger/service/inference_worker.hpp"

namespace {
namespace fs = std::filesystem;

void require(bool condition, std::string_view message) {
  if (!condition) {
    throw std::runtime_error(std::string(message));
  }
}

void writeFile(const fs::path& path, std::string_view contents) {
  fs::create_directories(path.parent_path());
  std::ofstream stream(path, std::ios::binary | std::ios::trunc);
  stream << contents;
  if (!stream) {
    throw std::runtime_error("failed to write fixture file");
  }
}

struct RecordedEvent {
  std::string event;
  std::string data;
};

Json::Value parseJson(std::string_view text) {
  Json::CharReaderBuilder builder;
  builder["collectComments"] = false;
  std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  Json::Value value;
  std::string errors;
  if (!reader->parse(text.data(), text.data() + text.size(), &value, &errors)) {
    throw std::runtime_error("failed to parse event JSON: " + errors);
  }
  return value;
}

template <typename Predicate>
bool waitUntil(Predicate&& predicate, std::chrono::milliseconds timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < deadline) {
    if (predicate()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
  }
  return predicate();
}

void testExecutableDiscovery(const fs::path& root) {
  const fs::path plainDir = root / "discover-plain";
  const fs::path backendPlain = plainDir / "tagger_local_backend";
#ifdef _WIN32
  const fs::path workerPlain = plainDir / "tagger_inference_worker.exe";
#else
  const fs::path workerPlain = plainDir / "tagger_inference_worker";
#endif
  writeFile(backendPlain, "backend");
  writeFile(workerPlain, "worker");
  const auto foundPlain = tagger::service::discoverInferenceWorkerExecutable(backendPlain);
  require(foundPlain.has_value() && *foundPlain == workerPlain,
          "plain sibling inference worker was not discovered");

  const fs::path tripleDir = root / "discover-triple";
#ifdef _WIN32
  const fs::path backendTriple = tripleDir / "tagger_local_backend-x86_64-pc-windows-msvc.exe";
  const fs::path workerTriple = tripleDir / "tagger_inference_worker-x86_64-pc-windows-msvc.exe";
#else
  const fs::path backendTriple = tripleDir / "tagger_local_backend-x86_64-unknown-linux-gnu";
  const fs::path workerTriple = tripleDir / "tagger_inference_worker-x86_64-unknown-linux-gnu";
#endif
  writeFile(backendTriple, "backend");
  writeFile(workerTriple, "worker");
  const auto foundTriple = tagger::service::discoverInferenceWorkerExecutable(backendTriple);
  require(foundTriple.has_value() && *foundTriple == workerTriple,
          "triple-suffixed sibling inference worker was not discovered");

  const fs::path missingDir = root / "discover-missing";
  const fs::path backendOnly = missingDir / "tagger_local_backend";
  writeFile(backendOnly, "backend");
  require(!tagger::service::discoverInferenceWorkerExecutable(backendOnly).has_value(),
          "missing inference worker should return nullopt");
}

tagger::catalog::NewJob makeInferenceJob(std::string uuid, std::int64_t createdAt) {
  tagger::catalog::NewJob job;
  job.uuid = std::move(uuid);
  job.type = std::string(tagger::service::kInferenceJobType);
  job.total = 1;
  job.payloadVersion = 1;
  job.payloadJson =
      R"({"imageIds":["01900000-0000-7000-8000-000000000001"],"modelId":"missing-model","revision":"missing-revision"})";
  job.createdAt = createdAt;
  return job;
}

void testOnDemandLifecycleAndIdleExit(const fs::path& root, const fs::path& workerExecutable) {
  const fs::path dbPath = root / "lifecycle.sqlite3";
  const fs::path modelRoot = root / "models";
  fs::create_directories(modelRoot);
  auto database = tagger::catalog::CatalogDatabase::open(dbPath);

  std::mutex eventsMutex;
  std::vector<RecordedEvent> events;
  const auto eventSink = [&](std::string_view event, std::string_view data) {
    std::lock_guard lock(eventsMutex);
    events.push_back({std::string(event), std::string(data)});
  };

  tagger::service::InferenceWorkerSupervisorOptions options;
  options.databasePath = dbPath;
  options.modelRoot = modelRoot;
  options.workerExecutablePath = workerExecutable;
  options.idleTimeout = std::chrono::milliseconds(250);
  options.shutdownTimeout = std::chrono::milliseconds(3000);

  tagger::service::InferenceWorkerSupervisor supervisor(options, eventSink);
  supervisor.start();
  std::this_thread::sleep_for(std::chrono::milliseconds(80));
  require(supervisor.spawnCount() == 0 && !supervisor.isWorkerRunning(),
          "supervisor should not spawn worker when no inference job is queued");

  const std::string firstJobId = tagger::core::generateUuidV7();
  static_cast<void>(database.createJob(makeInferenceJob(firstJobId, 1000)));
  supervisor.notify();

  const bool firstFinished = waitUntil(
      [&] {
        const auto job = database.findJob(firstJobId);
        return job && job->status == tagger::catalog::JobStatus::failed;
      },
      std::chrono::milliseconds(10000));
  require(firstFinished, "first inference job was not processed by worker subprocess");
  require(supervisor.spawnCount() == 1, "expected exactly one worker spawn for first job");

  supervisor.reloadModels();

  const bool exitedIdle = waitUntil(
      [&] { return !supervisor.isWorkerRunning(); },
      std::chrono::milliseconds(5000));
  require(exitedIdle, "worker subprocess did not exit after idle timeout");

  {
    std::lock_guard lock(eventsMutex);
    bool sawRunning = false;
    bool sawFailed = false;
    for (const auto& entry : events) {
      if (entry.event != "job.updated") continue;
      const Json::Value data = parseJson(entry.data);
      if (data["id"].asString() != firstJobId) continue;
      if (data["status"].asString() == "running") sawRunning = true;
      if (data["status"].asString() == "failed") sawFailed = true;
    }
    require(sawRunning && sawFailed,
            "supervisor did not forward worker job.updated events");
  }

  // Queue a second job after idle exit to confirm clean re-spawn.
  const std::string secondJobId = tagger::core::generateUuidV7();
  static_cast<void>(database.createJob(makeInferenceJob(secondJobId, 2000)));
  supervisor.notify();

  const bool secondFinished = waitUntil(
      [&] {
        const auto job = database.findJob(secondJobId);
        return job && job->status == tagger::catalog::JobStatus::failed;
      },
      std::chrono::milliseconds(10000));
  require(secondFinished, "second inference job was not processed after respawn");
  require(supervisor.spawnCount() == 2, "expected second worker spawn after idle exit");

  supervisor.stop();
  require(!supervisor.isWorkerRunning(), "worker subprocess still running after stop()");
}

#ifndef _WIN32
void testCrashRecovery(const fs::path& root) {
  const fs::path dbPath = root / "crash.sqlite3";
  auto database = tagger::catalog::CatalogDatabase::open(dbPath);

  const fs::path crashingWorker = root / "crashing_worker.sh";
  writeFile(crashingWorker, "#!/bin/sh\nexit 17\n");
  fs::permissions(crashingWorker,
                  fs::perms::owner_read | fs::perms::owner_write | fs::perms::owner_exec,
                  fs::perm_options::replace);

  std::mutex eventsMutex;
  std::vector<RecordedEvent> events;
  const auto eventSink = [&](std::string_view event, std::string_view data) {
    std::lock_guard lock(eventsMutex);
    events.push_back({std::string(event), std::string(data)});
  };

  tagger::service::InferenceWorkerSupervisorOptions options;
  options.databasePath = dbPath;
  options.workerExecutablePath = crashingWorker;
  options.idleTimeout = std::chrono::milliseconds(200);

  tagger::service::InferenceWorkerSupervisor supervisor(options, eventSink);
  supervisor.start();

  const std::string jobId = tagger::core::generateUuidV7();
  static_cast<void>(database.createJob(makeInferenceJob(jobId, 3000)));
  supervisor.notify();

  const bool failedOnCrash = waitUntil(
      [&] {
        const auto job = database.findJob(jobId);
        return job && job->status == tagger::catalog::JobStatus::failed &&
               job->errorCode == "inference_worker_crashed";
      },
      std::chrono::milliseconds(5000));
  require(failedOnCrash, "supervisor did not fail job when worker crashed");

  {
    std::lock_guard lock(eventsMutex);
    bool emittedCrashFailure = false;
    for (const auto& entry : events) {
      if (entry.event != "job.updated") continue;
      const Json::Value data = parseJson(entry.data);
      if (data["id"].asString() == jobId && data["status"].asString() == "failed" &&
          data["errorCode"].asString() == "inference_worker_crashed") {
        emittedCrashFailure = true;
      }
    }
    require(emittedCrashFailure, "supervisor did not emit job.updated on worker crash");
  }

  supervisor.stop();
}
#endif

}  // namespace

int main(int argc, char** argv) {
  try {
    require(argc == 2, "usage: tagger_inference_worker_supervisor_tests <worker-executable>");
    const fs::path workerExecutable = fs::absolute(fs::path(argv[1]));
    require(fs::is_regular_file(workerExecutable),
            "worker executable does not exist: " + workerExecutable.string());

    const fs::path root =
        fs::temp_directory_path() / ("tagger-inference-supervisor-test-" + tagger::core::generateUuidV7());
    fs::create_directories(root);
    try {
      testExecutableDiscovery(root);
      testOnDemandLifecycleAndIdleExit(root, workerExecutable);
#ifndef _WIN32
      testCrashRecovery(root);
#endif
    } catch (...) {
      std::error_code ignored;
      fs::remove_all(root, ignored);
      throw;
    }
    std::error_code ignored;
    fs::remove_all(root, ignored);
    std::cout << "inference worker supervisor tests passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "inference worker supervisor test failed: " << error.what() << '\n';
    return 1;
  }
}
