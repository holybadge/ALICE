#include "tagger/service/desktop_asset.hpp"

#include <openssl/sha.h>

#include "tagger/core/portable_path.hpp"

#include <array>
#include <chrono>
#include <filesystem>
#include <stdexcept>
#include <string_view>
#include <system_error>

namespace tagger::service {

namespace {

std::string sha256(std::string_view value) {
  std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
  if (SHA256(reinterpret_cast<const unsigned char*>(value.data()), value.size(), digest.data()) ==
      nullptr) {
    throw std::runtime_error("SHA-256 failed while hashing catalog source identity");
  }
  constexpr char digits[] = "0123456789abcdef";
  std::string result = "sha256:";
  result.reserve(7 + digest.size() * 2);
  for (const auto byte : digest) {
    result.push_back(digits[byte >> 4]);
    result.push_back(digits[byte & 0x0f]);
  }
  return result;
}

}  // namespace

bool desktopAssetMatchesCurrentFile(const catalog::DesktopImageAssetReference& asset) {
  if (!asset.normalizedPath.is_absolute())
    return false;
  std::error_code error;
  const auto ioPath = core::pathForFilesystem(asset.normalizedPath);
  const auto status = std::filesystem::symlink_status(ioPath, error);
  if (error || !std::filesystem::is_regular_file(status) || std::filesystem::is_symlink(status)) {
    return false;
  }
  if (asset.fileSize) {
    const auto size = std::filesystem::file_size(ioPath, error);
    if (error || size != *asset.fileSize)
      return false;
  }
  if (asset.modifiedAt) {
    const auto modified = std::filesystem::last_write_time(ioPath, error);
    if (error)
      return false;
    const auto milliseconds = core::fileTimeToUnixMilliseconds(modified);
    if (milliseconds != *asset.modifiedAt)
      return false;
  }
  return true;
}

std::string desktopAssetSourceIdentity(const catalog::DesktopImageAssetReference& asset) {
  std::string canonical;
  const auto append = [&](std::string_view value) {
    canonical.append(std::to_string(value.size()));
    canonical.push_back(':');
    canonical.append(value);
    canonical.push_back(';');
  };
  append(asset.imageUuid);
  append(asset.assetUuid);
  append(core::pathToPortableUtf8(asset.normalizedPath));
  append(asset.fileSize ? std::to_string(*asset.fileSize) : "unknown");
  append(asset.modifiedAt ? std::to_string(*asset.modifiedAt) : "unknown");
  return sha256(canonical);
}

}  // namespace tagger::service
