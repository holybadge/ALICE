#pragma once

#include <filesystem>
#include <string_view>

#include "tagger/catalog/catalog_database.hpp"
#include "tagger/service/inference_execution_service.hpp"

namespace tagger::service {

class CatalogInferenceExecutionSource final : public InferenceExecutionInputSource {
 public:
  explicit CatalogInferenceExecutionSource(catalog::CatalogDatabase& database);

  [[nodiscard]] CatalogInferenceSourceDescriptor describe(std::string_view catalogImageId) const;
  void validate(const InferenceExecutionInputDescriptor& input) const override;
  [[nodiscard]] std::filesystem::path resolve(const CatalogInferenceSourceDescriptor& source) const;
  [[nodiscard]] std::filesystem::path resolve(
    const InferenceExecutionInputDescriptor& input) const override;

 private:
  catalog::CatalogDatabase& database_;
};

class CatalogInferenceExecutionResultSink final : public InferenceExecutionResultSink {
 public:
  explicit CatalogInferenceExecutionResultSink(catalog::CatalogDatabase& database);

  void beginItems(std::string_view executionId, std::size_t firstOrdinal, std::size_t count,
                  std::int64_t startedAt) override;
  void succeedItem(SuccessfulInferenceExecutionItem item) override;
  void failItem(std::string_view executionId, std::size_t ordinal,
                InferenceExecutionErrorCode errorCode, bool retryable,
                std::int64_t completedAt) override;
  void finish(std::string_view executionId, std::int64_t completedAt) override;
  void fail(std::string_view executionId, InferenceExecutionErrorCode errorCode, bool retryable,
            std::int64_t completedAt) override;

 private:
  catalog::CatalogDatabase& database_;
};

class CatalogInferenceExecutionRepository final : public InferenceExecutionRepository {
 public:
  explicit CatalogInferenceExecutionRepository(catalog::CatalogDatabase& database);

  [[nodiscard]] StoredInferenceExecution create(std::string executionId,
                                                const CreateInferenceExecutionRequest& request,
                                                std::string requestHash,
                                                std::size_t maximumActiveJobsPerOwner,
                                                std::int64_t createdAt,
                                                std::int64_t expiresAt) override;
  [[nodiscard]] std::optional<StoredInferenceExecution> find(
    std::string_view ownerId, std::string_view executionId) const override;
  [[nodiscard]] std::optional<StoredInferenceExecution> find(std::string_view executionId) const;
  [[nodiscard]] InferenceExecutionJob commit(std::string_view ownerId, std::string_view executionId,
                                             std::int64_t committedAt) override;
  [[nodiscard]] InferenceExecutionJob cancel(std::string_view ownerId, std::string_view executionId,
                                             std::int64_t cancelledAt) override;
  [[nodiscard]] StoredInferenceExecutionResultPage results(std::string_view ownerId,
                                                           std::string_view executionId,
                                                           std::optional<std::size_t> afterOrdinal,
                                                           std::size_t limit) const override;

 private:
  catalog::CatalogDatabase& database_;
};

}  // namespace tagger::service
