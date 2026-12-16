#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace tagger::core {

using UuidBytes = std::array<std::uint8_t, 16>;

[[nodiscard]] bool isCanonicalUuid(std::string_view value) noexcept;
[[nodiscard]] bool isUuidV7(std::string_view value) noexcept;
void requireCanonicalUuid(std::string_view value, std::string_view role);
void requireUuidV7(std::string_view value, std::string_view role);

[[nodiscard]] UuidBytes parseUuid(std::string_view value);
[[nodiscard]] std::string formatUuid(const UuidBytes& bytes);

// Constructs an RFC 9562 UUIDv7 from an explicit 48-bit Unix millisecond
// timestamp and ten random bytes. Useful for deterministic tests/import tools.
[[nodiscard]] std::string uuidV7FromParts(
    std::uint64_t unixMilliseconds,
    std::span<const std::uint8_t, 10> randomBytes);

// Uses the system clock and operating-system entropy. UUID ordering is not used
// as a business timestamp or as a replacement for persisted time fields.
[[nodiscard]] std::string generateUuidV7();

}  // namespace tagger::core
