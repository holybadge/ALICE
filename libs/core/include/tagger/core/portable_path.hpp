#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace tagger::core {

// Converts a native path to validated UTF-8 with portable '/' separators.
[[nodiscard]] std::string pathToPortableUtf8(
    const std::filesystem::path& path);

// For UTF-8 filesystem APIs only. Retains native separators and device prefixes.
[[nodiscard]] std::string pathToNativeUtf8(const std::filesystem::path& path);

// Reconstructs a native path from validated portable UTF-8.
[[nodiscard]] std::filesystem::path pathFromPortableUtf8(
    std::string_view path);

// Adds the Windows extended-length prefix for OS I/O on long absolute paths.
// Keep the original logical path for catalog identity, display and serialization.
// Does not change relative paths, short paths or non-Windows paths.
[[nodiscard]] std::filesystem::path pathForFilesystem(
    const std::filesystem::path& path);

// Directory traversal may encounter long descendants under a short root.
// Prepares that root for recursive I/O without changing its logical identity.
[[nodiscard]] std::filesystem::path pathForDirectoryTraversal(
    const std::filesystem::path& path);

// Converts the platform file clock to Unix milliseconds without assuming that
// file_clock and system_clock share an epoch.
[[nodiscard]] std::int64_t fileTimeToUnixMilliseconds(
    std::filesystem::file_time_type value);

// Filename lookup normalization deliberately folds ASCII only. Non-ASCII UTF-8
// bytes remain unchanged until the product adopts a versioned Unicode policy.
[[nodiscard]] std::string asciiFoldForLookup(std::string_view value);

}  // namespace tagger::core
