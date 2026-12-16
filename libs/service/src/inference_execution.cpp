#include "tagger/service/inference_execution.hpp"

#include <openssl/sha.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <sstream>
#include <unordered_set>

#include "tagger/core/uuid.hpp"

namespace tagger::service {
namespace {

bool isLowerHexSha256(std::string_view value) {
  if (!value.starts_with("sha256:"))
    return false;
  value.remove_prefix(7);
  return value.size() == 64 && std::ranges::all_of(value, [](char character) {
           return (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f');
         });
}

std::string protocolHash(std::string_view value) {
  std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
  if (SHA256(reinterpret_cast<const unsigned char*>(value.data()), value.size(), digest.data()) ==
      nullptr) {
    throw std::runtime_error("SHA-256 failed while hashing inference request");
  }
  constexpr char digits[] = "0123456789abcdef";
  std::string result = "sha256:";
  result.reserve(7 + digest.size() * 2);
  for (const auto byte : digest) {
    result.push_back(digits[byte >> 4]);
    result.push_back(digits[byte & 0x0f]);
  }
  return result;
}

void appendField(std::ostringstream& stream, std::string_view value) {
  stream << value.size() << ':' << value << ';';
}

InferenceExecutionModelIdentity protocolIdentity(const inference::ModelManifest& manifest) {
  return {
    manifest.modelId,           manifest.semanticModelRevision,
    manifest.artifactRevision,  manifest.vocabularyRevision,
    manifest.preprocessVersion,
  };
}

const InferenceExecutionModelCapability* findModelCapability(
  const InferenceExecutionCapabilities& capabilities,
  const InferenceExecutionModelIdentity& identity) {
  const auto exact = std::ranges::find_if(
    capabilities.models, [&](const auto& model) { return model.identity == identity; });
  if (exact != capabilities.models.end())
    return &*exact;

  const auto sameModel = std::ranges::find_if(capabilities.models, [&](const auto& model) {
    return model.identity.modelId == identity.modelId;
  });
  if (sameModel == capabilities.models.end()) {
    throw InferenceExecutionException(InferenceExecutionErrorCode::unsupportedModel,
                                      "The requested inference model is not available.");
  }
  if (sameModel->identity.preprocessVersion != identity.preprocessVersion) {
    throw InferenceExecutionException(InferenceExecutionErrorCode::preprocessVersionMismatch,
                                      "The requested preprocess version is not available.");
  }
  throw InferenceExecutionException(InferenceExecutionErrorCode::modelRevisionMismatch,
                                    "The requested inference model revision is not available.");
}

}  // namespace

std::string_view inferenceExecutionErrorCodeName(InferenceExecutionErrorCode code) noexcept {
  switch (code) {
    case InferenceExecutionErrorCode::invalidRequest:
      return "invalid_request";
    case InferenceExecutionErrorCode::requestTooLarge:
      return "request_too_large";
    case InferenceExecutionErrorCode::unsupportedMediaType:
      return "unsupported_media_type";
    case InferenceExecutionErrorCode::unsupportedModel:
      return "unsupported_model";
    case InferenceExecutionErrorCode::modelRevisionMismatch:
      return "model_revision_mismatch";
    case InferenceExecutionErrorCode::preprocessVersionMismatch:
      return "preprocess_version_mismatch";
    case InferenceExecutionErrorCode::idempotencyConflict:
      return "idempotency_conflict";
    case InferenceExecutionErrorCode::jobLimitExceeded:
      return "job_limit_exceeded";
    case InferenceExecutionErrorCode::inputConflict:
      return "input_conflict";
    case InferenceExecutionErrorCode::inputsIncomplete:
      return "inputs_incomplete";
    case InferenceExecutionErrorCode::imageDecodeFailed:
      return "image_decode_failed";
    case InferenceExecutionErrorCode::inferenceFailed:
      return "inference_failed";
    case InferenceExecutionErrorCode::jobNotFound:
      return "job_not_found";
    case InferenceExecutionErrorCode::resultExpired:
      return "result_expired";
  }
  return "invalid_request";
}

InferenceExecutionException::InferenceExecutionException(InferenceExecutionErrorCode code,
                                                         std::string message)
  : std::runtime_error(std::move(message)), code_(code) {}

InferenceExecutionErrorCode InferenceExecutionException::code() const noexcept {
  return code_;
}

InferenceExecutionCapabilities buildInferenceExecutionCapabilities(
  std::string nodeId, std::string serverVersion,
  std::span<const inference::ModelManifest> manifests, InferenceExecutionLimits limits) {
  core::requireUuidV7(nodeId, "inference node ID");
  if (serverVersion.empty()) {
    throw std::invalid_argument("inference server version must not be empty");
  }
  if (limits.maximumItemsPerJob == 0 || limits.maximumBytesPerItem == 0 ||
      limits.maximumControlBytes == 0 || limits.maximumActiveJobsPerOwner == 0 ||
      limits.resultRetentionSeconds <= 0) {
    throw std::invalid_argument("inference execution limits must be positive");
  }

  InferenceExecutionCapabilities result;
  result.nodeId = std::move(nodeId);
  result.serverVersion = std::move(serverVersion);
  result.features = {"jobs.v1", "polling.v1"};
  result.limits = limits;
  result.models.reserve(manifests.size());
  for (const auto& manifest : manifests) {
    InferenceExecutionModelCapability capability;
    capability.identity = protocolIdentity(manifest);
    capability.tagCount = manifest.tagCount;
    capability.acceptedEncodings = manifest.acceptedUploadEncodings;
    capability.inputWidth = manifest.input.width;
    capability.inputHeight = manifest.input.height;
    capability.candidatePolicy = {
      manifest.general.candidateLimit,
      manifest.character.candidateLimit,
      manifest.rating.selection,
    };
    result.models.push_back(std::move(capability));
  }
  return result;
}

std::string validateAndHashCreateInferenceExecutionRequest(
  const CreateInferenceExecutionRequest& request,
  const InferenceExecutionCapabilities& capabilities) {
  if (request.schemaVersion != kInferenceNodeSchemaVersion) {
    throw InferenceExecutionException(InferenceExecutionErrorCode::invalidRequest,
                                      "Unsupported inference execution schema version.");
  }
  if (request.ownerId.empty()) {
    throw InferenceExecutionException(InferenceExecutionErrorCode::invalidRequest,
                                      "Inference execution owner is required.");
  }
  try {
    core::requireUuidV7(request.requestId, "inference request ID");
  } catch (const std::invalid_argument&) {
    throw InferenceExecutionException(InferenceExecutionErrorCode::invalidRequest,
                                      "Inference request ID must be UUIDv7.");
  }
  if (request.items.empty()) {
    throw InferenceExecutionException(InferenceExecutionErrorCode::invalidRequest,
                                      "Inference request must contain items.");
  }
  if (request.items.size() > capabilities.limits.maximumItemsPerJob) {
    throw InferenceExecutionException(InferenceExecutionErrorCode::requestTooLarge,
                                      "Inference request has too many items.");
  }

  const auto* model = findModelCapability(capabilities, request.model);
  std::unordered_set<std::string> clientImageIds;
  clientImageIds.reserve(request.items.size());
  std::ostringstream canonical;
  appendField(canonical, request.ownerId);
  appendField(canonical, request.requestId);
  appendField(canonical, request.model.modelId);
  appendField(canonical, request.model.revision);
  appendField(canonical, request.model.artifactRevision);
  appendField(canonical, request.model.vocabularyRevision);
  canonical << request.model.preprocessVersion << ';' << request.items.size() << ';';

  for (const auto& item : request.items) {
    try {
      core::requireUuidV7(item.clientImageId, "client image ID");
    } catch (const std::invalid_argument&) {
      throw InferenceExecutionException(InferenceExecutionErrorCode::invalidRequest,
                                        "Client image ID must be UUIDv7.");
    }
    if (!clientImageIds.insert(item.clientImageId).second) {
      throw InferenceExecutionException(InferenceExecutionErrorCode::invalidRequest,
                                        "Client image IDs must be unique.");
    }
    appendField(canonical, item.clientImageId);
    if (const auto* upload = std::get_if<UploadedInferenceInputDescriptor>(&item.descriptor)) {
      if (std::ranges::find(model->acceptedEncodings, upload->encoding) ==
          model->acceptedEncodings.end()) {
        throw InferenceExecutionException(InferenceExecutionErrorCode::unsupportedMediaType,
                                          "The requested input encoding is not supported.");
      }
      if (upload->byteLength == 0 || upload->byteLength > capabilities.limits.maximumBytesPerItem) {
        throw InferenceExecutionException(InferenceExecutionErrorCode::requestTooLarge,
                                          "Inference input byte length is invalid.");
      }
      if (!isLowerHexSha256(upload->sha256)) {
        throw InferenceExecutionException(InferenceExecutionErrorCode::invalidRequest,
                                          "Inference input SHA-256 is invalid.");
      }
      appendField(canonical, "upload");
      appendField(canonical, upload->encoding);
      canonical << upload->byteLength << ';';
      appendField(canonical, upload->sha256);
    } else {
      const auto& source = std::get<CatalogInferenceSourceDescriptor>(item.descriptor);
      if (source.sourceKey.empty() || source.sourceIdentity.empty()) {
        throw InferenceExecutionException(InferenceExecutionErrorCode::invalidRequest,
                                          "Catalog inference source identity is invalid.");
      }
      appendField(canonical, "catalog");
      appendField(canonical, source.sourceKey);
      appendField(canonical, source.sourceIdentity);
    }
  }
  return protocolHash(canonical.str());
}

bool canTransitionInferenceExecutionJob(InferenceExecutionJobStatus from,
                                        InferenceExecutionJobStatus to) noexcept {
  if (from == to)
    return true;
  switch (from) {
    case InferenceExecutionJobStatus::awaitingUpload:
      return to == InferenceExecutionJobStatus::queued ||
             to == InferenceExecutionJobStatus::cancelled;
    case InferenceExecutionJobStatus::queued:
      return to == InferenceExecutionJobStatus::running ||
             to == InferenceExecutionJobStatus::cancelled ||
             to == InferenceExecutionJobStatus::failed;
    case InferenceExecutionJobStatus::running:
      return to == InferenceExecutionJobStatus::succeeded ||
             to == InferenceExecutionJobStatus::failed ||
             to == InferenceExecutionJobStatus::cancelled;
    case InferenceExecutionJobStatus::succeeded:
    case InferenceExecutionJobStatus::failed:
    case InferenceExecutionJobStatus::cancelled:
      return false;
  }
  return false;
}

void validateInferenceExecutionItemResult(const InferenceExecutionItemResult& result,
                                          std::size_t vocabularySize) {
  if (!core::isUuidV7(result.clientImageId)) {
    throw InferenceExecutionException(InferenceExecutionErrorCode::invalidRequest,
                                      "Result client image ID must be UUIDv7.");
  }
  const bool succeeded = result.status == InferenceExecutionItemStatus::succeeded;
  const bool failed = result.status == InferenceExecutionItemStatus::failed;
  if ((succeeded && result.error) || (failed != result.error.has_value()) ||
      (!succeeded && (!result.tags.empty() || !result.displayTags.empty()))) {
    throw InferenceExecutionException(InferenceExecutionErrorCode::invalidRequest,
                                      "Result status, tags, and error are inconsistent.");
  }
  const auto validateTags = [&](const std::vector<InferenceExecutionTag>& tags) {
    for (const auto& tag : tags) {
      if (tag.tagIndex >= vocabularySize || tag.name.empty() || !std::isfinite(tag.confidence) ||
          tag.confidence < 0.0F || tag.confidence > 1.0F) {
        throw InferenceExecutionException(InferenceExecutionErrorCode::invalidRequest,
                                          "Inference result tag is invalid.");
      }
    }
  };
  validateTags(result.tags);
  validateTags(result.displayTags);
}

}  // namespace tagger::service
