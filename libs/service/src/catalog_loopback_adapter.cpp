#include "tagger/service/catalog_loopback_adapter.hpp"

#include <stdexcept>
#include <unordered_set>

#include "tagger/core/uuid.hpp"

namespace tagger::service {
namespace {

inline constexpr std::string_view kCatalogLoopbackOwner = "catalog-loopback";

void requireLoopbackUuid(std::string_view value) {
  try {
    core::requireUuidV7(value, "catalog loopback image ID");
  } catch (const std::invalid_argument&) {
    throw InferenceExecutionException(InferenceExecutionErrorCode::invalidRequest,
                                      "Catalog loopback image identities must be UUIDv7.");
  }
}

InferenceExecutionCapabilities loopbackCapabilities(InferenceExecutionCapabilities capabilities) {
  capabilities.features = {"jobs.v1", "polling.v1", "catalog-loopback-input.v1"};
  return capabilities;
}

}  // namespace

CatalogLoopbackAdapter::CatalogLoopbackAdapter(catalog::CatalogDatabase& database,
                                               InferenceExecutionCapabilities capabilities)
  : database_(database),
    source_(database),
    repository_(database),
    service_(std::string(kCatalogLoopbackOwner), loopbackCapabilities(std::move(capabilities)),
             repository_, source_) {}

const InferenceExecutionCapabilities& CatalogLoopbackAdapter::capabilities() const noexcept {
  return service_.capabilities();
}

PreparedCatalogLoopbackRequest CatalogLoopbackAdapter::prepareCreate(
  std::string requestId, InferenceExecutionModelIdentity model,
  const std::vector<CatalogLoopbackItem>& items) const {
  CreateInferenceExecutionRequest request;
  request.ownerId = std::string(kCatalogLoopbackOwner);
  request.requestId = std::move(requestId);
  request.model = std::move(model);
  request.items.reserve(items.size());
  std::unordered_set<std::string> clientIds;
  std::unordered_set<std::string> catalogIds;
  for (const auto& item : items) {
    requireLoopbackUuid(item.clientImageId);
    requireLoopbackUuid(item.catalogImageId);
    if (!clientIds.insert(item.clientImageId).second ||
        !catalogIds.insert(item.catalogImageId).second) {
      throw InferenceExecutionException(InferenceExecutionErrorCode::invalidRequest,
                                        "Catalog loopback image identities must be unique.");
    }
    request.items.push_back({item.clientImageId, source_.describe(item.catalogImageId)});
  }
  return {request,
          validateAndHashCreateInferenceExecutionRequest(request, service_.capabilities())};
}

InferenceExecutionJob CatalogLoopbackAdapter::create(std::string requestId,
                                                     InferenceExecutionModelIdentity model,
                                                     const std::vector<CatalogLoopbackItem>& items,
                                                     std::int64_t createdAt) const {
  const auto prepared = prepareCreate(std::move(requestId), std::move(model), items);
  return service_.create(prepared.request, createdAt);
}

InferenceExecutionJob CatalogLoopbackAdapter::commit(std::string_view jobId,
                                                     std::int64_t committedAt,
                                                     std::string_view requestedBackend) const {
  if (requestedBackend.empty()) return service_.commit(jobId, committedAt);
  const auto stored = repository_.find(kCatalogLoopbackOwner, jobId);
  if (!stored) {
    throw InferenceExecutionException(InferenceExecutionErrorCode::jobNotFound,
                                      "The inference execution was not found.");
  }
  for (const auto& item : stored->items) source_.validate(item.descriptor);
  // Publish the selection with the queued job, before a worker can claim it.
  static_cast<void>(database_.commitCatalogInferenceExecution(
      kCatalogLoopbackOwner, stored->job.requestId, committedAt, requestedBackend));
  return service_.status(jobId);
}

InferenceExecutionJob CatalogLoopbackAdapter::status(std::string_view jobId) const {
  return service_.status(jobId);
}

InferenceExecutionJob CatalogLoopbackAdapter::cancel(std::string_view jobId,
                                                     std::int64_t cancelledAt) const {
  return service_.cancel(jobId, cancelledAt);
}

InferenceExecutionResultPage CatalogLoopbackAdapter::results(std::string_view jobId,
                                                             std::size_t limit,
                                                             std::optional<std::string_view> cursor,
                                                             std::int64_t now) const {
  return service_.results(jobId, limit, cursor, now);
}

std::filesystem::path CatalogLoopbackAdapter::resolveSource(
  const CatalogInferenceSourceDescriptor& source) const {
  return source_.resolve(source);
}

}  // namespace tagger::service
