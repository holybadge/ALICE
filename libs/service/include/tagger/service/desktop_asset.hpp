#pragma once

#include <string>

#include "tagger/catalog/catalog_database.hpp"

namespace tagger::service {

[[nodiscard]] bool desktopAssetMatchesCurrentFile(const catalog::DesktopImageAssetReference& asset);

// Stable identity for a catalog snapshot. It intentionally includes the
// private normalized path, but callers must expose only the returned digest.
[[nodiscard]] std::string desktopAssetSourceIdentity(
  const catalog::DesktopImageAssetReference& asset);

}  // namespace tagger::service
