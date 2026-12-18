#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "tagger/catalog/catalog_database.hpp"

namespace tagger::service {

// Extract embedded AIGC generation parameters (A1111/Forge, ComfyUI, NovelAI)
// directly from PNG tEXt/zTXt/iTXt chunks, JPEG EXIF UserComment/COM segments,
// or WebP EXIF/XMP chunks without decoding image pixels.
// Returns std::nullopt when no recognized AIGC metadata is present.
[[nodiscard]] std::optional<catalog::ImageGenerationMetadata>
extractAigcMetadataFromFile(const std::filesystem::path& filePath,
                            std::string_view imageUuid,
                            std::int64_t updatedAt);

// Parse raw A1111 / Forge / reForge "parameters" text block.
[[nodiscard]] std::optional<catalog::ImageGenerationMetadata>
parseA1111Parameters(std::string_view parametersText,
                     std::string_view imageUuid,
                     std::int64_t updatedAt);

// Parse raw ComfyUI prompt JSON graph.
[[nodiscard]] std::optional<catalog::ImageGenerationMetadata>
parseComfyUiPromptJson(std::string_view promptJson,
                       std::string_view imageUuid,
                       std::int64_t updatedAt);

// Parse NovelAI Comment JSON + optional Description/Source PNG fields.
[[nodiscard]] std::optional<catalog::ImageGenerationMetadata>
parseNovelAiMetadata(std::string_view commentJson,
                     std::string_view description,
                     std::string_view source,
                     std::string_view imageUuid,
                     std::int64_t updatedAt);

}  // namespace tagger::service
