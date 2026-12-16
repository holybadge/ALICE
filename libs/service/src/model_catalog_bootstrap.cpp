#include "tagger/service/model_catalog_bootstrap.hpp"

#include <openssl/sha.h>

#include <array>
#include <cstddef>
#include <cstdint>

#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "tagger/catalog/catalog_database.hpp"
#include "tagger/core/uuid.hpp"
#include "tagger/inference/model_registry.hpp"

namespace tagger::service {
namespace {

// This fixed, legal 48-bit UUIDv7 timestamp is namespace identity, not business
// time. Actual creation time is persisted separately from the caller's createdAt.
constexpr std::uint64_t kIdentityTimestamp = 0x019000000000ULL;

class IdentityInput {
 public:
  explicit IdentityInput(std::string_view namespaceName) {
    bytes_.insert(bytes_.end(), namespaceName.begin(), namespaceName.end());
    bytes_.push_back('\0');
  }

  void append(std::string_view value) {
    appendInteger(value.size());
    bytes_.insert(bytes_.end(), value.begin(), value.end());
  }

  void append(std::uint64_t value) { appendInteger(value); }

  [[nodiscard]] const std::vector<unsigned char>& bytes() const noexcept {
    return bytes_;
  }

 private:
  void appendInteger(std::uint64_t value) {
    for (int shift = 56; shift >= 0; shift -= 8) {
      bytes_.push_back(static_cast<unsigned char>((value >> shift) & 0xffU));
    }
  }

  std::vector<unsigned char> bytes_;
};

std::string identityUuid(const IdentityInput& input) {
  std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
  const auto& bytes = input.bytes();
  if (SHA256(bytes.data(), bytes.size(), digest.data()) == nullptr) {
    throw std::runtime_error("SHA-256 failed while deriving catalog identity");
  }
  std::array<std::uint8_t, 10> randomBytes{};
  for (std::size_t index = 0; index < randomBytes.size(); ++index) {
    randomBytes[index] = digest[index];
  }
  return core::uuidV7FromParts(kIdentityTimestamp, randomBytes);
}

std::string vocabularyUuid(const inference::ModelManifest& manifest) {
  IdentityInput input("tagger.service.model-catalog.vocabulary.v1");
  input.append(manifest.vocabularyId);
  input.append(manifest.vocabularyRevision);
  return identityUuid(input);
}

std::string modelUuid(const inference::ModelManifest& manifest) {
  IdentityInput input("tagger.service.model-catalog.model.v1");
  input.append(manifest.modelId);
  input.append(manifest.semanticModelRevision);
  input.append(manifest.artifactRevision);
  return identityUuid(input);
}

std::string tagUuid(const inference::ModelManifest& manifest,
                    const inference::TagMetadata& tag, std::size_t index) {
  IdentityInput input("tagger.service.model-catalog.tag.v1");
  input.append(manifest.vocabularyId);
  input.append(manifest.vocabularyRevision);
  input.append(index);
  input.append(static_cast<std::uint64_t>(tag.externalTagId));
  return identityUuid(input);
}

catalog::ModelImportIdentity importIdentity(
    const inference::ManifestModelPackage& package, std::int64_t createdAt) {
  const auto& manifest = package.manifest;
  catalog::ModelImportIdentity identity;
  identity.vocabularyUuid = vocabularyUuid(manifest);
  identity.modelUuid = modelUuid(manifest);
  identity.tagUuids.reserve(package.modelPackage.vocabulary.size());
  std::size_t index = 0;
  for (const inference::TagMetadata& tag :
       package.modelPackage.vocabulary.tags()) {
    identity.tagUuids.push_back(tagUuid(manifest, tag, index));
    ++index;
  }
  // Manifest schema v1 does not declare artifact precision; guessing from paths,
  // tensor type, or artifact names would make persisted metadata unreliable.
  identity.artifactPrecision = "unspecified";
  identity.createdAt = createdAt;
  return identity;
}

}  // namespace

ModelCatalogIdentity modelCatalogIdentity(
    const inference::ManifestModelPackage& package) {
  const auto identity = importIdentity(package, 0);
  return {identity.modelUuid, identity.tagUuids};
}

ModelCatalogBootstrapSummary bootstrapModelCatalog(
    catalog::CatalogDatabase& database,
    std::span<const inference::ManifestModelPackage> packages,
    std::int64_t createdAt) {
  ModelCatalogBootstrapSummary summary;
  summary.packages = packages.size();
  for (const inference::ManifestModelPackage& package : packages) {
    const catalog::ImportedModel imported =
        database.importModelPackage(package, importIdentity(package, createdAt));
    summary.tagCount += imported.tagCount;
    if (imported.reused) {
      ++summary.reused;
    } else {
      ++summary.imported;
    }
  }
  return summary;
}

ModelCatalogBootstrapSummary bootstrapModelCatalog(
    catalog::CatalogDatabase& database,
    const inference::ModelRegistry& registry,
    std::int64_t createdAt) {
  return bootstrapModelCatalog(database, registry.packages(), createdAt);
}

}  // namespace tagger::service
