#pragma once

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string_view>
#include <thread>

#include "tagger/catalog/catalog_database.hpp"
#include "tagger/service/thumbnail_cache.hpp"

namespace tagger::service {

inline constexpr std::string_view kThumbnailJobType = "thumbnail";

class ThumbnailWorker {
 public:
  using EventSink = std::function<void(std::string_view, std::string_view)>;

  ThumbnailWorker(std::filesystem::path databasePath,
                  const ThumbnailCache& cache, EventSink eventSink);
  ~ThumbnailWorker();
  ThumbnailWorker(const ThumbnailWorker&) = delete;
  ThumbnailWorker& operator=(const ThumbnailWorker&) = delete;

  void start();
  void notify();
  void stop();

 private:
  void run();
  void process(catalog::CatalogDatabase& database, const catalog::Job& job);
  void emitJob(const catalog::Job& job) const;

  std::filesystem::path databasePath_;
  const ThumbnailCache& cache_;
  EventSink eventSink_;
  std::atomic<bool> stopping_{false};
  std::mutex mutex_;
  std::condition_variable wake_;
  bool wakeRequested_{false};
  std::thread thread_;
};

}  // namespace tagger::service
