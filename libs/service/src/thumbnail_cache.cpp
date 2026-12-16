#include "tagger/service/thumbnail_cache.hpp"

#include <stdexcept>

namespace tagger::service {

std::string_view thumbnailProfileName(ThumbnailProfile profile) {
  switch (profile) {
    case ThumbnailProfile::economy: return "economy";
    case ThumbnailProfile::balanced: return "balanced";
    case ThumbnailProfile::quality: return "quality";
  }
  throw std::logic_error("invalid thumbnail profile");
}

ThumbnailProfile thumbnailProfileFromName(std::string_view name) {
  if (name == "economy") return ThumbnailProfile::economy;
  if (name == "balanced") return ThumbnailProfile::balanced;
  if (name == "quality") return ThumbnailProfile::quality;
  throw std::invalid_argument("thumbnail profile is invalid");
}

ThumbnailProfileSpec thumbnailProfileSpec(ThumbnailProfile profile) {
  switch (profile) {
    case ThumbnailProfile::economy: return {384, 50};
    case ThumbnailProfile::balanced:
      return {640, 58};
    case ThumbnailProfile::quality: return {768, 70};
  }
  throw std::logic_error("invalid thumbnail profile");
}

std::string base64Encode(std::span<const std::uint8_t> bytes) {
  constexpr std::string_view alphabet =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string result;
  result.reserve(((bytes.size() + 2) / 3) * 4);
  for (std::size_t index = 0; index < bytes.size(); index += 3) {
    const std::uint32_t a = bytes[index];
    const std::uint32_t b = index + 1 < bytes.size() ? bytes[index + 1] : 0;
    const std::uint32_t c = index + 2 < bytes.size() ? bytes[index + 2] : 0;
    const std::uint32_t value = (a << 16) | (b << 8) | c;
    result.push_back(alphabet[(value >> 18) & 63]);
    result.push_back(alphabet[(value >> 12) & 63]);
    result.push_back(index + 1 < bytes.size() ? alphabet[(value >> 6) & 63]
                                               : '=');
    result.push_back(index + 2 < bytes.size() ? alphabet[value & 63] : '=');
  }
  return result;
}

}  // namespace tagger::service
