#pragma once

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string_view>
#include <thread>

#include "tagger/inference/image_decoder.hpp"

namespace tagger::service {

inline constexpr std::string_view kDuplicateDetectionJobType = "duplicateDetection";
inline constexpr int kDuplicateFingerprintVersion = 1;

class DuplicateDetectionWorker {
 public:
  using EventSink = std::function<void(std::string_view, std::string_view)>;

  DuplicateDetectionWorker(std::filesystem::path databasePath,
                           const inference::ImageDecoder& decoder,
                           EventSink eventSink = {});
  ~DuplicateDetectionWorker();
  DuplicateDetectionWorker(const DuplicateDetectionWorker&) = delete;
  DuplicateDetectionWorker& operator=(const DuplicateDetectionWorker&) = delete;

  void start();
  void notify();
  void stop();

 private:
  void run();

  std::filesystem::path databasePath_;
  const inference::ImageDecoder& decoder_;
  EventSink eventSink_;
  std::atomic<bool> stopping_{false};
  std::mutex mutex_;
  std::condition_variable wake_;
  bool wakeRequested_{false};
  std::thread thread_;
};

}  // namespace tagger::service
