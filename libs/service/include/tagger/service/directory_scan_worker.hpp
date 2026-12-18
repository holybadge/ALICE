#pragma once

#include <atomic>

#include <condition_variable>
#include <filesystem>
#include <functional>
#include <mutex>

#include <thread>

#include "tagger/catalog/catalog_database.hpp"
#include "tagger/inference/image_decoder.hpp"

namespace tagger::service {

inline constexpr std::string_view kDirectoryScanJobType = "directoryScan";

class DirectoryScanWorker {
 public:
  using EventSink = std::function<void(std::string_view, std::string_view)>;

  DirectoryScanWorker(std::filesystem::path databasePath,
                      const inference::ImageDecoder& imageDecoder,
                      EventSink eventSink);
  ~DirectoryScanWorker();

  DirectoryScanWorker(const DirectoryScanWorker&) = delete;
  DirectoryScanWorker& operator=(const DirectoryScanWorker&) = delete;

  void start();
  void notify();
  void stop();

 private:
  void run();
  void process(catalog::CatalogDatabase& database, const catalog::Job& job);
  void emitJob(const catalog::Job& job) const;

  std::filesystem::path databasePath_;
  const inference::ImageDecoder& imageDecoder_;
  EventSink eventSink_;
  std::atomic<bool> stopping_{false};
  std::mutex mutex_;
  std::condition_variable wake_;
  bool wakeRequested_{false};
  std::thread thread_;
};

}  // namespace tagger::service
