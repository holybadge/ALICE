#pragma once

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "tagger/catalog/catalog_database.hpp"
#include "tagger/inference/image_decoder.hpp"

namespace tagger::service {

struct DesktopImageImport {
  catalog::DesktopImageImportResult persisted;
  std::string displayName;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
};

struct PreparedDesktopImage {
  catalog::NewImageAsset asset;
  std::string displayName;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::filesystem::path sourcePath;
  std::filesystem::file_time_type sourceModifiedTime;
  std::optional<catalog::ImageGenerationMetadata> generationMetadata;
};

// Filesystem checks and one catalog read run on the connection-owning thread.
// Empty entries must take the normal decoder path (including its error mapping).
[[nodiscard]] std::vector<std::optional<PreparedDesktopImage>>
findReusableDesktopImages(
    catalog::CatalogDatabase& database,
    const std::vector<std::filesystem::path>& paths,
    std::int64_t importedAt);

// Prepare a bounded batch while continuously replacing completed work. Results
// remain in source order; at most four decode/analysis tasks are in flight.
// Reused entries are returned without starting a worker. When supplied,
// failureCodes is filled by source index using the same codes as file import.
[[nodiscard]] std::vector<std::optional<PreparedDesktopImage>>
prepareDesktopImages(
    const inference::ImageDecoder& imageDecoder,
    const std::vector<std::filesystem::path>& paths,
    std::vector<std::optional<PreparedDesktopImage>> reusable,
    std::int64_t importedAt,
    std::vector<std::string>* failureCodes = nullptr,
    std::function<bool()> shouldContinue = {});

[[nodiscard]] PreparedDesktopImage prepareDesktopImage(
    const inference::ImageDecoder& imageDecoder,
    const std::filesystem::path& path,
    std::int64_t importedAt);

[[nodiscard]] DesktopImageImport persistPreparedDesktopImage(
    catalog::CatalogDatabase& database,
    const inference::ImageDecoder& imageDecoder,
    PreparedDesktopImage image,
    std::optional<std::string_view> collectionId);

[[nodiscard]] std::vector<std::optional<DesktopImageImport>>
persistPreparedDesktopImages(
    catalog::CatalogDatabase& database,
    const inference::ImageDecoder& imageDecoder,
    std::vector<std::optional<PreparedDesktopImage>> images,
    std::optional<std::string_view> collectionId,
    std::vector<std::string>* failureCodes = nullptr);

[[nodiscard]] DesktopImageImport importDesktopImage(
    catalog::CatalogDatabase& database,
    const inference::ImageDecoder& imageDecoder,
    const std::filesystem::path& path,
    std::optional<std::string_view> collectionId,
    std::int64_t importedAt);

}  // namespace tagger::service
