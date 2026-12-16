#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "tagger/inference/inference_runtime.hpp"

namespace tagger::catalog {
class CatalogDatabase;
}

namespace tagger::inference {
class ModelRegistry;
}

namespace tagger::service {

struct ModelCatalogBootstrapSummary {
  std::size_t packages = 0;
  std::size_t imported = 0;
  std::size_t reused = 0;
  std::size_t tagCount = 0;
};

struct ModelCatalogIdentity {
  std::string modelUuid;
  std::vector<std::string> tagUuids;
};

[[nodiscard]] ModelCatalogIdentity modelCatalogIdentity(
    const inference::ManifestModelPackage& package);

[[nodiscard]] ModelCatalogBootstrapSummary bootstrapModelCatalog(
    catalog::CatalogDatabase& database,
    std::span<const inference::ManifestModelPackage> packages,
    std::int64_t createdAt);

[[nodiscard]] ModelCatalogBootstrapSummary bootstrapModelCatalog(
    catalog::CatalogDatabase& database,
    const inference::ModelRegistry& registry,
    std::int64_t createdAt);

}  // namespace tagger::service
