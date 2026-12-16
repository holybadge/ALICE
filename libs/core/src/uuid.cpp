#include "tagger/core/uuid.hpp"

#include <chrono>
#include <random>
#include <stdexcept>

namespace tagger::core {
namespace {

int hexValue(char value) noexcept {
  if (value >= '0' && value <= '9') return value - '0';
  if (value >= 'a' && value <= 'f') return value - 'a' + 10;
  return -1;
}

char hexDigit(std::uint8_t value) noexcept {
  return "0123456789abcdef"[value & 0x0fU];
}

}  // namespace

bool isCanonicalUuid(std::string_view value) noexcept {
  if (value.size() != 36 || value[8] != '-' || value[13] != '-' ||
      value[18] != '-' || value[23] != '-') {
    return false;
  }
  for (std::size_t index = 0; index < value.size(); ++index) {
    if (index == 8 || index == 13 || index == 18 || index == 23) continue;
    if (hexValue(value[index]) < 0) return false;
  }
  return true;
}

bool isUuidV7(std::string_view value) noexcept {
  return isCanonicalUuid(value) && value[14] == '7' &&
         (value[19] == '8' || value[19] == '9' || value[19] == 'a' ||
          value[19] == 'b');
}

void requireCanonicalUuid(std::string_view value, std::string_view role) {
  if (!isCanonicalUuid(value)) {
    throw std::invalid_argument(std::string(role) +
                                " must be a canonical lowercase UUID");
  }
}

void requireUuidV7(std::string_view value, std::string_view role) {
  if (!isUuidV7(value)) {
    throw std::invalid_argument(std::string(role) +
                                " must be a canonical lowercase UUIDv7");
  }
}

UuidBytes parseUuid(std::string_view value) {
  requireCanonicalUuid(value, "UUID");
  UuidBytes result{};
  std::size_t source = 0;
  for (std::size_t destination = 0; destination < result.size(); ++destination) {
    while (value[source] == '-') ++source;
    result[destination] = static_cast<std::uint8_t>(
        (hexValue(value[source]) << 4) | hexValue(value[source + 1]));
    source += 2;
  }
  return result;
}

std::string formatUuid(const UuidBytes& bytes) {
  std::string result(36, '-');
  std::size_t destination = 0;
  for (std::size_t source = 0; source < bytes.size(); ++source) {
    if (destination == 8 || destination == 13 || destination == 18 ||
        destination == 23) {
      ++destination;
    }
    result[destination++] = hexDigit(bytes[source] >> 4);
    result[destination++] = hexDigit(bytes[source]);
  }
  return result;
}

std::string uuidV7FromParts(std::uint64_t unixMilliseconds,
                            std::span<const std::uint8_t, 10> randomBytes) {
  constexpr std::uint64_t kMaximumTimestamp = (std::uint64_t{1} << 48) - 1;
  if (unixMilliseconds > kMaximumTimestamp) {
    throw std::invalid_argument("UUIDv7 timestamp exceeds 48-bit range");
  }
  UuidBytes bytes{};
  for (int index = 5; index >= 0; --index) {
    bytes[static_cast<std::size_t>(index)] =
        static_cast<std::uint8_t>(unixMilliseconds & 0xffU);
    unixMilliseconds >>= 8;
  }
  for (std::size_t index = 0; index < randomBytes.size(); ++index) {
    bytes[index + 6] = randomBytes[index];
  }
  bytes[6] = static_cast<std::uint8_t>((bytes[6] & 0x0fU) | 0x70U);
  bytes[8] = static_cast<std::uint8_t>((bytes[8] & 0x3fU) | 0x80U);
  return formatUuid(bytes);
}

std::string generateUuidV7() {
  const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::system_clock::now().time_since_epoch());
  if (now.count() < 0) {
    throw std::runtime_error("system clock predates Unix epoch");
  }
  std::array<std::uint8_t, 10> randomBytes{};
  std::random_device random;
  for (std::uint8_t& value : randomBytes) {
    value = static_cast<std::uint8_t>(random());
  }
  return uuidV7FromParts(static_cast<std::uint64_t>(now.count()), randomBytes);
}

}  // namespace tagger::core
