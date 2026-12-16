#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string_view>
#include <thread>

namespace tagger::catalog {
struct Job;
}  // namespace tagger::catalog

namespace tagger::service {

struct InferenceWorkerSupervisorOptions {
  std::filesystem::path databasePath;
  std::optional<std::filesystem::path> modelRoot;
  std::filesystem::path workerExecutablePath;
  std::chrono::milliseconds idleTimeout{30000};
  std::chrono::milliseconds shutdownTimeout{5000};
};

// Discovers the sibling `tagger_inference_worker` executable (or the explicit
// override in TAGGER_INFERENCE_WORKER_PATH). Returns nullopt when unavailable.
[[nodiscard]] std::optional<std::filesystem::path> discoverInferenceWorkerExecutable(
    const std::filesystem::path& currentExecutablePath = {});

// Manages an isolated `tagger_inference_worker` child process on demand.
// The child is spawned only when inference jobs are queued, exits cleanly after
// `idleTimeout` to release GPU VRAM, and isolates inference crashes from the
// main catalog backend process.
class InferenceWorkerSupervisor {
 public:
  using EventSink = std::function<void(std::string_view, std::string_view)>;

  InferenceWorkerSupervisor(InferenceWorkerSupervisorOptions options, EventSink eventSink);
  ~InferenceWorkerSupervisor();

  InferenceWorkerSupervisor(const InferenceWorkerSupervisor&) = delete;
  InferenceWorkerSupervisor& operator=(const InferenceWorkerSupervisor&) = delete;

  void start();
  void notify();
  void reloadModels();
  void stop();

  [[nodiscard]] bool isWorkerRunning() const noexcept;
  [[nodiscard]] std::uint64_t spawnCount() const noexcept;

 private:
  void runSupervisor();
  [[nodiscard]] bool hasQueuedInferenceJob() const;
  [[nodiscard]] bool sendControlLineLocked(std::string_view line);
  void closeChildStdinLocked();
  void failInterruptedJobsOnCrash() const;
  void forwardStdoutLine(std::string_view line) const;
  void emitJob(const catalog::Job& job) const;

  InferenceWorkerSupervisorOptions options_;
  EventSink eventSink_;

  mutable std::mutex mutex_;
  std::condition_variable wakeCv_;
  std::condition_variable exitCv_;
  bool wakeRequested_ = false;
  bool childRunning_ = false;
  std::atomic<bool> stopping_{false};
  std::atomic<std::uint64_t> spawnCount_{0};
  std::thread supervisorThread_;

#ifdef _WIN32
  void* childProcess_ = nullptr;
  void* childStdin_ = nullptr;
#else
  int childPid_ = -1;
  int childStdinFd_ = -1;
#endif
};

}  // namespace tagger::service
