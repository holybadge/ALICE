#include "tagger/service/inference_execution_service.hpp"

#include <json/json.h>

#include <limits>
#include <memory>
#include <stdexcept>

#include "tagger/core/uuid.hpp"

namespace tagger::service {
namespace {

std::string writeJson(const Json::Value& value) {
  Json::StreamWriterBuilder builder;
  builder["indentation"] = "";
  builder["commentStyle"] = "None";
  return Json::writeString(builder, value);
}

std::string hexEncode(std::string_view value) {
  constexpr char digits[] = "0123456789abcdef";
  std::string result;
  result.reserve(value.size() * 2);
  for (const unsigned char byte : value) {
    result.push_back(digits[byte >> 4]);
    result.push_back(digits[byte & 0x0f]);
  }
  return result;
}

std::string hexDecode(std::string_view value) {
  if (value.empty() || value.size() % 2 != 0) {
    throw InferenceExecutionException(InferenceExecutionErrorCode::invalidRequest,
                                      "Inference result cursor is invalid.");
  }
  const auto nibble = [](char character) -> int {
    if (character >= '0' && character <= '9')
      return character - '0';
    if (character >= 'a' && character <= 'f')
      return character - 'a' + 10;
    return -1;
  };
  std::string result;
  result.reserve(value.size() / 2);
  for (std::size_t index = 0; index < value.size(); index += 2) {
    const int high = nibble(value[index]);
    const int low = nibble(value[index + 1]);
    if (high < 0 || low < 0) {
      throw InferenceExecutionException(InferenceExecutionErrorCode::invalidRequest,
                                        "Inference result cursor is invalid.");
    }
    result.push_back(static_cast<char>((high << 4) | low));
  }
  return result;
}

Json::Value parseCursor(std::string_view value) {
  const std::string decoded = hexDecode(value);
  Json::CharReaderBuilder builder;
  builder["collectComments"] = false;
  builder["rejectDupKeys"] = true;
  std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  Json::Value result;
  std::string errors;
  if (!reader->parse(decoded.data(), decoded.data() + decoded.size(), &result, &errors) ||
      !result.isObject() ||
      result.getMemberNames() !=
        std::vector<std::string>({"itemCount", "jobId", "lastOrdinal", "requestHash", "v"}) ||
      !result["v"].isInt() || result["v"].asInt() != 1 || !result["jobId"].isString() ||
      !result["requestHash"].isString() || !result["itemCount"].isUInt64() ||
      !result["lastOrdinal"].isUInt64()) {
    throw InferenceExecutionException(InferenceExecutionErrorCode::invalidRequest,
                                      "Inference result cursor is invalid.");
  }
  return result;
}

void requireTime(std::int64_t value, std::string_view operation) {
  if (value < 0) {
    throw InferenceExecutionException(
      InferenceExecutionErrorCode::invalidRequest,
      "Inference execution " + std::string(operation) + " time is invalid.");
  }
}

}  // namespace

InferenceExecutionService::InferenceExecutionService(
  std::string ownerId, InferenceExecutionCapabilities capabilities,
  InferenceExecutionRepository& repository, const InferenceExecutionInputSource& inputSource)
  : ownerId_(std::move(ownerId)),
    capabilities_(std::move(capabilities)),
    repository_(repository),
    inputSource_(inputSource) {
  if (ownerId_.empty())
    throw std::invalid_argument("inference execution owner is required");
}

const InferenceExecutionCapabilities& InferenceExecutionService::capabilities() const noexcept {
  return capabilities_;
}

InferenceExecutionJob InferenceExecutionService::create(
  const CreateInferenceExecutionRequest& request, std::int64_t createdAt) const {
  requireTime(createdAt, "creation");
  if (request.ownerId != ownerId_) {
    throw InferenceExecutionException(InferenceExecutionErrorCode::invalidRequest,
                                      "Inference execution owner is invalid.");
  }
  if (capabilities_.limits.resultRetentionSeconds >
      (std::numeric_limits<std::int64_t>::max() - createdAt) / 1'000) {
    throw InferenceExecutionException(InferenceExecutionErrorCode::invalidRequest,
                                      "Inference execution creation time is invalid.");
  }
  const std::string requestHash =
    validateAndHashCreateInferenceExecutionRequest(request, capabilities_);
  for (const auto& item : request.items)
    inputSource_.validate(item.descriptor);
  const auto stored =
    repository_.create(core::generateUuidV7(), request, requestHash,
                       capabilities_.limits.maximumActiveJobsPerOwner, createdAt,
                       createdAt + capabilities_.limits.resultRetentionSeconds * 1'000);
  return stored.job;
}

StoredInferenceExecution InferenceExecutionService::requireExecution(
  std::string_view executionId) const {
  try {
    core::requireUuidV7(executionId, "inference execution ID");
  } catch (const std::invalid_argument&) {
    throw InferenceExecutionException(InferenceExecutionErrorCode::invalidRequest,
                                      "Inference execution ID must be UUIDv7.");
  }
  const auto stored = repository_.find(ownerId_, executionId);
  if (!stored) {
    throw InferenceExecutionException(InferenceExecutionErrorCode::jobNotFound,
                                      "The inference execution was not found.");
  }
  return *stored;
}

InferenceExecutionJob InferenceExecutionService::commit(std::string_view executionId,
                                                        std::int64_t committedAt) const {
  requireTime(committedAt, "commit");
  const auto stored = requireExecution(executionId);
  for (const auto& item : stored.items)
    inputSource_.validate(item.descriptor);
  return repository_.commit(ownerId_, executionId, committedAt);
}

InferenceExecutionJob InferenceExecutionService::status(std::string_view executionId) const {
  return requireExecution(executionId).job;
}

InferenceExecutionJob InferenceExecutionService::cancel(std::string_view executionId,
                                                        std::int64_t cancelledAt) const {
  requireTime(cancelledAt, "cancellation");
  static_cast<void>(requireExecution(executionId));
  return repository_.cancel(ownerId_, executionId, cancelledAt);
}

InferenceExecutionResultPage InferenceExecutionService::results(
  std::string_view executionId, std::size_t limit, std::optional<std::string_view> cursor,
  std::int64_t now) const {
  if (limit == 0 || limit > 1000) {
    throw InferenceExecutionException(InferenceExecutionErrorCode::invalidRequest,
                                      "Inference result page request is invalid.");
  }
  requireTime(now, "result query");
  const auto stored = requireExecution(executionId);
  if (!stored.job.expiresAt || now > *stored.job.expiresAt) {
    throw InferenceExecutionException(InferenceExecutionErrorCode::resultExpired,
                                      "The inference execution results expired.");
  }

  std::optional<std::size_t> afterOrdinal;
  if (cursor) {
    const Json::Value decoded = parseCursor(*cursor);
    if (decoded["jobId"].asString() != executionId ||
        decoded["requestHash"].asString() != stored.requestHash ||
        decoded["itemCount"].asUInt64() != stored.items.size() ||
        decoded["lastOrdinal"].asUInt64() >= stored.items.size() ||
        decoded["lastOrdinal"].asUInt64() >
          static_cast<Json::UInt64>(std::numeric_limits<std::size_t>::max())) {
      throw InferenceExecutionException(InferenceExecutionErrorCode::invalidRequest,
                                        "Inference result cursor does not match the job.");
    }
    afterOrdinal = static_cast<std::size_t>(decoded["lastOrdinal"].asUInt64());
  }

  auto persisted = repository_.results(ownerId_, executionId, afterOrdinal, limit);
  InferenceExecutionResultPage result;
  result.jobId = stored.job.jobId;
  result.model = stored.job.model;
  result.items = std::move(persisted.items);
  if (persisted.nextOrdinal) {
    Json::Value next(Json::objectValue);
    next["v"] = 1;
    next["jobId"] = stored.job.jobId;
    next["requestHash"] = stored.requestHash;
    next["itemCount"] = Json::UInt64(stored.items.size());
    next["lastOrdinal"] = Json::UInt64(*persisted.nextOrdinal);
    result.nextCursor = hexEncode(writeJson(next));
  }
  return result;
}

}  // namespace tagger::service
