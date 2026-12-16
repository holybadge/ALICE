#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace tagger::service {

// Reports the source encoding from the image container. This intentionally
// differs from the decoder's in-memory RGB/RGBA output format.
[[nodiscard]] std::optional<std::string> sourcePixelFormat(
    const std::filesystem::path& path) noexcept;

}  // namespace tagger::service
