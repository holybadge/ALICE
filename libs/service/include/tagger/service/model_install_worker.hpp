#pragma once

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string_view>
#include <thread>

namespace tagger::service {

inline constexpr std::string_view kModelInstallJobType = "modelInstall";

class ModelInstallWorker {
 public:
  using EventSink = std::function<void(std::string_view, std::string_view)>;
  using InstalledCallback = std::function<void()>;
  ModelInstallWorker(std::filesystem::path databasePath,
                     std::filesystem::path modelRoot, EventSink eventSink,
                     InstalledCallback onInstalled = {});
  ~ModelInstallWorker();
  ModelInstallWorker(const ModelInstallWorker&) = delete;
  ModelInstallWorker& operator=(const ModelInstallWorker&) = delete;
  void start();
  void notify();
  void stop();
 private:
  void run();
  std::filesystem::path databasePath_, modelRoot_;
  EventSink eventSink_;
  InstalledCallback onInstalled_;
  std::atomic<bool> stopping_{false};
  std::mutex mutex_;
  std::condition_variable wake_;
  bool wakeRequested_{false};
  std::thread thread_;
};

}  // namespace tagger::service
