#include "tagger/service/inference_execution.hpp"

#include <array>
#include <filesystem>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>

#include "tagger/core/uuid.hpp"
#include "tagger/service/inference_execution_service.hpp"

namespace {
using namespace tagger;
using namespace tagger::service;

constexpr std::string_view kNodeId = "01234567-89ab-7234-9678-9abcdef01122";
constexpr std::string_view kRequestId = "01234567-89ab-7567-8678-9abcdef01122";
constexpr std::string_view kImageId = "01234567-89ab-789a-9678-9abcdef01122";
constexpr std::string_view kSecondImageId = "01234567-89ab-7abc-a678-9abcdef01122";
constexpr std::string_view kHash =
  "sha256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

void require(bool condition, std::string_view message) {
  if (!condition)
    throw std::runtime_error(std::string(message));
}

template <typename Function>
void requireCode(Function&& function, InferenceExecutionErrorCode expected) {
  try {
    function();
  } catch (const InferenceExecutionException& error) {
    require(error.code() == expected, "unexpected inference execution error code");
    return;
  }
  throw std::runtime_error("expected inference execution exception");
}

inference::ModelManifest manifest() {
  inference::ModelManifest manifest;
  manifest.modelId = "test-model";
  manifest.semanticModelRevision = std::string(kHash);
  manifest.artifactRevision = std::string(kHash);
  manifest.vocabularyRevision = std::string(kHash);
  manifest.preprocessVersion = 1;
  manifest.tagCount = 2;
  manifest.input = {inference::TensorLayout::nhwc, 448, 448, 3};
  manifest.acceptedUploadEncodings = {"image/webp", "image/png"};
  manifest.general.candidateLimit = 64;
  manifest.character.candidateLimit = 32;
  manifest.rating.selection = "argmax";
  return manifest;
}

InferenceExecutionCapabilities capabilities() {
  const auto model = manifest();
  return buildInferenceExecutionCapabilities(std::string(kNodeId), "0.1.0", std::span(&model, 1));
}

CreateInferenceExecutionRequest request() {
  CreateInferenceExecutionRequest value;
  value.ownerId = "catalog-loopback";
  value.requestId = std::string(kRequestId);
  value.model = {"test-model", std::string(kHash), std::string(kHash), std::string(kHash), 1};
  value.items.push_back({
    std::string(kImageId),
    CatalogInferenceSourceDescriptor{"catalog-image", "asset-identity"},
  });
  return value;
}

void testCapabilities() {
  const auto result = capabilities();
  require(result.schemaVersion == 1 && result.protocolVersion == 1,
          "capability versions are incorrect");
  require(result.protocol == "tagger-inference-node", "protocol is incorrect");
  require(result.features.size() == 2 && result.features[0] == "jobs.v1",
          "loopback capability features are incorrect");
  require(result.models.size() == 1, "model capability was not emitted");
  const auto& model = result.models.front();
  require(model.identity.modelId == "test-model" && model.identity.preprocessVersion == 1,
          "model identity is incorrect");
  require(model.inputWidth == 448 && model.inputHeight == 448 && model.tagCount == 2,
          "model dimensions are incorrect");
  require(model.candidatePolicy.generalLimit == 64 && model.candidatePolicy.characterLimit == 32 &&
            model.candidatePolicy.rating == "argmax",
          "candidate policy is incorrect");
}

void testCreateValidationAndHash() {
  const auto caps = capabilities();
  auto first = request();
  const auto digest = validateAndHashCreateInferenceExecutionRequest(first, caps);
  require(digest.starts_with("sha256:") && digest.size() == 71, "request digest is malformed");
  require(validateAndHashCreateInferenceExecutionRequest(first, caps) == digest,
          "equivalent request digest is unstable");

  auto changed = first;
  std::get<CatalogInferenceSourceDescriptor>(changed.items.front().descriptor).sourceIdentity =
    "changed";
  require(validateAndHashCreateInferenceExecutionRequest(changed, caps) != digest,
          "source identity was omitted from request digest");

  auto duplicate = first;
  duplicate.items.push_back(duplicate.items.front());
  requireCode(
    [&] { static_cast<void>(validateAndHashCreateInferenceExecutionRequest(duplicate, caps)); },
    InferenceExecutionErrorCode::invalidRequest);

  auto wrongRevision = first;
  wrongRevision.model.artifactRevision =
    "sha256:ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff";
  requireCode(
    [&] { static_cast<void>(validateAndHashCreateInferenceExecutionRequest(wrongRevision, caps)); },
    InferenceExecutionErrorCode::modelRevisionMismatch);

  auto wrongPreprocess = first;
  wrongPreprocess.model.preprocessVersion = 2;
  requireCode(
    [&] {
      static_cast<void>(validateAndHashCreateInferenceExecutionRequest(wrongPreprocess, caps));
    },
    InferenceExecutionErrorCode::preprocessVersionMismatch);

  auto badEncoding = first;
  badEncoding.items.front().descriptor =
    UploadedInferenceInputDescriptor{"image/jpeg", 100, std::string(kHash)};
  requireCode(
    [&] { static_cast<void>(validateAndHashCreateInferenceExecutionRequest(badEncoding, caps)); },
    InferenceExecutionErrorCode::unsupportedMediaType);

  auto bareDigest = first;
  bareDigest.items.front().descriptor =
    UploadedInferenceInputDescriptor{"image/webp", 100, std::string(kHash).substr(7)};
  requireCode(
    [&] { static_cast<void>(validateAndHashCreateInferenceExecutionRequest(bareDigest, caps)); },
    InferenceExecutionErrorCode::invalidRequest);

  auto tooLarge = first;
  tooLarge.items.front().descriptor = UploadedInferenceInputDescriptor{
    "image/webp", caps.limits.maximumBytesPerItem + 1, std::string(kHash)};
  requireCode(
    [&] { static_cast<void>(validateAndHashCreateInferenceExecutionRequest(tooLarge, caps)); },
    InferenceExecutionErrorCode::requestTooLarge);

  auto maximumItems = first;
  maximumItems.items.clear();
  maximumItems.items.reserve(caps.limits.maximumItemsPerJob + 1);
  const std::array<std::uint8_t, 10> uuidEntropy{};
  for (std::size_t index = 0; index < caps.limits.maximumItemsPerJob; ++index) {
    maximumItems.items.push_back(
      {core::uuidV7FromParts(10'000 + index, uuidEntropy),
       CatalogInferenceSourceDescriptor{"catalog-image-" + std::to_string(index),
                                        "asset-identity-" + std::to_string(index)}});
  }
  const auto maximumDigest =
    validateAndHashCreateInferenceExecutionRequest(maximumItems, caps);
  require(maximumDigest.starts_with("sha256:") && maximumDigest.size() == 71,
          "10,000-item inference request was rejected");
  maximumItems.items.push_back(
    {core::uuidV7FromParts(20'000, uuidEntropy),
     CatalogInferenceSourceDescriptor{"catalog-image-over-limit", "asset-over-limit"}});
  requireCode(
    [&] {
      static_cast<void>(validateAndHashCreateInferenceExecutionRequest(maximumItems, caps));
    },
    InferenceExecutionErrorCode::requestTooLarge);
}

void testStateTransitions() {
  require(canTransitionInferenceExecutionJob(InferenceExecutionJobStatus::awaitingUpload,
                                             InferenceExecutionJobStatus::queued),
          "awaitingUpload to queued should be allowed");
  require(canTransitionInferenceExecutionJob(InferenceExecutionJobStatus::queued,
                                             InferenceExecutionJobStatus::running),
          "queued to running should be allowed");
  require(canTransitionInferenceExecutionJob(InferenceExecutionJobStatus::running,
                                             InferenceExecutionJobStatus::succeeded),
          "running to succeeded should be allowed");
  require(!canTransitionInferenceExecutionJob(InferenceExecutionJobStatus::succeeded,
                                              InferenceExecutionJobStatus::running),
          "terminal status must not regress");
  require(!canTransitionInferenceExecutionJob(InferenceExecutionJobStatus::awaitingUpload,
                                              InferenceExecutionJobStatus::succeeded),
          "state machine allowed skipped execution");
}

void testResultValidation() {
  InferenceExecutionItemResult result;
  result.clientImageId = std::string(kSecondImageId);
  result.status = InferenceExecutionItemStatus::succeeded;
  result.tags.push_back({0, "tag", 0, 0.75F});
  result.displayTags = result.tags;
  validateInferenceExecutionItemResult(result, 2);

  result.tags.front().confidence = std::numeric_limits<float>::quiet_NaN();
  requireCode([&] { validateInferenceExecutionItemResult(result, 2); },
              InferenceExecutionErrorCode::invalidRequest);

  result.tags.front().confidence = 0.5F;
  result.tags.front().tagIndex = 2;
  requireCode([&] { validateInferenceExecutionItemResult(result, 2); },
              InferenceExecutionErrorCode::invalidRequest);

  result.tags.clear();
  result.displayTags.clear();
  result.status = InferenceExecutionItemStatus::running;
  result.error.reset();
  validateInferenceExecutionItemResult(result, 2);

  result.status = InferenceExecutionItemStatus::failed;
  result.error = InferenceExecutionError{InferenceExecutionErrorCode::inferenceFailed, true};
  validateInferenceExecutionItemResult(result, 2);

  result.status = InferenceExecutionItemStatus::cancelled;
  requireCode([&] { validateInferenceExecutionItemResult(result, 2); },
              InferenceExecutionErrorCode::invalidRequest);
}

class FakeInputSource final : public InferenceExecutionInputSource {
 public:
  void validate(const InferenceExecutionInputDescriptor& input) const override {
    require(std::holds_alternative<CatalogInferenceSourceDescriptor>(input),
            "service passed an unexpected input descriptor to the source");
    ++validationCount;
  }

  std::filesystem::path resolve(const InferenceExecutionInputDescriptor&) const override {
    return "/not-used-by-control-service";
  }

  mutable std::size_t validationCount = 0;
};

class FakeExecutionRepository final : public InferenceExecutionRepository {
 public:
  StoredInferenceExecution create(std::string executionId,
                                  const CreateInferenceExecutionRequest& requestValue,
                                  std::string requestHash,
                                  std::size_t maximumActiveJobsPerOwner,
                                  std::int64_t createdAt,
                                  std::int64_t expiresAt) override {
    StoredInferenceExecution value;
    value.ownerId = requestValue.ownerId;
    value.requestHash = std::move(requestHash);
    value.items = requestValue.items;
    value.job.jobId = std::move(executionId);
    value.job.requestId = requestValue.requestId;
    value.job.model = requestValue.model;
    value.job.totalItems = requestValue.items.size();
    value.job.createdAt = createdAt;
    value.job.updatedAt = createdAt;
    value.job.expiresAt = expiresAt;
    lastMaximumActiveJobsPerOwner = maximumActiveJobsPerOwner;
    stored = value;
    return value;
  }

  std::optional<StoredInferenceExecution> find(std::string_view ownerId,
                                               std::string_view executionId) const override {
    if (!stored || stored->ownerId != ownerId || stored->job.jobId != executionId) {
      return std::nullopt;
    }
    return stored;
  }

  InferenceExecutionJob commit(std::string_view ownerId, std::string_view executionId,
                               std::int64_t committedAt) override {
    require(find(ownerId, executionId).has_value(), "service committed the wrong execution");
    stored->job.status = InferenceExecutionJobStatus::queued;
    stored->job.updatedAt = committedAt;
    return stored->job;
  }

  InferenceExecutionJob cancel(std::string_view ownerId, std::string_view executionId,
                               std::int64_t cancelledAt) override {
    require(find(ownerId, executionId).has_value(), "service cancelled the wrong execution");
    stored->job.status = InferenceExecutionJobStatus::cancelled;
    stored->job.updatedAt = cancelledAt;
    stored->job.completedAt = cancelledAt;
    return stored->job;
  }

  StoredInferenceExecutionResultPage results(std::string_view ownerId, std::string_view executionId,
                                             std::optional<std::size_t> afterOrdinal,
                                             std::size_t) const override {
    require(find(ownerId, executionId).has_value(), "service queried the wrong execution");
    lastAfterOrdinal = afterOrdinal;
    StoredInferenceExecutionResultPage page;
    page.items.push_back(
      {stored->items.front().clientImageId, InferenceExecutionItemStatus::ready});
    if (!afterOrdinal)
      page.nextOrdinal = 0;
    return page;
  }

  std::optional<StoredInferenceExecution> stored;
  std::size_t lastMaximumActiveJobsPerOwner = 0;
  mutable std::optional<std::size_t> lastAfterOrdinal;
};

void testExecutionServiceBoundary() {
  FakeInputSource source;
  FakeExecutionRepository repository;
  InferenceExecutionService service("catalog-loopback", capabilities(), repository, source);

  const auto created = service.create(request(), 1'000);
  require(created.status == InferenceExecutionJobStatus::awaitingUpload &&
            created.totalItems == 1 && created.expiresAt == 86'401'000,
          "transport-neutral service create result is incorrect");
  require(repository.lastMaximumActiveJobsPerOwner == 2,
          "service did not pass the advertised active job limit to its repository");
  require(source.validationCount == 1, "service did not validate create inputs");
  require(service.status(created.jobId).jobId == created.jobId,
          "service status did not use the repository boundary");

  const auto committed = service.commit(created.jobId, 1'100);
  require(committed.status == InferenceExecutionJobStatus::queued && committed.updatedAt == 1'100 &&
            source.validationCount == 2,
          "service commit did not revalidate inputs");

  const auto firstPage = service.results(created.jobId, 1, std::nullopt, 1'200);
  require(
    firstPage.items.size() == 1 && firstPage.nextCursor.has_value() && !repository.lastAfterOrdinal,
    "service did not create the first result cursor");
  const auto secondPage = service.results(created.jobId, 1, *firstPage.nextCursor, 1'300);
  require(secondPage.items.size() == 1 && repository.lastAfterOrdinal == 0,
          "service did not bind and decode the result cursor");

  auto wrongOwner = request();
  wrongOwner.ownerId = "another-owner";
  requireCode([&] { static_cast<void>(service.create(wrongOwner, 1'400)); },
              InferenceExecutionErrorCode::invalidRequest);
  requireCode([&] { static_cast<void>(service.status(std::string(kSecondImageId))); },
              InferenceExecutionErrorCode::jobNotFound);
}

}  // namespace

int main() {
  try {
    testCapabilities();
    testCreateValidationAndHash();
    testStateTransitions();
    testResultValidation();
    testExecutionServiceBoundary();
    std::cout << "inference_execution_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "inference_execution_test failed: " << error.what() << '\n';
    return 1;
  }
}
