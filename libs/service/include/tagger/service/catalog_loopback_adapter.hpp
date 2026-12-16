#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "tagger/service/catalog_inference_execution.hpp"
#include "tagger/service/inference_execution.hpp"

namespace tagger::service {

struct CatalogLoopbackItem {
  std::string clientImageId;
  std::string catalogImageId;
};

struct PreparedCatalogLoopbackRequest {
  CreateInferenceExecutionRequest request;
  std::string requestHash;
};

class CatalogLoopbackAdapter {
 public:
  CatalogLoopbackAdapter(catalog::CatalogDatabase& database,
                         InferenceExecutionCapabilities capabilities);

  [[nodiscard]] const InferenceExecutionCapabilities& capabilities() const noexcept;

  [[nodiscard]] PreparedCatalogLoopbackRequest prepareCreate(
    std::string requestId, InferenceExecutionModelIdentity model,
    const std::vector<CatalogLoopbackItem>& items) const;

  // Persists an awaiting-upload execution whose catalog inputs are already ready.
  // No upload metadata is synthesized for loopback sources.
  [[nodiscard]] InferenceExecutionJob create(std::string requestId,
                                             InferenceExecutionModelIdentity model,
                                             const std::vector<CatalogLoopbackItem>& items,
                                             std::int64_t createdAt) const;

  // Revalidates every frozen catalog source, then atomically creates the
  // existing inference worker job. Equivalent commits return the same job.
  [[nodiscard]] InferenceExecutionJob commit(std::string_view jobId,
                                             std::int64_t committedAt,
                                             std::string_view requestedBackend = {}) const;

  [[nodiscard]] InferenceExecutionJob status(std::string_view jobId) const;

  [[nodiscard]] InferenceExecutionJob cancel(std::string_view jobId,
                                             std::int64_t cancelledAt) const;

  [[nodiscard]] InferenceExecutionResultPage results(std::string_view jobId, std::size_t limit,
                                                     std::optional<std::string_view> cursor,
                                                     std::int64_t now) const;

  // Resolves an adapter-private source immediately before execution and repeats
  // the file identity check. The path never enters public execution DTOs.
  [[nodiscard]] std::filesystem::path resolveSource(
    const CatalogInferenceSourceDescriptor& source) const;

 private:
  catalog::CatalogDatabase& database_;
  CatalogInferenceExecutionSource source_;
  CatalogInferenceExecutionRepository repository_;
  InferenceExecutionService service_;
};

}  // namespace tagger::service
