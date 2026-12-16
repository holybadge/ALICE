#include "tagger/inference/tensorrt_cache.hpp"

#include <chrono>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

#ifdef _WIN32
#include <process.h>
#include <windows.h>
#endif

namespace {
using namespace tagger::inference;
namespace fs = std::filesystem;

void require(bool value, std::string_view message) {
  if (!value) throw std::runtime_error(std::string(message));
}

template <typename Exception, typename Function>
void requireThrows(Function&& function, std::string_view message) {
  try {
    function();
  } catch (const Exception&) {
    return;
  }
  throw std::runtime_error(std::string(message));
}

TensorRtBuildIdentity identity() {
  return {
      "wd-eva02-large-tagger-v3",
      std::string(64, '1'),
      std::string(64, '2'),
      std::string(64, '3'),
      1,
      {"11.1.0", 13000, 13000, "GPU-01234567-89ab-cdef-0123-456789abcdef", 8, 9},
      1,
      4,
      8,
      "linear-fp32",
      "linear-fp32",
      5,
      -1,
  };
}

void write(const fs::path& path, std::string_view value) {
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  file.write(value.data(), static_cast<std::streamsize>(value.size()));
  if (!file) throw std::runtime_error("test file write failed");
}

#ifdef _WIN32
struct SmallStackHashCall {
  fs::path path;
  std::string result;
  std::exception_ptr error;
};

unsigned __stdcall hashOnSmallStack(void* opaque) {
  auto& call = *static_cast<SmallStackHashCall*>(opaque);
  try {
    call.result = sha256File(call.path);
  } catch (...) {
    call.error = std::current_exception();
  }
  return 0;
}

std::string sha256FileOnSmallStack(const fs::path& path) {
  SmallStackHashCall call{path};
  constexpr unsigned stackSize = 256 * 1024;
  const uintptr_t thread = _beginthreadex(
      nullptr, stackSize, hashOnSmallStack, &call, 0, nullptr);
  if (thread == 0) {
    throw std::runtime_error("small-stack SHA-256 thread could not start");
  }
  const HANDLE handle = reinterpret_cast<HANDLE>(thread);
  const DWORD waitResult = WaitForSingleObject(handle, INFINITE);
  CloseHandle(handle);
  if (waitResult != WAIT_OBJECT_0) {
    throw std::runtime_error("small-stack SHA-256 thread wait failed");
  }
  if (call.error) std::rethrow_exception(call.error);
  return call.result;
}
#endif

}  // namespace

int main() {
  const fs::path root = fs::temp_directory_path() /
                        ("tagger-trt-cache-test-" + std::to_string(
                            std::chrono::steady_clock::now().time_since_epoch().count()));
  try {
    fs::create_directories(root);
    const fs::path source = root / "source.plan";
    write(source, "fake TensorRT plan bytes\n");
#ifdef _WIN32
    require(sha256FileOnSmallStack(source) == sha256File(source),
            "SHA-256 failed on a Windows worker-sized stack");
#endif
    const TensorRtBuildIdentity expected = identity();
    const std::string key = tensorRtCacheKey(expected);
    require(key.size() == 64, "cache key is not SHA-256 hex");

    TensorRtBuildIdentity changed = expected;
    changed.maximumBatchSize = 9;
    require(tensorRtCacheKey(changed) != key, "batch profile did not affect cache key");
    changed = expected;
    changed.platform.gpuUuid.back() = '0';
    require(tensorRtCacheKey(changed) != key, "GPU identity did not affect cache key");
    changed = expected;
    changed.sourceArtifactSha256.back() = '4';
    require(tensorRtCacheKey(changed) != key, "source artifact did not affect cache key");

    const TensorRtCacheArtifact published = publishTensorRtPlan(root / "cache", source, expected);
    require(published.cacheKey == key && fs::is_regular_file(published.planPath) &&
                fs::is_regular_file(published.manifestPath),
            "cache publication did not create an artifact");
    require(published.planSha256 == sha256File(source) && published.planBytes == fs::file_size(source),
            "published artifact metadata is incorrect");
    const TensorRtCacheArtifact reused = publishTensorRtPlan(root / "cache", source, expected);
    require(reused.planPath == published.planPath, "matching cache artifact was not reused");
    require(loadTensorRtPlan(root / "cache", expected).planPath == published.planPath,
            "published artifact could not be loaded");

    requireThrows<std::runtime_error>([&] { static_cast<void>(loadTensorRtPlan(root / "cache", changed)); },
                                      "wrong identity unexpectedly loaded a cache artifact");
    write(published.planPath, "tampered plan\n");
    requireThrows<std::runtime_error>([&] { static_cast<void>(loadTensorRtPlan(root / "cache", expected)); },
                                      "tampered plan unexpectedly passed validation");
    fs::remove_all(published.directory);

    const TensorRtCacheArtifact republished =
        publishTensorRtPlan(root / "cache", source, expected);
    write(republished.manifestPath, "invalid manifest\n");
    requireThrows<std::runtime_error>([&] { static_cast<void>(loadTensorRtPlan(root / "cache", expected)); },
                                      "tampered manifest unexpectedly passed validation");
    fs::remove_all(republished.directory);

    const fs::path sourceLink = root / "source-link.plan";
    fs::create_symlink(source, sourceLink);
    requireThrows<std::invalid_argument>(
        [&] { static_cast<void>(publishTensorRtPlan(root / "cache", sourceLink, expected)); },
        "symlink source plan was accepted");

    changed = expected;
    changed.semanticModelSha256 = "not-a-hash";
    requireThrows<std::invalid_argument>([&] { static_cast<void>(tensorRtCacheKey(changed)); },
                                         "invalid identity hash was accepted");

    for (const auto& entry : fs::directory_iterator(root / "cache")) {
      require(!entry.path().filename().string().starts_with(".staging-"),
              "staging directory leaked after cache operations");
    }
    fs::remove_all(root);
    std::cout << "tensorrt_cache_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::error_code ignored;
    fs::remove_all(root, ignored);
    std::cerr << "tensorrt_cache_test failed: " << error.what() << '\n';
    return 1;
  }
}
