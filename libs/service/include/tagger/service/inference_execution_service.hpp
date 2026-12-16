#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "tagger/inference/prediction_postprocessor.hpp"
#include "tagger/service/inference_execution.hpp"

namespace tagger::service {

struct StoredInferenceExecution {
  InferenceExecutionJob job;
  std::string ownerId;
  std::string requestHash;
  std::vector<InferenceExecutionItemInput> items;
};

struct StoredInferenceExecutionResultPage {
  std::vector<InferenceExecutionItemResult> items;
  std::optional<std::size_t> nextOrdinal;
};

class InferenceExecutionRepository {
 public:
  virtual ~InferenceExecutionRepository() = default;

  [[nodiscard]] virtual StoredInferenceExecution create(
    std::string executionId, const CreateInferenceExecutionRequest& request,
    std::string requestHash, std::size_t maximumActiveJobsPerOwner,
    std::int64_t createdAt, std::int64_t expiresAt) = 0;
  [[nodiscard]] virtual std::optional<StoredInferenceExecution> find(
    std::string_view ownerId, std::string_view executionId) const = 0;
  [[nodiscard]] virtual InferenceExecutionJob commit(std::string_view ownerId,
                                                     std::string_view executionId,
                                                     std::int64_t committedAt) = 0;
  [[nodiscard]] virtual InferenceExecutionJob cancel(std::string_view ownerId,
                                                     std::string_view executionId,
                                                     std::int64_t cancelledAt) = 0;
  [[nodiscard]] virtual StoredInferenceExecutionResultPage results(
    std::string_view ownerId, std::string_view executionId, std::optional<std::size_t> afterOrdinal,
    std::size_t limit) const = 0;
};

class InferenceExecutionInputSource {
 public:
  virtual ~InferenceExecutionInputSource() = default;

  // Implementations revalidate immutable source identity without exposing a
  // path or transport-specific staging reference to the execution service.
  virtual void validate(const InferenceExecutionInputDescriptor& input) const = 0;
  [[nodiscard]] virtual std::filesystem::path resolve(
    const InferenceExecutionInputDescriptor& input) const = 0;
};

struct SuccessfulInferenceExecutionItem {
  std::string executionId;
  std::size_t ordinal = 0;
  std::string sourceKey;
  InferenceExecutionModelIdentity model;
  inference::InferenceBackend backend = inference::InferenceBackend::onnxCpu;
  inference::SelectedPredictions predictions;
  std::vector<inference::TagIndex> displayTagIndices;
  std::int64_t startedAt = 0;
  std::int64_t completedAt = 0;
};

class InferenceExecutionResultSink {
 public:
  virtual ~InferenceExecutionResultSink() = default;

  virtual void beginItems(std::string_view executionId, std::size_t firstOrdinal, std::size_t count,
                          std::int64_t startedAt) = 0;
  virtual void succeedItem(SuccessfulInferenceExecutionItem item) = 0;
  virtual void failItem(std::string_view executionId, std::size_t ordinal,
                        InferenceExecutionErrorCode errorCode, bool retryable,
                        std::int64_t completedAt) = 0;
  virtual void finish(std::string_view executionId, std::int64_t completedAt) = 0;
  virtual void fail(std::string_view executionId, InferenceExecutionErrorCode errorCode,
                    bool retryable, std::int64_t completedAt) = 0;
};

class InferenceExecutionService {
 public:
  InferenceExecutionService(std::string ownerId, InferenceExecutionCapabilities capabilities,
                            InferenceExecutionRepository& repository,
                            const InferenceExecutionInputSource& inputSource);

  [[nodiscard]] const InferenceExecutionCapabilities& capabilities() const noexcept;
  [[nodiscard]] InferenceExecutionJob create(const CreateInferenceExecutionRequest& request,
                                             std::int64_t createdAt) const;
  [[nodiscard]] InferenceExecutionJob commit(std::string_view executionId,
                                             std::int64_t committedAt) const;
  [[nodiscard]] InferenceExecutionJob status(std::string_view executionId) const;
  [[nodiscard]] InferenceExecutionJob cancel(std::string_view executionId,
                                             std::int64_t cancelledAt) const;
  [[nodiscard]] InferenceExecutionResultPage results(std::string_view executionId,
                                                     std::size_t limit,
                                                     std::optional<std::string_view> cursor,
                                                     std::int64_t now) const;

 private:
  [[nodiscard]] StoredInferenceExecution requireExecution(std::string_view executionId) const;

  std::string ownerId_;
  InferenceExecutionCapabilities capabilities_;
  InferenceExecutionRepository& repository_;
  const InferenceExecutionInputSource& inputSource_;
};

}  // namespace tagger::service
