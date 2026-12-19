#include "tagger/inference/inference_runtime.hpp"

#include <json/json.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>

#include "tagger/inference/tensorrt_cache.hpp"
#include "tagger/core/portable_path.hpp"

namespace tagger::inference {
namespace {

void requireRegularFile(const std::filesystem::path& path, const char* role) {
  const auto ioPath = core::pathForFilesystem(path);
  if (path.empty() || std::filesystem::is_symlink(ioPath) ||
      !std::filesystem::is_regular_file(ioPath)) {
    throw std::invalid_argument(std::string(role) +
                                " must be a regular non-symlink file");
  }
}

void requireMembers(const Json::Value& object,
                    std::initializer_list<std::string_view> expected,
                    std::string_view role) {
  if (!object.isObject()) throw std::invalid_argument(std::string(role) + " must be an object");
  std::set<std::string> allowed;
  for (const std::string_view name : expected) allowed.emplace(name);
  for (const std::string& name : object.getMemberNames()) {
    if (!allowed.contains(name)) {
      throw std::invalid_argument(std::string(role) + " has unknown field: " + name);
    }
  }
  for (const std::string& name : allowed) {
    if (!object.isMember(name)) {
      throw std::invalid_argument(std::string(role) + " is missing field: " + name);
    }
  }
}

void requireMembersWithOptional(const Json::Value& object,
                                std::initializer_list<const char*> required,
                                std::initializer_list<const char*> optional,
                                std::string_view role) {
  if (!object.isObject()) {
    throw std::invalid_argument(std::string(role) + " must be a JSON object");
  }
  for (const std::string& name : object.getMemberNames()) {
    const bool inRequired = std::ranges::any_of(
        required, [&](const char* candidate) { return name == candidate; });
    const bool inOptional = std::ranges::any_of(
        optional, [&](const char* candidate) { return name == candidate; });
    if (!inRequired && !inOptional) {
      throw std::invalid_argument(std::string(role) + " contains unknown field: " + name);
    }
  }
  for (const char* name : required) {
    if (!object.isMember(name)) {
      throw std::invalid_argument(std::string(role) + " is missing field: " + name);
    }
  }
}

std::array<float, 3> floatTripleField(const Json::Value& object, const char* name,
                                      std::string_view role, bool requirePositive) {
  const Json::Value& value = object[name];
  if (!value.isArray() || value.size() != 3) {
    throw std::invalid_argument(std::string(role) + "." + name +
                                " must be a 3-element numeric array");
  }
  std::array<float, 3> result{};
  for (Json::ArrayIndex i = 0; i < 3; ++i) {
    if (!value[i].isNumeric()) {
      throw std::invalid_argument(std::string(role) + "." + name +
                                  " entries must be numeric");
    }
    const float v = static_cast<float>(value[i].asDouble());
    if (!std::isfinite(v) || (requirePositive && v <= 0.0F)) {
      throw std::invalid_argument(std::string(role) + "." + name +
                                  " entries must be finite" +
                                  (requirePositive ? " and positive" : ""));
    }
    result[i] = v;
  }
  return result;
}

std::string stringField(const Json::Value& object, const char* name,
                        std::string_view role) {
  const Json::Value& value = object[name];
  if (!value.isString() || value.asString().empty()) {
    throw std::invalid_argument(std::string(role) + "." + name +
                                " must be a non-empty string");
  }
  return value.asString();
}

std::size_t sizeField(const Json::Value& object, const char* name,
                      std::string_view role) {
  const Json::Value& value = object[name];
  if (!value.isUInt64() || value.asUInt64() == 0 ||
      value.asUInt64() > std::numeric_limits<std::size_t>::max()) {
    throw std::invalid_argument(std::string(role) + "." + name +
                                " must be a positive size");
  }
  return static_cast<std::size_t>(value.asUInt64());
}

int positiveIntField(const Json::Value& object, const char* name,
                     std::string_view role) {
  const Json::Value& value = object[name];
  if (!value.isInt() || value.asInt() <= 0) {
    throw std::invalid_argument(std::string(role) + "." + name +
                                " must be a positive integer");
  }
  return value.asInt();
}

float thresholdField(const Json::Value& object, std::string_view role) {
  const Json::Value& value = object["threshold"];
  if (!value.isNumeric()) {
    throw std::invalid_argument(std::string(role) + ".threshold must be numeric");
  }
  const double threshold = value.asDouble();
  if (threshold < 0.0 || threshold > 1.0) {
    throw std::invalid_argument(std::string(role) +
                                ".threshold must be within [0, 1]");
  }
  return static_cast<float>(threshold);
}

void requireIdentifier(std::string_view value, std::string_view role) {
  if (value.empty() || value.size() > 256 ||
      !std::ranges::all_of(value, [](char character) {
        return (character >= 'a' && character <= 'z') ||
               (character >= 'A' && character <= 'Z') ||
               (character >= '0' && character <= '9') || character == '.' ||
               character == '_' || character == '-';
      })) {
    throw std::invalid_argument(std::string(role) + " is not a valid identifier");
  }
}

std::string parseRevision(std::string revision, std::string_view role) {
  constexpr std::string_view prefix = "sha256:";
  if (!revision.starts_with(prefix) || revision.size() != prefix.size() + 64) {
    throw std::invalid_argument(std::string(role) + " must use sha256:<lowercase-hex>");
  }
  const std::string hash = revision.substr(prefix.size());
  if (!std::ranges::all_of(hash, [](char value) {
        return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f');
      })) {
    throw std::invalid_argument(std::string(role) + " must use sha256:<lowercase-hex>");
  }
  return hash;
}

std::filesystem::path relativeFilePath(const Json::Value& files, const char* name) {
  const std::filesystem::path path = stringField(files, name, "files");
  if (path.is_absolute() || path.empty()) {
    throw std::invalid_argument(std::string("files.") + name +
                                " must be a relative path");
  }
  for (const auto& component : path) {
    if (component == ".." || component == ".") {
      throw std::invalid_argument(std::string("files.") + name +
                                  " contains an unsafe path component");
    }
  }
  return path;
}

ModelCategoryPolicy categoryPolicy(const Json::Value& categories,
                                   const char* key, bool hasThreshold) {
  const Json::Value& category = categories[key];
  if (hasThreshold) {
    requireMembers(category,
                   {"name", "threshold", "candidateLimit", "displayLimit", "selection"},
                   std::string("categories.") + key);
  } else {
    requireMembers(category, {"name", "candidateLimit", "displayLimit", "selection"},
                   std::string("categories.") + key);
  }
  ModelCategoryPolicy result;
  result.name = stringField(category, "name", std::string("categories.") + key);
  result.threshold = hasThreshold ? thresholdField(category, std::string("categories.") + key)
                                  : 0.0F;
  result.candidateLimit = sizeField(category, "candidateLimit", std::string("categories.") + key);
  result.displayLimit = sizeField(category, "displayLimit", std::string("categories.") + key);
  result.selection = stringField(category, "selection", std::string("categories.") + key);
  if (result.displayLimit > result.candidateLimit) {
    throw std::invalid_argument(std::string("categories.") + key +
                                " displayLimit exceeds candidateLimit");
  }
  return result;
}

std::filesystem::path resolveContained(const std::filesystem::path& directory,
                                       const std::filesystem::path& relative,
                                       const char* role) {
  std::filesystem::path componentPath = directory;
  for (const auto& component : relative) {
    componentPath /= component;
    if (std::filesystem::is_symlink(core::pathForFilesystem(componentPath))) {
      throw std::invalid_argument(std::string(role) +
                                  " must not be a symlink or contain symlinks");
    }
  }
  const std::filesystem::path candidate = directory / relative;
  const std::filesystem::path base = std::filesystem::canonical(
      core::pathForFilesystem(directory));
  const std::filesystem::path resolved = std::filesystem::weakly_canonical(
      core::pathForFilesystem(candidate));
  const std::filesystem::path relativeResolved = resolved.lexically_relative(base);
  if (!relativeResolved.empty() && relativeResolved != "." &&
      *relativeResolved.begin() != "..") {
    // Keep the caller's logical path. The extended form is an implementation
    // detail for canonicalization and must not enter model identity or DTOs.
    return candidate.lexically_normal();
  }
  throw std::invalid_argument(std::string(role) + " escapes the model directory");
}

void validateConfig(const InferenceModelConfig& config) {
  if (config.modelId.empty()) {
    throw std::invalid_argument("inference model ID must not be empty");
  }
  requireRegularFile(config.semanticModelPath, "semantic model");
  requireRegularFile(config.sourceArtifactPath, "source artifact");
  requireRegularFile(config.vocabularyPath, "vocabulary");
  if (config.preprocessVersion <= 0) {
    throw std::invalid_argument("preprocess version must be positive");
  }
  if (config.backendPreference.empty()) {
    throw std::invalid_argument("inference backend preference must not be empty");
  }
  if (config.expectedInput) {
    static_cast<void>(tensorElementCount(*config.expectedInput));
  }
}

}  // namespace

std::vector<std::filesystem::path> discoverModelManifests(
    const std::filesystem::path& modelRoot) {
  const auto ioRoot = core::pathForDirectoryTraversal(modelRoot);
  if (modelRoot.empty() || std::filesystem::is_symlink(ioRoot) ||
      !std::filesystem::is_directory(ioRoot)) {
    throw std::invalid_argument("model root must be a non-symlink directory");
  }
  std::vector<std::filesystem::path> manifests;
  for (const auto& model : std::filesystem::directory_iterator(ioRoot)) {
    if (model.is_symlink() || !model.is_directory()) continue;
    // A process can be terminated after copying files but before the atomic
    // publish rename. Never expose that private staging tree as an install.
    if (model.path().filename().string().starts_with(".staging-")) continue;
    for (const auto& revision : std::filesystem::directory_iterator(model.path())) {
      if (revision.is_symlink() || !revision.is_directory()) continue;
      const std::filesystem::path manifest = revision.path() / "manifest.json";
      if (!std::filesystem::is_symlink(core::pathForFilesystem(manifest)) &&
          std::filesystem::is_regular_file(core::pathForFilesystem(manifest))) {
        // directory_iterator started from an extended I/O root returns paths
        // carrying the \\?\ prefix. Rebuild the logical path before returning
        // it so registry identity and diagnostics never expose an OS-only form.
        manifests.push_back(modelRoot / model.path().filename() /
                            revision.path().filename() / "manifest.json");
      }
    }
  }
  std::ranges::sort(manifests);
  return manifests;
}

ManifestModelPackage loadInferenceModelManifest(
    const std::filesystem::path& manifestPath,
    std::vector<InferenceBackend> backendPreference) {
  requireRegularFile(manifestPath, "model manifest");
  const std::uintmax_t manifestBytes = std::filesystem::file_size(
      core::pathForFilesystem(manifestPath));
  if (manifestBytes == 0 || manifestBytes > 1024 * 1024) {
    throw std::invalid_argument("model manifest size is invalid");
  }
  std::ifstream stream(core::pathForFilesystem(manifestPath), std::ios::binary);
  Json::CharReaderBuilder builder;
  builder["collectComments"] = false;
  builder["allowComments"] = false;
  builder["allowTrailingCommas"] = false;
  builder["rejectDupKeys"] = true;
  builder["strictRoot"] = true;
  Json::Value root;
  std::string errors;
  if (!Json::parseFromStream(builder, stream, &root, &errors)) {
    throw std::invalid_argument("model manifest JSON is invalid: " + errors);
  }
  requireMembersWithOptional(
      root,
      {"schemaVersion", "id", "revision", "artifactRevision", "files",
       "vocabulary", "input", "preprocess", "categories"},
      {"output"}, "manifest");
  if (!root["schemaVersion"].isInt() || root["schemaVersion"].asInt() != 1) {
    throw std::invalid_argument("unsupported model manifest schemaVersion");
  }

  ModelManifest manifest;
  manifest.schemaVersion = 1;
  manifest.modelId = stringField(root, "id", "manifest");
  requireIdentifier(manifest.modelId, "manifest.id");
  manifest.semanticModelRevision =
      parseRevision(stringField(root, "revision", "manifest"), "manifest.revision");
  manifest.artifactRevision = parseRevision(
      stringField(root, "artifactRevision", "manifest"), "manifest.artifactRevision");

  const Json::Value& files = root["files"];
  requireMembers(files, {"semanticModel", "sourceArtifact", "vocabulary"}, "files");
  manifest.semanticModelRelativePath = relativeFilePath(files, "semanticModel");
  manifest.sourceArtifactRelativePath = relativeFilePath(files, "sourceArtifact");
  manifest.vocabularyRelativePath = relativeFilePath(files, "vocabulary");

  const Json::Value& vocabulary = root["vocabulary"];
  requireMembers(vocabulary, {"id", "revision", "tagCount"}, "vocabulary");
  manifest.vocabularyId = stringField(vocabulary, "id", "vocabulary");
  requireIdentifier(manifest.vocabularyId, "vocabulary.id");
  manifest.vocabularyRevision = parseRevision(
      stringField(vocabulary, "revision", "vocabulary"), "vocabulary.revision");
  manifest.tagCount = sizeField(vocabulary, "tagCount", "vocabulary");

  const Json::Value& input = root["input"];
  requireMembers(input, {"width", "height", "layout", "tensorType", "channelOrder"},
                 "input");
  const std::string layout = stringField(input, "layout", "input");
  if (layout != "nhwc" && layout != "nchw") {
    throw std::invalid_argument("model manifest input layout is unsupported");
  }
  manifest.input = {layout == "nhwc" ? TensorLayout::nhwc : TensorLayout::nchw,
                    sizeField(input, "height", "input"),
                    sizeField(input, "width", "input"), 3};
  manifest.tensorType = stringField(input, "tensorType", "input");
  manifest.channelOrder = stringField(input, "channelOrder", "input");
  if (manifest.tensorType != "float32" ||
      (manifest.channelOrder != "bgr" && manifest.channelOrder != "rgb")) {
    throw std::invalid_argument("model manifest input format is unsupported");
  }

  const Json::Value& preprocess = root["preprocess"];
  requireMembersWithOptional(
      preprocess,
      {"version", "orientation", "alphaComposite", "fit", "padding",
       "resize", "acceptedUploadEncodings"},
      {"rescale", "mean", "std"}, "preprocess");
  manifest.preprocessVersion = positiveIntField(preprocess, "version", "preprocess");
  manifest.orientation = stringField(preprocess, "orientation", "preprocess");
  manifest.alphaComposite = stringField(preprocess, "alphaComposite", "preprocess");
  manifest.fit = stringField(preprocess, "fit", "preprocess");
  manifest.padding = stringField(preprocess, "padding", "preprocess");
  manifest.resize = stringField(preprocess, "resize", "preprocess");
  const Json::Value& encodings = preprocess["acceptedUploadEncodings"];
  if (!encodings.isArray() || encodings.empty()) {
    throw std::invalid_argument("preprocess.acceptedUploadEncodings must be a non-empty array");
  }
  for (const Json::Value& encoding : encodings) {
    if (!encoding.isString() ||
        (encoding.asString() != "image/webp" && encoding.asString() != "image/png")) {
      throw std::invalid_argument("preprocess upload encoding is unsupported");
    }
    if (std::ranges::find(manifest.acceptedUploadEncodings, encoding.asString()) !=
        manifest.acceptedUploadEncodings.end()) {
      throw std::invalid_argument("preprocess upload encoding is duplicated");
    }
    manifest.acceptedUploadEncodings.push_back(encoding.asString());
  }
  if (manifest.preprocessVersion == 1) {
    if (layout != "nhwc" || manifest.channelOrder != "bgr" ||
        manifest.orientation != "applyExif" ||
        manifest.alphaComposite != "white" || manifest.fit != "containSquare" ||
        manifest.padding != "center" || manifest.resize != "bicubic" ||
        preprocess.isMember("rescale") || preprocess.isMember("mean") ||
        preprocess.isMember("std")) {
      throw std::invalid_argument("model manifest preprocessing is unsupported");
    }
  } else if (manifest.preprocessVersion == 2) {
    if (manifest.orientation != "applyExif" || manifest.alphaComposite != "white" ||
        !((manifest.fit == "containSquare" && manifest.padding == "center" &&
           manifest.resize == "bicubic") ||
          (manifest.fit == "centerCrop" && manifest.padding == "none" &&
           manifest.resize == "bicubic") ||
          (manifest.fit == "stretch" && manifest.padding == "none" &&
           (manifest.resize == "bicubic" || manifest.resize == "bilinear")))) {
      throw std::invalid_argument("model manifest preprocessing is unsupported");
    }
    manifest.rescale = 1.0F / 255.0F;
    if (preprocess.isMember("rescale")) {
      if (!preprocess["rescale"].isNumeric()) {
        throw std::invalid_argument("preprocess.rescale must be numeric");
      }
      const float r = static_cast<float>(preprocess["rescale"].asDouble());
      if (!std::isfinite(r) || r <= 0.0F) {
        throw std::invalid_argument("preprocess.rescale must be finite and positive");
      }
      manifest.rescale = r;
    }
    if (preprocess.isMember("mean")) {
      manifest.mean = floatTripleField(preprocess, "mean", "preprocess", false);
    } else {
      manifest.mean = std::array<float, 3>{0.5F, 0.5F, 0.5F};
    }
    if (preprocess.isMember("std")) {
      manifest.std = floatTripleField(preprocess, "std", "preprocess", true);
    } else {
      manifest.std = std::array<float, 3>{0.5F, 0.5F, 0.5F};
    }
  } else {
    throw std::invalid_argument("model manifest preprocessing is unsupported");
  }

  if (root.isMember("output")) {
    const Json::Value& output = root["output"];
    requireMembers(output, {"activation"}, "output");
    manifest.outputActivation = stringField(output, "activation", "output");
    if (manifest.outputActivation != "none" && manifest.outputActivation != "sigmoid") {
      throw std::invalid_argument("model manifest output.activation is unsupported");
    }
  }

  const Json::Value& categories = root["categories"];
  requireMembers(categories, {"0", "4", "9"}, "categories");
  manifest.general = categoryPolicy(categories, "0", true);
  manifest.character = categoryPolicy(categories, "4", true);
  manifest.rating = categoryPolicy(categories, "9", false);
  if (manifest.general.selection != "topConfidence" ||
      manifest.character.selection != "topConfidence" ||
      manifest.rating.selection != "argmax") {
    throw std::invalid_argument("model manifest category selection is unsupported");
  }

  const std::filesystem::path directory = manifestPath.parent_path();
  if (directory.parent_path().filename() != manifest.modelId) {
    throw std::invalid_argument("model manifest ID does not match its directory");
  }
  InferenceModelConfig config;
  config.modelId = manifest.modelId;
  config.semanticModelPath = resolveContained(
      directory, manifest.semanticModelRelativePath, "semantic model path");
  config.sourceArtifactPath = resolveContained(
      directory, manifest.sourceArtifactRelativePath, "source artifact path");
  config.vocabularyPath = resolveContained(
      directory, manifest.vocabularyRelativePath, "vocabulary path");
  config.preprocessVersion = manifest.preprocessVersion;
  config.expectedInput = manifest.input;
  config.backendPreference = std::move(backendPreference);
  InferenceModelPackage modelPackage = loadInferenceModelPackage(std::move(config));
  if (modelPackage.identity.semanticModelSha256 != manifest.semanticModelRevision ||
      modelPackage.identity.sourceArtifactSha256 != manifest.artifactRevision ||
      modelPackage.identity.vocabularySha256 != manifest.vocabularyRevision) {
    throw std::runtime_error("model manifest content revision does not match its files");
  }
  if (modelPackage.vocabulary.size() != manifest.tagCount) {
    throw std::runtime_error("model manifest tagCount does not match vocabulary");
  }
  return {std::move(manifest), std::move(modelPackage)};
}

InferenceModelPackage loadInferenceModelPackage(InferenceModelConfig config) {
  validateConfig(config);
  const std::string semanticSha256 = sha256File(config.semanticModelPath);
  const std::string sourceArtifactSha256 =
      config.sourceArtifactPath == config.semanticModelPath
          ? semanticSha256
          : sha256File(config.sourceArtifactPath);
  InferenceModelIdentity identity{
      config.modelId,
      semanticSha256,
      sourceArtifactSha256,
      sha256File(config.vocabularyPath),
      config.preprocessVersion,
  };
  TagVocabulary vocabulary =
      TagVocabulary::loadSelectedTagsCsv(config.vocabularyPath);
  return {std::move(config), std::move(identity), std::move(vocabulary)};
}

InferenceRuntime createInferenceRuntime(InferenceModelPackage modelPackage,
                                        const EngineRegistry& registry) {
  SelectedInferenceEngine selected =
      registry.create(modelPackage.config.backendPreference);
  const ModelInfo& info = selected.engine->modelInfo();
  if (info.modelId != modelPackage.identity.modelId) {
    throw std::runtime_error("selected engine model ID does not match model package");
  }
  if (info.outputCount != modelPackage.vocabulary.size()) {
    throw std::runtime_error(
        "selected engine output dimension does not match vocabulary");
  }
  if (modelPackage.config.expectedInput &&
      info.input != *modelPackage.config.expectedInput) {
    throw std::runtime_error(
        "selected engine input tensor does not match model package");
  }
  return {std::move(modelPackage), std::move(selected)};
}

}  // namespace tagger::inference
