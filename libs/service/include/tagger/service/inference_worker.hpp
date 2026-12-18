#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

#include "tagger/catalog/catalog_database.hpp"
#include "tagger/inference/image_decoder.hpp"
#include "tagger/inference/model_registry.hpp"

namespace tagger::service {

inline constexpr std::string_view kInferenceJobType = "inference";
inline constexpr std::string_view kEmbeddingIndexJobType = "embeddings.index";

[[nodiscard]] std::size_t inferenceWorkerBatchSize(std::size_t engineMaximumBatchSize);

class InferenceWorker {
 public:
  using EventSink = std::function<void(std::string_view, std::string_view)>;
  using RuntimeFactory = std::function<inference::InferenceRuntime(
    const inference::ManifestModelPackage&, const std::filesystem::path&)>;
  using RegistryProvider =
      std::function<std::shared_ptr<const inference::ModelRegistry>()>;

  InferenceWorker(std::filesystem::path databasePath, const inference::ModelRegistry& modelRegistry,
                  const inference::ImageDecoder& imageDecoder,
                  std::filesystem::path tensorRtCacheRoot, EventSink eventSink,
                  RuntimeFactory runtimeFactory = {},
                  RegistryProvider registryProvider = {},
                  std::filesystem::path modelRoot = {});
  ~InferenceWorker();

  InferenceWorker(const InferenceWorker&) = delete;
  InferenceWorker& operator=(const InferenceWorker&) = delete;

  void start();
  void notify();
  void stop();
  void runUntilIdle(std::chrono::milliseconds idleTimeout);

 private:
  void run(std::optional<std::chrono::milliseconds> idleTimeout);
  void process(catalog::CatalogDatabase& database, const catalog::Job& job);
  void processEmbeddingIndex(catalog::CatalogDatabase& database, const catalog::Job& job);
  void emitJob(const catalog::Job& job) const;

  std::filesystem::path databasePath_;
  const inference::ModelRegistry& modelRegistry_;
  const inference::ImageDecoder& imageDecoder_;
  std::filesystem::path tensorRtCacheRoot_;
  EventSink eventSink_;
  RuntimeFactory runtimeFactory_;
  RegistryProvider registryProvider_;
  std::filesystem::path modelRoot_;
  std::atomic<bool> stopping_{false};
  std::mutex mutex_;
  std::condition_variable wake_;
  bool wakeRequested_{false};
  std::thread thread_;
};

}  // namespace tagger::service
