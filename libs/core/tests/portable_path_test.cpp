#include "tagger/core/portable_path.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

void require(bool condition, std::string_view message) {
  if (!condition) throw std::runtime_error(std::string(message));
}

template <typename Function>
void requireThrows(Function&& function) {
  try {
    function();
  } catch (const std::invalid_argument&) {
    return;
  }
  throw std::runtime_error("expected invalid UTF-8 to be rejected");
}

}  // namespace

int main() {
  try {
    using tagger::core::asciiFoldForLookup;
    using tagger::core::fileTimeToUnixMilliseconds;
    using tagger::core::pathFromPortableUtf8;
    using tagger::core::pathForFilesystem;
    using tagger::core::pathToPortableUtf8;
    const std::string portable =
        "/tmp/ALICE/\xe5\x9b\xbe\xe5\xba\x93/caf\xc3\xa9/\xf0\x9f\x93\x81/image.PNG";
    const std::filesystem::path path = pathFromPortableUtf8(portable);
    require(pathToPortableUtf8(path) == portable,
            "non-ASCII portable path did not round-trip");
    require(pathToPortableUtf8(path.filename()) == "image.PNG",
            "portable filename conversion is incorrect");
    require(asciiFoldForLookup("Photo-\xc3\x89-\xe5\x9b\xbe\xe7\x89\x87.PNG") ==
                "photo-\xc3\x89-\xe5\x9b\xbe\xe7\x89\x87.png",
            "ASCII filename fold modified non-ASCII UTF-8");
    const auto systemNow = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::system_clock::now().time_since_epoch())
                               .count();
    const auto convertedFileNow = fileTimeToUnixMilliseconds(
        std::filesystem::file_time_type::clock::now());
    require(convertedFileNow >= systemNow - 1000 &&
                convertedFileNow <= systemNow + 1000,
            "platform file clock did not map to Unix milliseconds");
    requireThrows([] {
      static_cast<void>(pathFromPortableUtf8(std::string("bad\xc0\xaf", 5)));
    });
    requireThrows([] {
      static_cast<void>(pathFromPortableUtf8(std::string("bad\0path", 8)));
    });
    require(pathForFilesystem(pathFromPortableUtf8("relative/image.png")) ==
                pathFromPortableUtf8("relative/image.png"),
            "I/O path conversion changed a relative path");
#ifdef _WIN32
    namespace fs = std::filesystem;
    require(pathForFilesystem(L"C:\\short\\image.png") == fs::path(L"C:\\short\\image.png"),
            "I/O path conversion changed a short path");
    const fs::path longUnc(L"\\\\server\\share\\" + std::wstring(250, L'x'));
    require(pathForFilesystem(longUnc).native().starts_with(L"\\\\?\\UNC\\server\\share\\"),
            "long UNC path did not retain its server and share");
    require(tagger::core::pathToNativeUtf8(pathForFilesystem(longUnc)) ==
                R"(\\?\UNC\server\share\)" + std::string(250, 'x'),
            "native UTF-8 path lost the extended UNC prefix or separators");
    require(pathToPortableUtf8(pathForFilesystem(longUnc)) == pathToPortableUtf8(longUnc),
            "extended UNC path lost its logical server and share");
    require(pathToPortableUtf8(LR"(\\?\C:\images\photo.png)") == "C:/images/photo.png",
            "extended drive prefix escaped into logical path");
    require(pathToPortableUtf8(LR"(\\?\Volume{test}\file)") == "//?/Volume{test}/file",
            "volume device path was incorrectly unwrapped");
    // A runner's TEMP may use an 8.3 alias; compare canonical spellings.
    const auto root = fs::canonical(fs::temp_directory_path()) /
        ("ALICE-long-path-unit-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    // Recursive cleanup starts at a short root but visits long descendants.
    const fs::path cleanupRoot = tagger::core::pathForDirectoryTraversal(root);
    fs::path directory = root;
    while (directory.native().size() < 320) directory /= std::wstring(25, L'x');
    try {
      fs::create_directories(pathForFilesystem(directory));
      const auto logical = directory / pathFromPortableUtf8("\xe5\x9b\xbe\xe5\xba\x93.png");
      const auto io = pathForFilesystem(logical);
      require(io.native().starts_with(L"\\\\?\\"), "long I/O path has no extended prefix");
      require(pathForFilesystem(io) == io, "I/O path conversion is not idempotent");
      { std::ofstream stream(io, std::ios::binary); stream << "long-path-fixture"; }
      std::ifstream stream(io, std::ios::binary);
      std::string data;
      stream >> data;
      stream.close();
      require(data == "long-path-fixture", "long-path fixture did not round-trip");
      const auto canonical = fs::weakly_canonical(io);
      require(pathToPortableUtf8(canonical) == pathToPortableUtf8(logical),
              "OS-only prefix escaped into the stable logical path");
      require(fs::file_size(pathForFilesystem(canonical)) == data.size(),
              "long path lost access after canonicalization");
      bool found = false;
      for (const auto& entry : fs::recursive_directory_iterator(cleanupRoot)) {
        if (entry.is_regular_file()) {
          found = pathToPortableUtf8(fs::weakly_canonical(entry.path())) ==
                  pathToPortableUtf8(logical);
        }
      }
      require(found, "short-root traversal missed a long descendant");
      fs::remove_all(cleanupRoot);
    } catch (...) {
      std::error_code ignored;
      fs::remove_all(cleanupRoot, ignored);
      throw;
    }
#else
    require(pathForFilesystem(path) == path, "non-Windows I/O path conversion changed a path");
#endif
    std::cout << "portable_path_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "portable_path_test failed: " << error.what() << '\n';
    return 1;
  }
}
