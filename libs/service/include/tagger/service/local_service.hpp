#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "tagger/catalog/catalog_database.hpp"
#include "tagger/inference/embedding_engine.hpp"
#include "tagger/inference/image_decoder.hpp"
#include "tagger/inference/model_registry.hpp"
#include "tagger/inference/windows_ml.hpp"
#include "tagger/service/catalog_loopback_adapter.hpp"
#include "tagger/service/thumbnail_cache.hpp"

namespace tagger::service {

inline constexpr int kLocalApiSchemaVersion = 1;
inline constexpr std::string_view kLocalApiVersion = "1.0";

class SeedNotIndexed final : public std::out_of_range {
 public:
  using std::out_of_range::out_of_range;
};

struct ImageQueryRequest {
  catalog::CatalogImageQuery query;
  std::optional<catalog::CatalogQueryCursor> cursor;
};

[[nodiscard]] std::string imageQueryHash(
    const catalog::CatalogImageQuery& query);
[[nodiscard]] std::string encodeImageQueryCursor(
    const catalog::CatalogImageQuery& query,
    const catalog::CatalogQueryCursor& cursor);
[[nodiscard]] catalog::CatalogQueryCursor decodeImageQueryCursor(
    const catalog::CatalogImageQuery& query, std::string_view encoded);

[[nodiscard]] ImageQueryRequest parseImageQueryRequestJson(
    std::string_view json);
[[nodiscard]] std::string serializeImageQueryResponseJson(
    const catalog::CatalogImageQuery& query,
    const catalog::CatalogImagePage& page);

struct WindowsMlRuntimeHost {
  std::function<inference::WindowsMlStatus()> inspectStatus;
  std::function<inference::WindowsMlStatus()> installProviders;
  std::function<std::vector<inference::InferenceBackendStatus>()> reprobeBackends;
};

struct InstalledEmbeddingModelInfo {
  std::string modelId;
  std::string modelRevision;
  std::string displayName;
  std::size_t dimension = 0;
  inference::EmbeddingQuantization quantization =
      inference::EmbeddingQuantization::fp16;
  bool supportsTextSearch = false;
  bool supportsImageSearch = true;
};

struct EmbeddingRuntimeHost {
  std::function<std::vector<InstalledEmbeddingModelInfo>()> listInstalledModels;
  std::function<inference::EmbeddingVector(
      std::string_view modelId, std::string_view modelRevision,
      std::string_view text)>
      encodeText;
  std::function<inference::EmbeddingVector(
      std::string_view modelId, std::string_view modelRevision,
      const std::filesystem::path& imagePath)>
      encodeImageFile;
};

class LocalService {
 public:
  explicit LocalService(
      catalog::CatalogDatabase& database,
      const inference::ImageDecoder* imageDecoder = nullptr,
      const ThumbnailCache* thumbnailCache = nullptr,
      const inference::ModelRegistry* modelRegistry = nullptr,
      std::filesystem::path modelRoot = {},
      inference::ModelRegistryDiagnostics modelDiagnostics = {},
      std::vector<inference::InferenceBackendStatus> inferenceBackends = {},
      WindowsMlRuntimeHost windowsMlHost = {},
      EmbeddingRuntimeHost embeddingHost = {});

  void reloadModelRegistry(
      std::shared_ptr<const inference::ModelRegistry> modelRegistry,
      inference::ModelRegistryDiagnostics modelDiagnostics = {});

  [[nodiscard]] std::string healthJson() const;
  [[nodiscard]] std::string windowsMlStatusJson() const;
  [[nodiscard]] std::string installWindowsMlProvidersJson();
  [[nodiscard]] std::string backupCatalogJson(std::string_view requestJson) const;
  [[nodiscard]] std::string relinkPathPrefixJson(std::string_view requestJson);
  [[nodiscard]] std::string listEmbeddingModelsJson() const;
  [[nodiscard]] std::string installEmbeddingModelJson(
      std::string_view requestJson);
  [[nodiscard]] std::string upsertEmbeddingsJson(std::string_view requestJson);
  [[nodiscard]] std::string listMissingEmbeddingsJson(
      std::string_view requestJson) const;
  [[nodiscard]] std::string deleteModelEmbeddingsJson(
      std::string_view requestJson);
  [[nodiscard]] std::string searchSemanticEmbeddingsJson(
      std::string_view requestJson) const;
  [[nodiscard]] std::string findSemanticClustersJson(
      std::string_view requestJson) const;
  [[nodiscard]] std::string createEmbeddingIndexJobJson(
      std::string_view requestJson);
  [[nodiscard]] std::string listModelsJson() const;
  [[nodiscard]] std::string createModelInstallJobJson(std::string_view requestJson);
  [[nodiscard]] std::string createInferenceJobJson(std::string_view requestJson);
  [[nodiscard]] std::string createCollectionJson(std::string_view requestJson);
  [[nodiscard]] std::string renameCollectionJson(std::string_view requestJson);
  [[nodiscard]] std::string setCollectionCoverJson(std::string_view requestJson);
  [[nodiscard]] std::string deleteCollectionJson(std::string_view requestJson);
  [[nodiscard]] std::string removeCollectionImagesJson(
      std::string_view requestJson);
  [[nodiscard]] std::string addCollectionImagesJson(
      std::string_view requestJson);
  [[nodiscard]] std::string deleteOriginalImagesJson(
      std::string_view requestJson);
  [[nodiscard]] std::string removeImagesFromIndexJson(
      std::string_view requestJson);
  [[nodiscard]] std::string copyOriginalImagesJson(
      std::string_view requestJson) const;
  [[nodiscard]] std::string listCollectionsJson() const;
  [[nodiscard]] std::string createSavedQueryJson(std::string_view requestJson);
  [[nodiscard]] std::string listSavedQueriesJson() const;
  [[nodiscard]] std::string renameSavedQueryJson(std::string_view requestJson);
  [[nodiscard]] std::string deleteSavedQueryJson(std::string_view requestJson);
  [[nodiscard]] std::string queryImagesJson(std::string_view requestJson) const;
  [[nodiscard]] std::string imageSummariesJson(
      std::string_view requestJson) const;
  [[nodiscard]] std::string updateImageUserAttributesJson(
      std::string_view requestJson);
  [[nodiscard]] std::string searchTagsJson(std::string_view requestJson) const;
  [[nodiscard]] std::string getImageTagsJson(
      std::string_view requestJson) const;
  [[nodiscard]] std::string getImageTagsBatchJson(
      std::string_view requestJson) const;
  [[nodiscard]] std::string getImageGenerationMetadataJson(
      std::string_view requestJson);
  [[nodiscard]] std::string exportTagSidecarsJson(
      std::string_view requestJson) const;
  [[nodiscard]] std::string importTagSidecarsJson(
      std::string_view requestJson);
  [[nodiscard]] std::string importDesktopImagesJson(
      std::string_view requestJson);
  [[nodiscard]] std::string createDirectoryScanJson(
      std::string_view requestJson);
  [[nodiscard]] std::string createThumbnailsJson(
      std::string_view requestJson);
  [[nodiscard]] std::string fetchThumbnailsJson(
      std::string_view requestJson) const;
  [[nodiscard]] std::string resolveThumbnailJson(
      std::string_view requestJson) const;
  // One-shot CLI: resolve or generate bounded previews without a job worker.
  [[nodiscard]] std::string prepareThumbnailPathsJson(
      std::string_view requestJson) const;
  [[nodiscard]] std::string fetchImagePreviewJson(
      std::string_view requestJson) const;
  [[nodiscard]] std::string resolveImageOriginalJson(
      std::string_view requestJson) const;
  [[nodiscard]] std::string checkImageAvailabilityJson(
      std::string_view requestJson);
  [[nodiscard]] std::string applyManualTagsJson(std::string_view requestJson);
  [[nodiscard]] std::string createDuplicateGroupJson(
      std::string_view requestJson);
  [[nodiscard]] std::string searchFingerprintsJson(
      std::string_view requestJson) const;
  [[nodiscard]] std::string listDuplicateGroupsJson(
      std::string_view requestJson) const;
  [[nodiscard]] std::string reviewDuplicateGroupJson(
      std::string_view requestJson);
  [[nodiscard]] std::string excludeDuplicatePairJson(
      std::string_view requestJson);
  [[nodiscard]] std::string createDuplicateDetectionJobJson(
      std::string_view requestJson);

  [[nodiscard]] std::string createJobJson(std::string_view requestJson);
  [[nodiscard]] std::string getJobJson(std::string_view requestJson) const;
  [[nodiscard]] std::string listJobsJson(std::string_view requestJson) const;
  [[nodiscard]] std::string claimNextJobJson(std::string_view requestJson);
  [[nodiscard]] std::string updateJobJson(std::string_view requestJson);

 private:
  catalog::CatalogDatabase& database_;
  const inference::ImageDecoder* imageDecoder_;
  const ThumbnailCache* thumbnailCache_;
  mutable std::mutex modelRegistryMutex_;
  std::shared_ptr<const inference::ModelRegistry> ownedModelRegistry_;
  const inference::ModelRegistry* modelRegistry_;
  std::unique_ptr<CatalogLoopbackAdapter> inferenceAdapter_;
  std::filesystem::path modelRoot_;
  inference::ModelRegistryDiagnostics modelDiagnostics_;
  std::vector<inference::InferenceBackendStatus> inferenceBackends_;
  WindowsMlRuntimeHost windowsMlHost_;
  EmbeddingRuntimeHost embeddingHost_;
};

}  // namespace tagger::service
