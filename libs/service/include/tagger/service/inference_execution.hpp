#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "tagger/inference/inference_runtime.hpp"

namespace tagger::service {

inline constexpr int kInferenceNodeSchemaVersion = 1;
inline constexpr int kInferenceNodeProtocolVersion = 1;
inline constexpr std::string_view kInferenceNodeProtocol = "tagger-inference-node";

enum class InferenceExecutionErrorCode {
  invalidRequest,
  requestTooLarge,
  unsupportedMediaType,
  unsupportedModel,
  modelRevisionMismatch,
  preprocessVersionMismatch,
  idempotencyConflict,
  jobLimitExceeded,
  inputConflict,
  inputsIncomplete,
  imageDecodeFailed,
  inferenceFailed,
  jobNotFound,
  resultExpired,
};

[[nodiscard]] std::string_view inferenceExecutionErrorCodeName(
    InferenceExecutionErrorCode code) noexcept;

class InferenceExecutionException final : public std::runtime_error {
 public:
  InferenceExecutionException(InferenceExecutionErrorCode code,
                              std::string message);

  [[nodiscard]] InferenceExecutionErrorCode code() const noexcept;

 private:
  InferenceExecutionErrorCode code_;
};

struct InferenceExecutionLimits {
  std::size_t maximumItemsPerJob = 10'000;
  std::uint64_t maximumBytesPerItem = 16ULL * 1024ULL * 1024ULL;
  std::uint64_t maximumControlBytes = 4ULL * 1024ULL * 1024ULL;
  std::size_t maximumActiveJobsPerOwner = 2;
  std::int64_t resultRetentionSeconds = 86'400;
};

struct InferenceExecutionModelIdentity {
  std::string modelId;
  std::string revision;
  std::string artifactRevision;
  std::string vocabularyRevision;
  int preprocessVersion = 0;

  friend bool operator==(const InferenceExecutionModelIdentity&,
                         const InferenceExecutionModelIdentity&) = default;
};

struct InferenceExecutionCandidatePolicy {
  std::size_t generalLimit = 0;
  std::size_t characterLimit = 0;
  std::string rating;
};

struct InferenceExecutionModelCapability {
  InferenceExecutionModelIdentity identity;
  std::size_t tagCount = 0;
  std::vector<std::string> acceptedEncodings;
  std::size_t inputWidth = 0;
  std::size_t inputHeight = 0;
  InferenceExecutionCandidatePolicy candidatePolicy;
};

struct InferenceExecutionCapabilities {
  int schemaVersion = kInferenceNodeSchemaVersion;
  std::string protocol{ kInferenceNodeProtocol };
  int protocolVersion = kInferenceNodeProtocolVersion;
  std::string nodeId;
  std::string serverVersion;
  std::vector<std::string> features;
  InferenceExecutionLimits limits;
  std::vector<InferenceExecutionModelCapability> models;
};

struct UploadedInferenceInputDescriptor {
  std::string encoding;
  std::uint64_t byteLength = 0;
  std::string sha256;
};

struct CatalogInferenceSourceDescriptor {
  // Adapter-private references. They are never part of a network result DTO.
  std::string sourceKey;
  std::string sourceIdentity;
};

using InferenceExecutionInputDescriptor =
    std::variant<UploadedInferenceInputDescriptor,
                 CatalogInferenceSourceDescriptor>;

struct InferenceExecutionItemInput {
  std::string clientImageId;
  InferenceExecutionInputDescriptor descriptor;
};

struct CreateInferenceExecutionRequest {
  int schemaVersion = kInferenceNodeSchemaVersion;
  std::string ownerId;
  std::string requestId;
  InferenceExecutionModelIdentity model;
  std::vector<InferenceExecutionItemInput> items;
};

enum class InferenceExecutionJobStatus {
  awaitingUpload,
  queued,
  running,
  succeeded,
  failed,
  cancelled,
};

enum class InferenceExecutionItemStatus {
  pending,
  ready,
  running,
  succeeded,
  failed,
  cancelled,
};

struct InferenceExecutionError {
  InferenceExecutionErrorCode code = InferenceExecutionErrorCode::invalidRequest;
  bool retryable = false;
};

struct InferenceExecutionJob {
  std::string jobId;
  std::string requestId;
  InferenceExecutionModelIdentity model;
  InferenceExecutionJobStatus status = InferenceExecutionJobStatus::awaitingUpload;
  std::size_t completedItems = 0;
  std::size_t totalItems = 0;
  std::vector<std::string> missingInputs;
  std::int64_t createdAt = 0;
  std::int64_t updatedAt = 0;
  std::optional<std::int64_t> completedAt;
  std::optional<std::int64_t> expiresAt;
  std::optional<std::int64_t> retryAfterMilliseconds;
  std::optional<InferenceExecutionError> error;
};

struct InferenceExecutionTag {
  std::size_t tagIndex = 0;
  std::string name;
  int category = 0;
  float confidence = 0.0F;
};

struct InferenceExecutionItemResult {
  std::string clientImageId;
  InferenceExecutionItemStatus status = InferenceExecutionItemStatus::pending;
  std::optional<std::string> backend;
  std::optional<std::int64_t> completedAt;
  std::vector<InferenceExecutionTag> tags;
  std::vector<InferenceExecutionTag> displayTags;
  std::optional<InferenceExecutionError> error;
};

struct InferenceExecutionResultPage {
  std::string jobId;
  InferenceExecutionModelIdentity model;
  std::vector<InferenceExecutionItemResult> items;
  std::optional<std::string> nextCursor;
};

[[nodiscard]] InferenceExecutionCapabilities buildInferenceExecutionCapabilities(
    std::string nodeId, std::string serverVersion,
    std::span<const inference::ModelManifest> manifests,
    InferenceExecutionLimits limits = {});

// Validates the complete model identity and all item/resource limits. The
// returned digest is stable for an equivalent ordered request and is suitable
// for the (ownerId, requestId) idempotency record. It contains no source bytes.
[[nodiscard]] std::string validateAndHashCreateInferenceExecutionRequest(
    const CreateInferenceExecutionRequest& request,
    const InferenceExecutionCapabilities& capabilities);

[[nodiscard]] bool canTransitionInferenceExecutionJob(
    InferenceExecutionJobStatus from,
    InferenceExecutionJobStatus to) noexcept;

void validateInferenceExecutionItemResult(
    const InferenceExecutionItemResult& result, std::size_t vocabularySize);

}  // namespace tagger::service
