#include "tagger/inference/tensorrt_cache.hpp"

#include "tagger/core/portable_path.hpp"

#include <openssl/evp.h>

#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <memory>
#include <random>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <vector>

#ifndef _WIN32
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace tagger::inference {
namespace {

constexpr std::string_view kManifestHeader = "tagger-tensorrt-cache-v1\n";

bool isLowerHexSha256(std::string_view value) {
  if (value.size() != 64) return false;
  for (char character : value) {
    if (!((character >= '0' && character <= '9') ||
          (character >= 'a' && character <= 'f'))) return false;
  }
  return true;
}

void requireToken(std::string_view value, const char* role) {
  if (value.empty() || value.size() > 256) {
    throw std::invalid_argument(std::string(role) + " must be a non-empty bounded token");
  }
  for (char character : value) {
    const bool accepted = (character >= 'a' && character <= 'z') ||
                          (character >= 'A' && character <= 'Z') ||
                          (character >= '0' && character <= '9') || character == '.' ||
                          character == '_' || character == '-' || character == ':';
    if (!accepted) throw std::invalid_argument(std::string(role) + " contains unsafe characters");
  }
}

std::string canonicalIdentity(const TensorRtBuildIdentity& identity) {
  validateTensorRtBuildIdentity(identity);
  std::string text(kManifestHeader);
  const auto append = [&text](std::string_view key, const auto& value) {
    text.append(key);
    text.push_back('=');
    text.append(std::to_string(value));
    text.push_back('\n');
  };
  const auto appendString = [&text](std::string_view key, std::string_view value) {
    text.append(key);
    text.push_back('=');
    text.append(value);
    text.push_back('\n');
  };
  appendString("modelId", identity.modelId);
  appendString("semanticModelSha256", identity.semanticModelSha256);
  appendString("sourceArtifactSha256", identity.sourceArtifactSha256);
  appendString("vocabularySha256", identity.vocabularySha256);
  append("preprocessVersion", identity.preprocessVersion);
  appendString("tensorRtVersion", identity.platform.tensorRtVersion);
  append("cudaRuntimeVersion", identity.platform.cudaRuntimeVersion);
  append("cudaDriverVersion", identity.platform.cudaDriverVersion);
  appendString("gpuUuid", identity.platform.gpuUuid);
  append("computeCapabilityMajor", identity.platform.computeCapabilityMajor);
  append("computeCapabilityMinor", identity.platform.computeCapabilityMinor);
  append("minimumBatchSize", identity.minimumBatchSize);
  append("optimalBatchSize", identity.optimalBatchSize);
  append("maximumBatchSize", identity.maximumBatchSize);
  appendString("inputFormat", identity.inputFormat);
  appendString("outputFormat", identity.outputFormat);
  append("builderOptimizationLevel", identity.builderOptimizationLevel);
  append("maximumAuxStreams", identity.maximumAuxStreams);
  return text;
}

std::string sha256Bytes(std::string_view bytes) {
  std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(),
                                                                 EVP_MD_CTX_free);
  if (!context || EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr) != 1 ||
      EVP_DigestUpdate(context.get(), bytes.data(), bytes.size()) != 1) {
    throw std::runtime_error("OpenSSL SHA-256 initialization failed");
  }
  std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
  unsigned int length = 0;
  if (EVP_DigestFinal_ex(context.get(), digest.data(), &length) != 1 || length != 32) {
    throw std::runtime_error("OpenSSL SHA-256 finalization failed");
  }
  constexpr char hex[] = "0123456789abcdef";
  std::string result(length * 2, '0');
  for (unsigned int index = 0; index < length; ++index) {
    result[index * 2] = hex[digest[index] >> 4];
    result[index * 2 + 1] = hex[digest[index] & 0x0f];
  }
  return result;
}

std::string readText(const std::filesystem::path& path) {
  if (std::filesystem::is_symlink(path) || !std::filesystem::is_regular_file(path)) {
    throw std::runtime_error("TensorRT cache manifest is not a regular non-symlink file");
  }
  const std::uintmax_t size = std::filesystem::file_size(path);
  if (size == 0 || size > 64 * 1024) {
    throw std::runtime_error("TensorRT cache manifest size is invalid");
  }
  std::string text(static_cast<std::size_t>(size), '\0');
  std::ifstream file(path, std::ios::binary);
  if (!file || !file.read(text.data(), static_cast<std::streamsize>(text.size()))) {
    throw std::runtime_error("Failed to read TensorRT cache manifest");
  }
  return text;
}

std::uintmax_t parseBytes(std::string_view value) {
  std::uintmax_t result = 0;
  const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
  if (parsed.ec != std::errc() || parsed.ptr != value.data() + value.size() || result == 0) {
    throw std::runtime_error("TensorRT cache manifest has invalid planBytes");
  }
  return result;
}

TensorRtCacheArtifact validatePublished(const std::filesystem::path& cacheRoot,
                                        const TensorRtBuildIdentity& identity) {
  const std::string identityText = canonicalIdentity(identity);
  const std::string key = sha256Bytes(identityText);
  const std::filesystem::path directory = cacheRoot / key;
  const std::filesystem::path plan = directory / "engine.plan";
  const std::filesystem::path manifest = directory / "manifest.v1";
  if (std::filesystem::is_symlink(directory) || !std::filesystem::is_directory(directory)) {
    throw std::runtime_error("TensorRT cache artifact directory is missing or unsafe");
  }
  if (std::filesystem::is_symlink(plan) || !std::filesystem::is_regular_file(plan)) {
    throw std::runtime_error("TensorRT cached plan is missing or unsafe");
  }

  const std::string text = readText(manifest);
  const std::string prefix = identityText + "planSha256=";
  if (!text.starts_with(prefix)) {
    throw std::runtime_error("TensorRT cache identity does not match the requested build");
  }
  const std::size_t hashStart = prefix.size();
  const std::size_t hashEnd = text.find('\n', hashStart);
  const std::string planHash = text.substr(hashStart, hashEnd - hashStart);
  constexpr std::string_view bytesPrefix = "planBytes=";
  if (hashEnd == std::string::npos || !isLowerHexSha256(planHash) ||
      !std::string_view(text).substr(hashEnd + 1).starts_with(bytesPrefix)) {
    throw std::runtime_error("TensorRT cache manifest is malformed");
  }
  const std::size_t bytesStart = hashEnd + 1 + bytesPrefix.size();
  const std::size_t bytesEnd = text.find('\n', bytesStart);
  if (bytesEnd == std::string::npos || bytesEnd + 1 != text.size()) {
    throw std::runtime_error("TensorRT cache manifest has unexpected fields");
  }
  const std::uintmax_t expectedBytes =
      parseBytes(std::string_view(text).substr(bytesStart, bytesEnd - bytesStart));
  if (std::filesystem::file_size(plan) != expectedBytes || sha256File(plan) != planHash) {
    throw std::runtime_error("TensorRT cached plan checksum or size does not match its manifest");
  }
  return {directory, plan, manifest, key, planHash, expectedBytes};
}

void syncPath(const std::filesystem::path& path, bool directory) {
#ifndef _WIN32
  const int flags = O_RDONLY | O_CLOEXEC | (directory ? O_DIRECTORY : 0);
  const int descriptor = ::open(path.c_str(), flags);
  if (descriptor < 0) {
    throw std::runtime_error("Failed to open TensorRT cache path for fsync: " +
                             std::string(std::strerror(errno)));
  }
  const int result = ::fsync(descriptor);
  const int syncError = errno;
  const int closeResult = ::close(descriptor);
  if (result != 0) {
    throw std::runtime_error("Failed to fsync TensorRT cache path: " +
                             std::string(std::strerror(syncError)));
  }
  if (closeResult != 0) {
    throw std::runtime_error("Failed to close TensorRT cache path after fsync");
  }
#else
  static_cast<void>(path);
  static_cast<void>(directory);
#endif
}

std::string stagingNonce() {
  std::random_device random;
  const auto timestamp = std::chrono::steady_clock::now().time_since_epoch().count();
  return std::to_string(timestamp) + "-" + std::to_string(random()) + "-" +
         std::to_string(random());
}

class StagingCleanup {
 public:
  explicit StagingCleanup(std::filesystem::path path) : path_(std::move(path)) {}
  ~StagingCleanup() {
    if (!path_.empty()) {
      std::error_code ignored;
      std::filesystem::remove_all(path_, ignored);
    }
  }
  void release() noexcept { path_.clear(); }

 private:
  std::filesystem::path path_;
};

}  // namespace

void validateTensorRtBuildIdentity(const TensorRtBuildIdentity& identity) {
  requireToken(identity.modelId, "TensorRT model ID");
  if (!isLowerHexSha256(identity.semanticModelSha256) ||
      !isLowerHexSha256(identity.sourceArtifactSha256) ||
      !isLowerHexSha256(identity.vocabularySha256)) {
    throw std::invalid_argument("TensorRT identity hashes must be lowercase SHA-256 hex");
  }
  requireToken(identity.platform.tensorRtVersion, "TensorRT version");
  requireToken(identity.platform.gpuUuid, "GPU UUID");
  requireToken(identity.inputFormat, "TensorRT input format");
  requireToken(identity.outputFormat, "TensorRT output format");
  if (identity.preprocessVersion <= 0 || identity.platform.cudaRuntimeVersion <= 0 ||
      identity.platform.cudaDriverVersion <= 0 || identity.platform.computeCapabilityMajor <= 0 ||
      identity.platform.computeCapabilityMinor < 0 || identity.minimumBatchSize != 1 ||
      identity.optimalBatchSize < identity.minimumBatchSize ||
      identity.maximumBatchSize < identity.optimalBatchSize || identity.maximumBatchSize > 4096 ||
      identity.builderOptimizationLevel < 0 || identity.builderOptimizationLevel > 5 ||
      identity.maximumAuxStreams < -1) {
    throw std::invalid_argument("TensorRT build identity contains invalid numeric configuration");
  }
}

std::string tensorRtCacheKey(const TensorRtBuildIdentity& identity) {
  return sha256Bytes(canonicalIdentity(identity));
}

std::string sha256File(const std::filesystem::path& path) {
  const auto ioPath = core::pathForFilesystem(path);
  if (std::filesystem::is_symlink(ioPath) || !std::filesystem::is_regular_file(ioPath)) {
    throw std::invalid_argument("SHA-256 input must be a regular non-symlink file");
  }
  std::ifstream file(ioPath, std::ios::binary);
  if (!file) throw std::runtime_error("Failed to open file for SHA-256: " + path.string());
  std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(),
                                                                 EVP_MD_CTX_free);
  if (!context || EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr) != 1) {
    throw std::runtime_error("OpenSSL SHA-256 initialization failed");
  }
  std::vector<char> buffer(1024 * 1024);
  while (file) {
    file.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    const std::streamsize count = file.gcount();
    if (count > 0 && EVP_DigestUpdate(context.get(), buffer.data(),
                                      static_cast<std::size_t>(count)) != 1) {
      throw std::runtime_error("OpenSSL SHA-256 update failed");
    }
  }
  if (!file.eof()) throw std::runtime_error("Failed while reading file for SHA-256");
  std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
  unsigned int length = 0;
  if (EVP_DigestFinal_ex(context.get(), digest.data(), &length) != 1 || length != 32) {
    throw std::runtime_error("OpenSSL SHA-256 finalization failed");
  }
  constexpr char hex[] = "0123456789abcdef";
  std::string result(length * 2, '0');
  for (unsigned int index = 0; index < length; ++index) {
    result[index * 2] = hex[digest[index] >> 4];
    result[index * 2 + 1] = hex[digest[index] & 0x0f];
  }
  return result;
}

TensorRtCacheArtifact publishTensorRtPlan(const std::filesystem::path& cacheRoot,
                                          const std::filesystem::path& completedPlan,
                                          const TensorRtBuildIdentity& identity) {
  const std::string identityText = canonicalIdentity(identity);
  if (std::filesystem::is_symlink(completedPlan) ||
      !std::filesystem::is_regular_file(completedPlan)) {
    throw std::invalid_argument("Completed TensorRT plan must be a regular non-symlink file");
  }
  std::filesystem::create_directories(cacheRoot);
  const std::string key = sha256Bytes(identityText);
  const std::filesystem::path target = cacheRoot / key;
  if (std::filesystem::exists(target)) return validatePublished(cacheRoot, identity);

  const std::filesystem::path staging =
      cacheRoot / (".staging-" + key + "-" + stagingNonce());
  if (!std::filesystem::create_directory(staging)) {
    throw std::runtime_error("Failed to create TensorRT cache staging directory");
  }
  StagingCleanup cleanup(staging);
  const std::filesystem::path stagedPlan = staging / "engine.plan";
  const std::filesystem::path stagedManifest = staging / "manifest.v1";
  std::filesystem::copy_file(completedPlan, stagedPlan,
                             std::filesystem::copy_options::none);
  const std::string planHash = sha256File(stagedPlan);
  const std::uintmax_t planBytes = std::filesystem::file_size(stagedPlan);
  {
    std::ofstream manifest(stagedManifest, std::ios::binary | std::ios::trunc);
    manifest << identityText << "planSha256=" << planHash << "\nplanBytes=" << planBytes << '\n';
    if (!manifest) throw std::runtime_error("Failed to write TensorRT cache manifest");
  }
  if (sha256File(stagedPlan) != planHash || std::filesystem::file_size(stagedPlan) != planBytes) {
    throw std::runtime_error("TensorRT staged plan changed before publication");
  }
  syncPath(stagedPlan, false);
  syncPath(stagedManifest, false);
  syncPath(staging, true);

  std::error_code renameError;
  std::filesystem::rename(staging, target, renameError);
  if (renameError) {
    if (!std::filesystem::exists(target)) {
      throw std::runtime_error("Failed to publish TensorRT cache artifact: " +
                               renameError.message());
    }
    return validatePublished(cacheRoot, identity);
  }
  cleanup.release();
  syncPath(cacheRoot, true);
  return validatePublished(cacheRoot, identity);
}

TensorRtCacheArtifact loadTensorRtPlan(const std::filesystem::path& cacheRoot,
                                       const TensorRtBuildIdentity& identity) {
  return validatePublished(cacheRoot, identity);
}

}  // namespace tagger::inference
