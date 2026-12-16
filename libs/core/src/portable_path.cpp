#include "tagger/core/portable_path.hpp"

#include <chrono>
#include <cstdint>
#include <stdexcept>

namespace tagger::core {
namespace {

void requireValidUtf8(std::string_view value) {
  for (std::size_t index = 0; index < value.size();) {
    const auto first = static_cast<unsigned char>(value[index]);
    std::size_t continuationCount = 0;
    std::uint32_t codePoint = 0;
    if (first <= 0x7f) {
      if (first == 0) throw std::invalid_argument("path contains a null byte");
      ++index;
      continue;
    }
    if (first >= 0xc2 && first <= 0xdf) {
      continuationCount = 1;
      codePoint = first & 0x1f;
    } else if (first >= 0xe0 && first <= 0xef) {
      continuationCount = 2;
      codePoint = first & 0x0f;
    } else if (first >= 0xf0 && first <= 0xf4) {
      continuationCount = 3;
      codePoint = first & 0x07;
    } else {
      throw std::invalid_argument("path is not valid UTF-8");
    }
    if (index + continuationCount >= value.size()) {
      throw std::invalid_argument("path is not valid UTF-8");
    }
    for (std::size_t offset = 1; offset <= continuationCount; ++offset) {
      const auto continuation =
          static_cast<unsigned char>(value[index + offset]);
      if ((continuation & 0xc0) != 0x80) {
        throw std::invalid_argument("path is not valid UTF-8");
      }
      codePoint = (codePoint << 6) | (continuation & 0x3f);
    }
    if ((continuationCount == 2 && codePoint < 0x800) ||
        (continuationCount == 3 && codePoint < 0x10000) ||
        (codePoint >= 0xd800 && codePoint <= 0xdfff) ||
        codePoint > 0x10ffff) {
      throw std::invalid_argument("path is not valid UTF-8");
    }
    index += continuationCount + 1;
  }
}

std::string bytesFromUtf8String(const std::u8string& value) {
  return {reinterpret_cast<const char*>(value.data()), value.size()};
}

std::u8string utf8StringFromBytes(std::string_view value) {
  return {reinterpret_cast<const char8_t*>(value.data()), value.size()};
}

std::filesystem::path ioPath(const std::filesystem::path& path,
                             bool recursive) {
#ifdef _WIN32
  if (!path.is_absolute()) return path;
  auto preferred = path;
  preferred.make_preferred();
  const auto& native = preferred.native();
  // Preserve explicit device/extended paths. The 248-character directory limit
  // is lower than MAX_PATH; use one threshold for files and directories.
  if (native.starts_with(L"\\\\?\\") || native.starts_with(L"\\\\.\\")) {
    return preferred;
  }
  if (!recursive && native.size() < 248) return path;
  // Win32 ordinarily resolves . and .. before opening a path. Extended paths
  // disable that parsing, so normalize before adding the I/O-only prefix.
  preferred = preferred.lexically_normal();
  if (preferred.native().starts_with(L"\\\\")) {
    return std::filesystem::path(L"\\\\?\\UNC\\" + preferred.native().substr(2));
  }
  return std::filesystem::path(L"\\\\?\\" + preferred.native());
#else
  static_cast<void>(recursive);
  return path;
#endif
}

}  // namespace

std::string pathToPortableUtf8(const std::filesystem::path& path) {
  std::string result = bytesFromUtf8String(path.generic_u8string());
#ifdef _WIN32
  // Filesystem iterators and weakly_canonical can return the extended I/O
  // spelling. Only unwrap DOS drives and UNC, never device or volume names.
  if (result.starts_with("//?/")) {
    const std::string_view tail = std::string_view(result).substr(4);
    if (tail.size() >= 3 && tail.substr(1, 2) == ":/" &&
        ((tail[0] >= 'A' && tail[0] <= 'Z') || (tail[0] >= 'a' && tail[0] <= 'z'))) {
      result.erase(0, 4);
    } else if (asciiFoldForLookup(tail.substr(0, 4)) == "unc/") {
      result.replace(0, 8, "//");
    }
  }
#endif
  requireValidUtf8(result);
  return result;
}

std::string pathToNativeUtf8(const std::filesystem::path& path) {
  auto result = bytesFromUtf8String(path.u8string());
  requireValidUtf8(result);
  return result;
}

std::filesystem::path pathFromPortableUtf8(std::string_view path) {
  requireValidUtf8(path);
  return std::filesystem::path(utf8StringFromBytes(path));
}

std::filesystem::path pathForFilesystem(const std::filesystem::path& path) {
  return ioPath(path, false);
}

std::filesystem::path pathForDirectoryTraversal(const std::filesystem::path& path) {
  return ioPath(path, true);
}

std::int64_t fileTimeToUnixMilliseconds(
    std::filesystem::file_time_type value) {
#if defined(_WIN32)
  const auto systemTime = std::chrono::utc_clock::to_sys(
      std::filesystem::file_time_type::clock::to_utc(value));
#else
  const auto systemTime =
      std::filesystem::file_time_type::clock::to_sys(value);
#endif
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             systemTime.time_since_epoch())
      .count();
}

std::string asciiFoldForLookup(std::string_view value) {
  std::string result(value);
  for (char& character : result) {
    if (character >= 'A' && character <= 'Z') {
      character = static_cast<char>(character + ('a' - 'A'));
    }
  }
  return result;
}

}  // namespace tagger::core
