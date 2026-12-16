#include "tagger/inference/embedding_model_registry.hpp"

#include "tagger/core/portable_path.hpp"

#include <json/json.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <fstream>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace tagger::inference {
namespace {

std::filesystem::path resolveSafeRelativeFile(const std::filesystem::path& baseDir,
                                              std::string_view relativePath,
                                              std::string_view role) {
  if (relativePath.empty()) {
    throw std::invalid_argument(std::string(role) + " must not be empty");
  }
  const std::filesystem::path rel(relativePath);
  if (rel.is_absolute() || rel.has_root_name() || rel.has_root_directory()) {
    throw std::invalid_argument(std::string(role) + " must be a relative path");
  }
  for (const auto& part : rel) {
    if (part == "..") {
      throw std::invalid_argument(std::string(role) + " must not escape package directory");
    }
  }
  const std::filesystem::path full = (baseDir / rel).lexically_normal();
  const auto ioFull = core::pathForFilesystem(full);
  std::error_code ec;
  const auto status = std::filesystem::symlink_status(ioFull, ec);
  if (ec || status.type() == std::filesystem::file_type::symlink ||
      !std::filesystem::is_regular_file(status)) {
    throw std::runtime_error(std::string(role) + " does not exist or is not a regular file: " +
                             full.string());
  }
  return full;
}

std::array<float, 3> parseTriple(const Json::Value& value, std::string_view role) {
  if (!value.isArray() || value.size() != 3) {
    throw std::invalid_argument(std::string(role) + " must be a 3-element numeric array");
  }
  std::array<float, 3> result{};
  for (Json::ArrayIndex i = 0; i < 3; ++i) {
    if (!value[i].isNumeric() || !std::isfinite(value[i].asDouble())) {
      throw std::invalid_argument(std::string(role) + " elements must be finite numbers");
    }
    result[i] = static_cast<float>(value[i].asDouble());
  }
  return result;
}

void validateKey(std::string_view value, std::string_view role) {
  if (value.empty() || value.size() > 160) {
    throw std::invalid_argument(std::string(role) + " must be 1..160 characters");
  }
  for (char ch : value) {
    const unsigned char uch = static_cast<unsigned char>(ch);
    if (uch < 0x21 || uch > 0x7E || ch == '/' || ch == '\\') {
      throw std::invalid_argument(std::string(role) + " contains invalid characters");
    }
  }
}

std::vector<std::filesystem::path> discoverEmbeddingManifests(
    const std::filesystem::path& modelRoot) {
  std::vector<std::filesystem::path> manifests;
  if (modelRoot.empty()) return manifests;
  const std::filesystem::path embeddingsRoot = modelRoot / "embeddings";
  const auto ioRoot = core::pathForDirectoryTraversal(embeddingsRoot);
  std::error_code ec;
  const auto status = std::filesystem::symlink_status(ioRoot, ec);
  if (ec || status.type() == std::filesystem::file_type::symlink ||
      !std::filesystem::is_directory(status)) {
    return manifests;
  }

  for (const auto& entry : std::filesystem::directory_iterator(ioRoot, ec)) {
    if (ec) break;
    if (entry.is_symlink() || !entry.is_directory()) continue;
    const std::string name = entry.path().filename().string();
    if (name.starts_with(".staging-")) continue;

    // Level 1: <modelRoot>/embeddings/<dir>/embedding-manifest.json
    const std::filesystem::path directManifest =
        embeddingsRoot / entry.path().filename() / "embedding-manifest.json";
    if (!std::filesystem::is_symlink(core::pathForFilesystem(directManifest), ec) &&
        std::filesystem::is_regular_file(core::pathForFilesystem(directManifest), ec)) {
      manifests.push_back(directManifest);
      continue;
    }

    // Level 2: <modelRoot>/embeddings/<model-id>/<revision>/embedding-manifest.json
    for (const auto& rev : std::filesystem::directory_iterator(entry.path(), ec)) {
      if (ec) break;
      if (rev.is_symlink() || !rev.is_directory()) continue;
      const std::filesystem::path nestedManifest =
          embeddingsRoot / entry.path().filename() / rev.path().filename() /
          "embedding-manifest.json";
      if (!std::filesystem::is_symlink(core::pathForFilesystem(nestedManifest), ec) &&
          std::filesystem::is_regular_file(core::pathForFilesystem(nestedManifest), ec)) {
        manifests.push_back(nestedManifest);
      }
    }
  }
  std::ranges::sort(manifests);
  return manifests;
}

}  // namespace

InstalledEmbeddingModelPackage loadEmbeddingModelManifest(
    const std::filesystem::path& manifestPath) {
  const auto ioManifest = core::pathForFilesystem(manifestPath);
  std::error_code ec;
  const auto status = std::filesystem::symlink_status(ioManifest, ec);
  if (ec || status.type() == std::filesystem::file_type::symlink ||
      !std::filesystem::is_regular_file(status)) {
    throw std::runtime_error("embedding manifest does not exist: " + manifestPath.string());
  }
  std::ifstream stream(ioManifest, std::ios::binary);
  if (!stream) {
    throw std::runtime_error("failed to read embedding manifest: " + manifestPath.string());
  }
  std::ostringstream buffer;
  buffer << stream.rdbuf();
  const std::string raw = buffer.str();

  Json::CharReaderBuilder builder;
  builder["collectComments"] = false;
  builder["rejectDupKeys"] = true;
  std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  Json::Value root;
  std::string errors;
  if (!reader->parse(raw.data(), raw.data() + raw.size(), &root, &errors) ||
      !root.isObject()) {
    throw std::invalid_argument("embedding-manifest.json is invalid JSON: " + errors);
  }

  EmbeddingModelManifest manifest;
  if (!root["schemaVersion"].isInt() || root["schemaVersion"].asInt() != 1) {
    throw std::invalid_argument("embedding-manifest.json schemaVersion must be 1");
  }
  manifest.schemaVersion = 1;

  if (!root["modelId"].isString()) {
    throw std::invalid_argument("embedding-manifest.json requires string modelId");
  }
  manifest.modelId = root["modelId"].asString();
  validateKey(manifest.modelId, "embedding manifest modelId");

  if (!root["revision"].isString()) {
    throw std::invalid_argument("embedding-manifest.json requires string revision");
  }
  manifest.revision = root["revision"].asString();
  validateKey(manifest.revision, "embedding manifest revision");

  if (root.isMember("displayName") && root["displayName"].isString() &&
      !root["displayName"].asString().empty()) {
    manifest.displayName = root["displayName"].asString();
  } else {
    manifest.displayName = manifest.modelId;
  }

  if (root.isMember("dimension") && !root["dimension"].isNull()) {
    if (!root["dimension"].isUInt64() || root["dimension"].asUInt64() == 0 ||
        root["dimension"].asUInt64() > 16384) {
      throw std::invalid_argument("embedding manifest dimension must be in [1, 16384]");
    }
    manifest.dimension = static_cast<std::size_t>(root["dimension"].asUInt64());
  }

  const auto& files = root.isMember("files") && root["files"].isObject()
                          ? root["files"]
                          : root;
  if (!files["visionModel"].isString()) {
    throw std::invalid_argument("embedding manifest requires visionModel path");
  }
  manifest.visionModelRelativePath = files["visionModel"].asString();
  if (files.isMember("textModel") && !files["textModel"].isNull()) {
    if (!files["textModel"].isString()) {
      throw std::invalid_argument("embedding manifest textModel must be string");
    }
    manifest.textModelRelativePath = files["textModel"].asString();
  }
  if (files.isMember("tokenizer") && !files["tokenizer"].isNull()) {
    if (!files["tokenizer"].isString()) {
      throw std::invalid_argument("embedding manifest tokenizer must be string");
    }
    manifest.tokenizerRelativePath = files["tokenizer"].asString();
  }

  if (root.isMember("quantization") && root["quantization"].isString()) {
    manifest.defaultQuantization =
        parseEmbeddingQuantization(root["quantization"].asString());
  }
  if (root.isMember("maxTokenLength") && root["maxTokenLength"].isUInt64()) {
    const auto len = root["maxTokenLength"].asUInt64();
    if (len == 0 || len > 4096) {
      throw std::invalid_argument("embedding manifest maxTokenLength must be in [1, 4096]");
    }
    manifest.maxTokenLength = static_cast<std::size_t>(len);
  }
  if (root.isMember("padToMaxLength") && root["padToMaxLength"].isBool()) {
    manifest.padToMaxLength = root["padToMaxLength"].asBool();
  }
  if (root.isMember("normalizeOutput") && root["normalizeOutput"].isBool()) {
    manifest.normalizeOutput = root["normalizeOutput"].asBool();
  }

  if (root.isMember("tokenizerOptions") && root["tokenizerOptions"].isObject()) {
    const auto& opt = root["tokenizerOptions"];
    if (opt["bosTokenId"].isIntegral()) {
      manifest.tokenizerOptions.bosTokenId = opt["bosTokenId"].asInt64();
    }
    if (opt["eosTokenId"].isIntegral()) {
      manifest.tokenizerOptions.eosTokenId = opt["eosTokenId"].asInt64();
    }
    if (opt["padTokenId"].isIntegral()) {
      manifest.tokenizerOptions.padTokenId = opt["padTokenId"].asInt64();
    }
    if (opt["unkTokenId"].isIntegral()) {
      manifest.tokenizerOptions.unkTokenId = opt["unkTokenId"].asInt64();
    }
    if (opt["prependBos"].isBool()) {
      manifest.tokenizerOptions.prependBos = opt["prependBos"].asBool();
    }
    if (opt["appendEos"].isBool()) {
      manifest.tokenizerOptions.appendEos = opt["appendEos"].asBool();
    }
  }

  if (root.isMember("preprocess") && root["preprocess"].isObject()) {
    const auto& pp = root["preprocess"];
    if (pp["colorOrder"].isString()) {
      const std::string order = pp["colorOrder"].asString();
      if (order == "rgb") {
        manifest.preprocess.colorOrder = EmbeddingColorOrder::rgb;
      } else if (order == "bgr") {
        manifest.preprocess.colorOrder = EmbeddingColorOrder::bgr;
      } else {
        throw std::invalid_argument("preprocess.colorOrder must be rgb or bgr");
      }
    }
    if (pp["resizeMode"].isString()) {
      const std::string mode = pp["resizeMode"].asString();
      if (mode == "stretch") {
        manifest.preprocess.resizeMode = EmbeddingResizeMode::stretch;
      } else if (mode == "stretchBilinear") {
        manifest.preprocess.resizeMode = EmbeddingResizeMode::stretchBilinear;
      } else if (mode == "centerCrop") {
        manifest.preprocess.resizeMode = EmbeddingResizeMode::centerCrop;
      } else if (mode == "letterbox") {
        manifest.preprocess.resizeMode = EmbeddingResizeMode::letterbox;
      } else {
        throw std::invalid_argument(
            "preprocess.resizeMode must be stretch, stretchBilinear, centerCrop, or letterbox");
      }
    }
    if (pp.isMember("mean")) {
      manifest.preprocess.mean = parseTriple(pp["mean"], "preprocess.mean");
    }
    if (pp.isMember("std")) {
      manifest.preprocess.std = parseTriple(pp["std"], "preprocess.std");
      for (float s : manifest.preprocess.std) {
        if (s <= 0.0F) {
          throw std::invalid_argument("preprocess.std elements must be positive");
        }
      }
    }
    if (pp.isMember("rescale")) {
      if (!pp["rescale"].isNumeric() || !std::isfinite(pp["rescale"].asDouble()) ||
          pp["rescale"].asDouble() <= 0.0) {
        throw std::invalid_argument("preprocess.rescale must be positive finite");
      }
      manifest.preprocess.rescale = static_cast<float>(pp["rescale"].asDouble());
    }
    if (pp["width"].isUInt64() && pp["width"].asUInt64() > 0 && pp["width"].asUInt64() <= 8192) {
      manifest.preprocess.width = static_cast<std::size_t>(pp["width"].asUInt64());
    }
    if (pp["height"].isUInt64() && pp["height"].asUInt64() > 0 && pp["height"].asUInt64() <= 8192) {
      manifest.preprocess.height = static_cast<std::size_t>(pp["height"].asUInt64());
    }
    if (!manifest.preprocess.width && !manifest.preprocess.height &&
        pp["imageSize"].isUInt64() && pp["imageSize"].asUInt64() > 0 &&
        pp["imageSize"].asUInt64() <= 8192) {
      const auto sz = static_cast<std::size_t>(pp["imageSize"].asUInt64());
      manifest.preprocess.width = sz;
      manifest.preprocess.height = sz;
    }
  }

  if (root.isMember("tensors") && root["tensors"].isObject()) {
    const auto& tensors = root["tensors"];
    if (tensors["visionInput"].isString()) {
      manifest.visionInputName = tensors["visionInput"].asString();
    }
    if (tensors["visionOutput"].isString()) {
      manifest.visionOutputName = tensors["visionOutput"].asString();
    }
    if (tensors["textInput"].isString()) {
      manifest.textInputName = tensors["textInput"].asString();
    }
    if (tensors["textAttentionMask"].isString()) {
      manifest.textAttentionMaskName = tensors["textAttentionMask"].asString();
    }
    if (tensors["textOutput"].isString()) {
      manifest.textOutputName = tensors["textOutput"].asString();
    }
  }

  const std::filesystem::path baseDir = manifestPath.parent_path().lexically_normal();
  InstalledEmbeddingModelPackage pkg;
  pkg.directory = baseDir;
  pkg.manifestPath = manifestPath.lexically_normal();
  pkg.visionModelPath =
      resolveSafeRelativeFile(baseDir, manifest.visionModelRelativePath, "visionModel");
  if (manifest.textModelRelativePath) {
    pkg.textModelPath =
        resolveSafeRelativeFile(baseDir, *manifest.textModelRelativePath, "textModel");
  }
  if (manifest.tokenizerRelativePath) {
    pkg.tokenizerPath =
        resolveSafeRelativeFile(baseDir, *manifest.tokenizerRelativePath, "tokenizer");
  }
  pkg.manifest = std::move(manifest);
  return pkg;
}

EmbeddingModelRegistry EmbeddingModelRegistry::loadIsolated(
    const std::filesystem::path& modelRoot,
    EmbeddingRegistryDiagnostics* diagnostics) {
  EmbeddingRegistryDiagnostics localDiag;
  std::vector<InstalledEmbeddingModelPackage> candidates;
  for (const auto& manifestPath : discoverEmbeddingManifests(modelRoot)) {
    try {
      candidates.push_back(loadEmbeddingModelManifest(manifestPath));
    } catch (const std::exception& error) {
      ++localDiag.invalidPackageCount;
      localDiag.issues.push_back(
          {"embedding_manifest_invalid", manifestPath.string(), error.what()});
    }
  }

  std::ranges::sort(candidates, [](const auto& a, const auto& b) {
    if (a.manifest.modelId != b.manifest.modelId) {
      return a.manifest.modelId < b.manifest.modelId;
    }
    return a.manifest.revision < b.manifest.revision;
  });

  std::vector<InstalledEmbeddingModelPackage> valid;
  for (std::size_t begin = 0; begin < candidates.size();) {
    std::size_t end = begin + 1;
    while (end < candidates.size() &&
           candidates[end].manifest.modelId == candidates[begin].manifest.modelId &&
           candidates[end].manifest.revision == candidates[begin].manifest.revision) {
      ++end;
    }
    if (end - begin == 1) {
      valid.push_back(std::move(candidates[begin]));
    } else {
      localDiag.invalidPackageCount += end - begin;
      localDiag.issues.push_back(
          {"embedding_duplicate_identity",
           candidates[begin].manifestPath.string(),
           "duplicate embedding modelId/revision: " + candidates[begin].manifest.modelId +
               "/" + candidates[begin].manifest.revision});
    }
    begin = end;
  }

  if (diagnostics) {
    *diagnostics = std::move(localDiag);
  }
  return EmbeddingModelRegistry(std::move(valid));
}

EmbeddingModelRegistry::EmbeddingModelRegistry(
    std::vector<InstalledEmbeddingModelPackage> packages)
    : packages_(std::move(packages)) {}

std::span<const InstalledEmbeddingModelPackage> EmbeddingModelRegistry::packages() const noexcept {
  return packages_;
}

const InstalledEmbeddingModelPackage* EmbeddingModelRegistry::find(
    std::string_view modelId,
    std::string_view revision) const noexcept {
  for (const auto& pkg : packages_) {
    if (pkg.manifest.modelId == modelId && pkg.manifest.revision == revision) {
      return &pkg;
    }
  }
  return nullptr;
}

const InstalledEmbeddingModelPackage& EmbeddingModelRegistry::require(
    std::string_view modelId,
    std::string_view revision) const {
  if (const auto* found = find(modelId, revision)) {
    return *found;
  }
  throw std::out_of_range("embedding model package is not installed: " +
                          std::string(modelId) + "@" + std::string(revision));
}

namespace {

std::string toLowerAscii(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (char ch : input) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  return out;
}

std::string sanitizeModelKey(std::string_view raw) {
  std::string out;
  out.reserve(raw.size());
  bool lastDash = false;
  for (char ch : raw) {
    const unsigned char uch = static_cast<unsigned char>(ch);
    if ((uch >= 'a' && uch <= 'z') || (uch >= 'A' && uch <= 'Z') ||
        (uch >= '0' && uch <= '9') || ch == '-' || ch == '_' || ch == '.') {
      out.push_back(ch);
      lastDash = false;
    } else if (!out.empty() && !lastDash) {
      out.push_back('-');
      lastDash = true;
    }
  }
  while (!out.empty() && (out.back() == '-' || out.back() == '.')) {
    out.pop_back();
  }
  while (!out.empty() && (out.front() == '-' || out.front() == '.')) {
    out.erase(out.begin());
  }
  if (out.empty() || out == "." || out == "..") {
    return "custom-embedding-model";
  }
  if (out.size() > 160) {
    out.resize(160);
  }
  return out;
}

bool isRegularNonSymlinkFile(const std::filesystem::path& path) {
  std::error_code ec;
  const auto status = std::filesystem::symlink_status(core::pathForFilesystem(path), ec);
  return !ec && status.type() != std::filesystem::file_type::symlink &&
         std::filesystem::is_regular_file(status);
}

bool isNonSymlinkDirectory(const std::filesystem::path& path) {
  std::error_code ec;
  const auto status = std::filesystem::symlink_status(core::pathForDirectoryTraversal(path), ec);
  return !ec && status.type() != std::filesystem::file_type::symlink &&
         std::filesystem::is_directory(status);
}

std::vector<std::filesystem::path> collectCandidateOnnxFiles(
    const std::filesystem::path& sourceDir) {
  std::vector<std::filesystem::path> files;
  const std::vector<std::filesystem::path> searchDirs = {sourceDir, sourceDir / "onnx"};
  for (const auto& dir : searchDirs) {
    if (!isNonSymlinkDirectory(dir)) continue;
    std::error_code ec;
    for (const auto& entry :
         std::filesystem::directory_iterator(core::pathForDirectoryTraversal(dir), ec)) {
      if (ec) break;
      if (entry.is_symlink() || !entry.is_regular_file()) continue;
      const auto nameLower = toLowerAscii(entry.path().filename().string());
      if (nameLower.size() > 5 && nameLower.ends_with(".onnx")) {
        files.push_back((dir / entry.path().filename()).lexically_normal());
      }
    }
  }
  std::ranges::sort(files);
  return files;
}

std::optional<std::filesystem::path> pickPreferredOnnx(
    const std::vector<std::filesystem::path>& candidates,
    const std::vector<std::string_view>& exactNames,
    std::string_view keyword) {
  for (const auto preferred : exactNames) {
    for (const auto& candidate : candidates) {
      if (toLowerAscii(candidate.filename().string()) == preferred) {
        return candidate;
      }
    }
  }
  for (const auto& candidate : candidates) {
    const auto nameLower = toLowerAscii(candidate.filename().string());
    if (nameLower.find(keyword) != std::string::npos) {
      return candidate;
    }
  }
  return std::nullopt;
}

std::vector<std::filesystem::path> discoverOnnxSidecars(
    const std::filesystem::path& onnxPath) {
  std::vector<std::filesystem::path> sidecars;
  const std::string baseName = onnxPath.filename().string();
  for (const std::string suffix : {"_data", ".data"}) {
    const std::filesystem::path candidate = onnxPath.parent_path() / (baseName + suffix);
    if (isRegularNonSymlinkFile(candidate)) {
      sidecars.push_back(candidate);
    }
  }
  return sidecars;
}

void materializeFile(const std::filesystem::path& source,
                     const std::filesystem::path& destination,
                     bool preferHardlink) {
  const auto ioSrc = core::pathForFilesystem(source);
  const auto ioDst = core::pathForFilesystem(destination);
  std::error_code ec;
  std::filesystem::create_directories(core::pathForDirectoryTraversal(destination.parent_path()),
                                      ec);
  if (ec) {
    throw std::runtime_error("failed to create staging directory for embedding model: " +
                             ec.message());
  }
  if (preferHardlink) {
    std::filesystem::create_hard_link(ioSrc, ioDst, ec);
    if (!ec) return;
    ec.clear();
  }
  std::filesystem::copy_file(ioSrc, ioDst, std::filesystem::copy_options::overwrite_existing, ec);
  if (ec) {
    throw std::runtime_error("failed to copy embedding model file '" + source.string() +
                             "': " + ec.message());
  }
}

void validateTokenizerFile(const std::filesystem::path& path) {
  std::ifstream stream(core::pathForFilesystem(path), std::ios::binary);
  if (!stream) {
    throw std::runtime_error("failed to read tokenizer.json: " + path.string());
  }
  std::ostringstream buffer;
  buffer << stream.rdbuf();
  const std::string raw = buffer.str();
  Json::CharReaderBuilder builder;
  builder["collectComments"] = false;
  std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  Json::Value root;
  std::string errors;
  if (!reader->parse(raw.data(), raw.data() + raw.size(), &root, &errors) ||
      !root.isObject() || !root["model"].isObject()) {
    throw std::invalid_argument("tokenizer.json must be a valid HuggingFace tokenizer JSON file");
  }
}

std::string resolvePresetName(std::string_view requested,
                              std::string_view modelId,
                              std::string_view dirName) {
  const std::string lowerReq = toLowerAscii(requested);
  if (lowerReq == "siglip2" || lowerReq == "siglip" || lowerReq == "clip") {
    return lowerReq;
  }
  if (!lowerReq.empty() && lowerReq != "auto") {
    throw std::invalid_argument("preset must be one of: auto, siglip2, siglip, clip");
  }
  const std::string hint = toLowerAscii(modelId) + " " + toLowerAscii(dirName);
  if (hint.find("siglip2") != std::string::npos || hint.find("siglip-2") != std::string::npos) {
    return "siglip2";
  }
  if (hint.find("siglip") != std::string::npos) {
    return "siglip";
  }
  if (hint.find("clip") != std::string::npos) {
    return "clip";
  }
  return "siglip2";
}

std::string makeStagingName() {
  const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
  std::random_device rd;
  std::ostringstream out;
  out << ".staging-" << std::hex << now << "-" << rd();
  return out.str();
}

}  // namespace

InstalledEmbeddingModelPackage installEmbeddingModelRepository(
    const std::filesystem::path& modelRoot,
    const std::filesystem::path& sourceDirectory,
    const EmbeddingModelInstallOptions& options) {
  if (modelRoot.empty()) {
    throw std::invalid_argument("modelRoot must not be empty");
  }
  if (sourceDirectory.empty()) {
    throw std::invalid_argument("sourceDirectory must not be empty");
  }
  const std::filesystem::path normalizedSource = sourceDirectory.lexically_normal();
  if (!isNonSymlinkDirectory(normalizedSource)) {
    throw std::invalid_argument(
        "embedding model sourceDirectory must be an existing non-symlink directory: " +
        normalizedSource.string());
  }

  const std::filesystem::path embeddingsRoot = (modelRoot / "embeddings").lexically_normal();
  std::error_code ec;
  std::filesystem::create_directories(core::pathForDirectoryTraversal(embeddingsRoot), ec);
  if (ec) {
    throw std::runtime_error("failed to create embeddings model directory: " + ec.message());
  }

  const std::filesystem::path stagingDir = embeddingsRoot / makeStagingName();
  std::filesystem::create_directories(core::pathForDirectoryTraversal(stagingDir), ec);
  if (ec) {
    throw std::runtime_error("failed to create embedding staging directory: " + ec.message());
  }

  auto cleanupStaging = [&stagingDir]() noexcept {
    std::error_code removeEc;
    std::filesystem::remove_all(core::pathForDirectoryTraversal(stagingDir), removeEc);
  };

  try {
    std::string modelId;
    std::string revision;

    const std::filesystem::path existingManifest = normalizedSource / "embedding-manifest.json";
    if (isRegularNonSymlinkFile(existingManifest)) {
      const auto sourcePkg = loadEmbeddingModelManifest(existingManifest);
      modelId = options.modelId && !options.modelId->empty()
                    ? *options.modelId
                    : sourcePkg.manifest.modelId;
      revision = options.revision && !options.revision->empty()
                     ? *options.revision
                     : sourcePkg.manifest.revision;
      validateKey(modelId, "embedding modelId");
      validateKey(revision, "embedding revision");

      materializeFile(existingManifest, stagingDir / "embedding-manifest.json", false);
      materializeFile(sourcePkg.visionModelPath,
                      stagingDir / sourcePkg.manifest.visionModelRelativePath,
                      options.preferHardlink);
      for (const auto& sidecar : discoverOnnxSidecars(sourcePkg.visionModelPath)) {
        const auto relDir = std::filesystem::path(sourcePkg.manifest.visionModelRelativePath).parent_path();
        materializeFile(sidecar, stagingDir / relDir / sidecar.filename(), options.preferHardlink);
      }
      if (sourcePkg.textModelPath && sourcePkg.manifest.textModelRelativePath) {
        materializeFile(*sourcePkg.textModelPath,
                        stagingDir / *sourcePkg.manifest.textModelRelativePath,
                        options.preferHardlink);
        for (const auto& sidecar : discoverOnnxSidecars(*sourcePkg.textModelPath)) {
          const auto relDir =
              std::filesystem::path(*sourcePkg.manifest.textModelRelativePath).parent_path();
          materializeFile(sidecar, stagingDir / relDir / sidecar.filename(),
                          options.preferHardlink);
        }
      }
      if (sourcePkg.tokenizerPath && sourcePkg.manifest.tokenizerRelativePath) {
        materializeFile(*sourcePkg.tokenizerPath,
                        stagingDir / *sourcePkg.manifest.tokenizerRelativePath,
                        options.preferHardlink);
      }
    } else {
      const auto onnxFiles = collectCandidateOnnxFiles(normalizedSource);
      const auto visionPath = pickPreferredOnnx(
          onnxFiles,
          {"vision_model.onnx", "vision_model_fp16.onnx", "vision_model_q4f16.onnx",
           "vision_model_int8.onnx", "vision_model_quantized.onnx"},
          "vision");
      if (!visionPath) {
        throw std::invalid_argument(
            "selected directory does not contain an embedding-manifest.json or a vision ONNX model "
            "(expected vision_model.onnx / vision_model_*.onnx in the folder or its onnx/ subfolder)");
      }
      const auto textPath = pickPreferredOnnx(
          onnxFiles,
          {"text_model.onnx", "text_model_fp16.onnx", "text_model_q4f16.onnx",
           "text_model_int8.onnx", "text_model_quantized.onnx"},
          "text");

      std::optional<std::filesystem::path> tokenizerPath;
      for (const auto& candidate : {normalizedSource / "tokenizer.json",
                                    normalizedSource / "onnx" / "tokenizer.json"}) {
        if (isRegularNonSymlinkFile(candidate)) {
          validateTokenizerFile(candidate);
          tokenizerPath = candidate;
          break;
        }
      }

      const std::string dirName = normalizedSource.filename().string();
      modelId = options.modelId && !options.modelId->empty()
                    ? *options.modelId
                    : sanitizeModelKey(dirName);
      revision = options.revision && !options.revision->empty()
                     ? *options.revision
                     : std::string("v1");
      validateKey(modelId, "embedding modelId");
      validateKey(revision, "embedding revision");

      const std::string displayName =
          options.displayName && !options.displayName->empty() ? *options.displayName : modelId;
      const std::string presetName = resolvePresetName(options.preset, modelId, dirName);
      const EmbeddingQuantization quant =
          options.quantization.value_or(EmbeddingQuantization::fp16);

      const std::string visionFileName = visionPath->filename().string();
      materializeFile(*visionPath, stagingDir / visionFileName, options.preferHardlink);
      for (const auto& sidecar : discoverOnnxSidecars(*visionPath)) {
        materializeFile(sidecar, stagingDir / sidecar.filename(), options.preferHardlink);
      }

      std::optional<std::string> textFileName;
      if (textPath) {
        textFileName = textPath->filename().string();
        materializeFile(*textPath, stagingDir / *textFileName, options.preferHardlink);
        for (const auto& sidecar : discoverOnnxSidecars(*textPath)) {
          materializeFile(sidecar, stagingDir / sidecar.filename(), options.preferHardlink);
        }
      }

      std::optional<std::string> tokenizerFileName;
      if (tokenizerPath) {
        tokenizerFileName = "tokenizer.json";
        materializeFile(*tokenizerPath, stagingDir / *tokenizerFileName, options.preferHardlink);
      }

      Json::Value manifestJson(Json::objectValue);
      manifestJson["schemaVersion"] = 1;
      manifestJson["modelId"] = modelId;
      manifestJson["revision"] = revision;
      manifestJson["displayName"] = displayName;
      manifestJson["preset"] = presetName;
      manifestJson["quantization"] = std::string(embeddingQuantizationName(quant));
      manifestJson["maxTokenLength"] = (presetName == "clip") ? 77 : 64;
      manifestJson["padToMaxLength"] = true;
      manifestJson["normalizeOutput"] = true;

      Json::Value filesJson(Json::objectValue);
      filesJson["visionModel"] = visionFileName;
      if (textFileName) filesJson["textModel"] = *textFileName;
      if (tokenizerFileName) filesJson["tokenizer"] = *tokenizerFileName;
      manifestJson["files"] = filesJson;

      Json::Value preprocessJson(Json::objectValue);
      preprocessJson["colorOrder"] = "rgb";
      preprocessJson["resizeMode"] = presetName == "clip" ? "centerCrop"
                                   : presetName == "siglip2" ? "stretchBilinear"
                                                            : "stretch";
      preprocessJson["rescale"] = 1.0 / 255.0;
      Json::Value meanJson(Json::arrayValue);
      Json::Value stdJson(Json::arrayValue);
      if (presetName == "clip") {
        meanJson.append(0.48145466);
        meanJson.append(0.4578275);
        meanJson.append(0.40821073);
        stdJson.append(0.26862954);
        stdJson.append(0.26130258);
        stdJson.append(0.27577711);
      } else {
        meanJson.append(0.5);
        meanJson.append(0.5);
        meanJson.append(0.5);
        stdJson.append(0.5);
        stdJson.append(0.5);
        stdJson.append(0.5);
      }
      preprocessJson["mean"] = meanJson;
      preprocessJson["std"] = stdJson;
      std::size_t inferredSize = (presetName == "clip") ? 224U : 256U;
      const std::string sizeHint = toLowerAscii(modelId + " " + dirName);
      for (const std::size_t candidate : {512U, 384U, 336U, 256U, 224U}) {
        const std::string token = std::to_string(candidate);
        if (sizeHint.find("-" + token) != std::string::npos ||
            sizeHint.find("_" + token) != std::string::npos ||
            sizeHint.find(token + "px") != std::string::npos) {
          inferredSize = candidate;
          break;
        }
      }
      preprocessJson["width"] = Json::UInt64(inferredSize);
      preprocessJson["height"] = Json::UInt64(inferredSize);
      manifestJson["preprocess"] = preprocessJson;

      Json::StreamWriterBuilder writerBuilder;
      writerBuilder["indentation"] = "  ";
      std::ofstream out(core::pathForFilesystem(stagingDir / "embedding-manifest.json"),
                        std::ios::binary | std::ios::trunc);
      if (!out) {
        throw std::runtime_error("failed to write embedding-manifest.json");
      }
      out << Json::writeString(writerBuilder, manifestJson) << '\n';
      out.close();
      if (!out) {
        throw std::runtime_error("failed to flush embedding-manifest.json");
      }
    }

    // Validate the staged package before publishing.
    (void)loadEmbeddingModelManifest(stagingDir / "embedding-manifest.json");

    const std::filesystem::path modelParent = embeddingsRoot / modelId;
    const std::filesystem::path finalDir = modelParent / revision;
    std::filesystem::create_directories(core::pathForDirectoryTraversal(modelParent), ec);
    if (ec) {
      throw std::runtime_error("failed to create embedding model parent directory: " +
                               ec.message());
    }

    const auto ioFinal = core::pathForDirectoryTraversal(finalDir);
    if (std::filesystem::exists(ioFinal, ec)) {
      if (!options.overwrite) {
        throw std::runtime_error("embedding model package is already installed: " + modelId +
                                 "@" + revision);
      }
      std::filesystem::remove_all(ioFinal, ec);
      if (ec) {
        throw std::runtime_error("failed to replace existing embedding model directory: " +
                                 ec.message());
      }
    }

    std::filesystem::rename(core::pathForDirectoryTraversal(stagingDir), ioFinal, ec);
    if (ec) {
      throw std::runtime_error("failed to publish embedding model package: " + ec.message());
    }

    return loadEmbeddingModelManifest(finalDir / "embedding-manifest.json");
  } catch (...) {
    cleanupStaging();
    throw;
  }
}

}  // namespace tagger::inference
