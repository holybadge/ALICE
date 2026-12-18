#include "tagger/service/desktop_image_import.hpp"

#include <chrono>
#include <future>
#include <stdexcept>
#include <thread>

#include "tagger/core/portable_path.hpp"
#include "tagger/core/uuid.hpp"
#include "tagger/service/aigc_metadata.hpp"
#include "tagger/service/image_color_analysis.hpp"

namespace tagger::service {
namespace {

struct SourceIdentity {
  std::filesystem::path path;
  std::uint64_t size;
  std::filesystem::file_time_type modifiedTime;
  bool operator==(const SourceIdentity&) const = default;
};

void requireSourceAccess(const std::error_code& error, std::string_view message) {
  if (!error) return;
  const auto condition = error.default_error_condition();
  if (condition == std::make_error_condition(std::errc::no_such_file_or_directory) ||
      condition == std::make_error_condition(std::errc::not_a_directory)) {
    throw inference::ImageDecodeError(inference::DecodeErrorCode::fileNotFound,
                                      "image file was not found");
  }
  throw std::invalid_argument(std::string(message));
}

SourceIdentity sourceIdentity(const std::filesystem::path& rawPath) {
  if (!rawPath.is_absolute()) {
    throw std::invalid_argument("image path must be absolute");
  }
  std::error_code error;
  const auto status = std::filesystem::symlink_status(core::pathForFilesystem(rawPath), error);
  if (error.default_error_condition() ==
          std::make_error_condition(std::errc::no_such_file_or_directory) ||
      error.default_error_condition() ==
          std::make_error_condition(std::errc::not_a_directory)) {
    throw inference::ImageDecodeError(inference::DecodeErrorCode::fileNotFound,
                                      "image file was not found");
  }
  if (error || !std::filesystem::is_regular_file(status) ||
      std::filesystem::is_symlink(status)) {
    throw std::invalid_argument(
        "image path must identify a regular non-symlink file");
  }
  const std::filesystem::path path =
      std::filesystem::weakly_canonical(core::pathForFilesystem(rawPath), error);
  if (error || !path.is_absolute()) {
    throw std::invalid_argument("image path could not be normalized");
  }
  const auto ioPath = core::pathForFilesystem(path);
  const auto size = std::filesystem::file_size(ioPath, error);
  requireSourceAccess(error, "image file size could not be read");
  const auto modified = std::filesystem::last_write_time(ioPath, error);
  requireSourceAccess(error, "image modification time could not be read");
  return {path, size, modified};
}

bool sourceMatches(const PreparedDesktopImage& image) {
  const auto current = sourceIdentity(image.sourcePath);
  return current.path == image.asset.normalizedPath &&
         current.size == image.asset.fileSize &&
         current.modifiedTime == image.sourceModifiedTime;
}

std::string preparationFailureCode(const std::exception& error) {
  if (const auto* decode = dynamic_cast<const inference::ImageDecodeError*>(&error)) {
    switch (decode->code()) {
      case inference::DecodeErrorCode::fileNotFound: return "file_not_found";
      case inference::DecodeErrorCode::fileTooLarge: return "file_too_large";
      case inference::DecodeErrorCode::unsupportedFormat: return "unsupported_format";
      case inference::DecodeErrorCode::invalidHeader: return "invalid_image_header";
      case inference::DecodeErrorCode::dimensionLimitExceeded: return "dimension_limit_exceeded";
      case inference::DecodeErrorCode::pixelLimitExceeded: return "pixel_limit_exceeded";
      case inference::DecodeErrorCode::memoryLimitExceeded: return "memory_limit_exceeded";
      case inference::DecodeErrorCode::decodeFailed: return "image_decode_failed";
    }
  }
  if (dynamic_cast<const std::invalid_argument*>(&error)) return "invalid_source_file";
  return "image_prepare_failed";
}

}  // namespace

std::vector<std::optional<PreparedDesktopImage>> findReusableDesktopImages(
    catalog::CatalogDatabase& database,
    const std::vector<std::filesystem::path>& paths,
    std::int64_t importedAt) {
  std::vector<std::optional<PreparedDesktopImage>> result(paths.size());
  std::vector<std::filesystem::path> normalizedPaths;
  std::vector<SourceIdentity> identities;
  std::vector<std::size_t> indices;
  for (std::size_t index = 0; index < paths.size(); ++index) {
    try {
      auto identity = sourceIdentity(paths[index]);
      normalizedPaths.push_back(identity.path);
      identities.push_back(std::move(identity));
      indices.push_back(index);
    } catch (const std::exception&) {
      // The normal preparation path preserves the public per-file error code.
    }
  }
  const auto snapshots = database.findReusableDesktopImages(normalizedPaths);
  for (std::size_t index = 0; index < snapshots.size(); ++index) {
    if (!snapshots[index]) continue;
    const auto& snapshot = *snapshots[index];
    const auto& identity = identities[index];
    if (snapshot.fileSize != identity.size || snapshot.modifiedAt !=
        core::fileTimeToUnixMilliseconds(identity.modifiedTime) ||
        snapshot.sourceAnalysisIdentity != catalog::desktopImageAnalysisSourceIdentity(
            identity.size, identity.modifiedTime)) continue;
    PreparedDesktopImage image;
    image.asset.imageUuid = snapshot.imageUuid;
    image.asset.assetUuid = snapshot.assetUuid;
    image.asset.normalizedPath = identity.path;
    image.asset.providerAssetId = core::pathToPortableUtf8(identity.path);
    image.asset.fileSize = identity.size;
    image.asset.modifiedAt = snapshot.modifiedAt;
    image.asset.width = snapshot.width;
    image.asset.height = snapshot.height;
    image.asset.importedAt = importedAt;
    image.asset.reuseSnapshot = snapshot;
    image.asset.sourceAnalysisIdentity = snapshot.sourceAnalysisIdentity;
    image.displayName = snapshot.displayName;
    image.width = snapshot.width;
    image.height = snapshot.height;
    image.sourcePath = paths[indices[index]];
    image.sourceModifiedTime = identity.modifiedTime;
    result[indices[index]] = std::move(image);
  }
  return result;
}

std::vector<std::optional<PreparedDesktopImage>> prepareDesktopImages(
    const inference::ImageDecoder& imageDecoder,
    const std::vector<std::filesystem::path>& paths,
    std::vector<std::optional<PreparedDesktopImage>> reusable,
    std::int64_t importedAt,
    std::vector<std::string>* failureCodes,
    std::function<bool()> shouldContinue) {
  if (paths.size() != reusable.size()) {
    throw std::invalid_argument("desktop image preparation inputs have different sizes");
  }
  if (failureCodes && failureCodes->size() != paths.size()) {
    throw std::invalid_argument("desktop image preparation failure codes have wrong size");
  }
  constexpr std::size_t kPreparationConcurrency = 4;
  using Future = std::future<std::optional<PreparedDesktopImage>>;
  struct Pending {
    std::size_t index;
    Future future;
  };
  std::vector<std::optional<PreparedDesktopImage>> results(paths.size());
  std::vector<Pending> pending;
  pending.reserve(kPreparationConcurrency);
  std::size_t next = 0;
  bool stopped = false;
  const auto launch = [&](std::size_t index) {
    const auto policy = reusable[index] ? std::launch::deferred : std::launch::async;
    pending.push_back(Pending{
        index,
        std::async(policy, [&imageDecoder, path = paths[index],
                            cached = std::move(reusable[index]), importedAt,
                            failureCodes, index]() mutable
            -> std::optional<PreparedDesktopImage> {
          try {
            if (cached) return std::move(cached);
            return prepareDesktopImage(imageDecoder, path, importedAt);
          } catch (const inference::ImageDecodeError& error) {
            if (failureCodes) {
              switch (error.code()) {
                case inference::DecodeErrorCode::fileNotFound:
                  (*failureCodes)[index] = "file_not_found";
                  break;
                case inference::DecodeErrorCode::fileTooLarge:
                  (*failureCodes)[index] = "file_too_large";
                  break;
                case inference::DecodeErrorCode::unsupportedFormat:
                  (*failureCodes)[index] = "unsupported_format";
                  break;
                case inference::DecodeErrorCode::invalidHeader:
                  (*failureCodes)[index] = "invalid_image_header";
                  break;
                case inference::DecodeErrorCode::dimensionLimitExceeded:
                  (*failureCodes)[index] = "dimension_limit_exceeded";
                  break;
                case inference::DecodeErrorCode::pixelLimitExceeded:
                  (*failureCodes)[index] = "pixel_limit_exceeded";
                  break;
                case inference::DecodeErrorCode::memoryLimitExceeded:
                  (*failureCodes)[index] = "memory_limit_exceeded";
                  break;
                case inference::DecodeErrorCode::decodeFailed:
                  (*failureCodes)[index] = "image_decode_failed";
                  break;
              }
            }
          } catch (const std::invalid_argument&) {
            if (failureCodes) (*failureCodes)[index] = "invalid_source_file";
          } catch (const std::exception&) {
            if (failureCodes) (*failureCodes)[index] = "image_prepare_failed";
          }
          return std::nullopt;
        })});
  };
  while (next < paths.size() || !pending.empty()) {
    while (next < paths.size() && pending.size() < kPreparationConcurrency) {
      if (shouldContinue && !shouldContinue()) {
        stopped = true;
        break;
      }
      launch(next++);
    }
    if (pending.empty() && stopped) break;
    std::size_t ready = pending.size();
    while (ready == pending.size()) {
      for (std::size_t index = 0; index < pending.size(); ++index) {
        const auto status = pending[index].future.wait_for(std::chrono::milliseconds(0));
        if (status == std::future_status::ready ||
            status == std::future_status::deferred) {
          ready = index;
          break;
        }
      }
      if (ready == pending.size()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    auto& task = pending[ready];
    results[task.index] = task.future.get();
    pending.erase(pending.begin() + static_cast<std::ptrdiff_t>(ready));
    if (shouldContinue && !shouldContinue()) stopped = true;
  }
  return results;
}

PreparedDesktopImage prepareDesktopImage(
    const inference::ImageDecoder& imageDecoder,
    const std::filesystem::path& rawPath,
    std::int64_t importedAt) {
  const auto source = sourceIdentity(rawPath);
  const auto& path = source.path;

  auto decodedFile = imageDecoder.decodeFirstFrameWithMetadata(path);
  const auto& inspected = decodedFile.inspected;
  const auto& decoded = decodedFile.image;
  if (decoded.width != inspected.header.width ||
      decoded.height != inspected.header.height) {
    const bool rotated = inspected.header.exifOrientation >= 5;
    if (!rotated || decoded.width != inspected.header.height ||
        decoded.height != inspected.header.width) {
      throw std::runtime_error("decoded image dimensions are inconsistent");
    }
  }

  catalog::NewImageAsset image;
  image.imageUuid = core::generateUuidV7();
  image.assetUuid = core::generateUuidV7();
  image.providerAssetId = core::pathToPortableUtf8(path);
  image.normalizedPath = path;
  image.displayName = core::pathToPortableUtf8(path.filename());
  image.normalizedName = core::asciiFoldForLookup(image.displayName);
  if (path.has_extension()) {
    image.extension = core::asciiFoldForLookup(
        core::pathToPortableUtf8(path.extension()).substr(1));
  }
  switch (inspected.header.format) {
    case inference::ImageFormat::jpeg:
      image.mimeType = "image/jpeg";
      break;
    case inference::ImageFormat::png:
      image.mimeType = "image/png";
      break;
    case inference::ImageFormat::gif:
      image.mimeType = "image/gif";
      break;
    case inference::ImageFormat::webp:
      image.mimeType = "image/webp";
      break;
  }
  image.fileSize = inspected.fileBytes;
  image.width = decoded.width;
  image.height = decoded.height;
  image.modifiedAt = core::fileTimeToUnixMilliseconds(source.modifiedTime);
  image.orientation = inspected.header.exifOrientation;
  image.hasAlpha = decoded.pixelFormat == inference::PixelFormat::bgra8;
  image.animated = inspected.header.animated;
  applyImageColorAnalysis(decoded, image);
  image.importedAt = importedAt;
  if (image.fileSize != source.size || sourceIdentity(rawPath) != source) {
    throw inference::ImageDecodeError(inference::DecodeErrorCode::decodeFailed,
                                      "image source changed during preparation");
  }
  image.sourceAnalysisIdentity = catalog::desktopImageAnalysisSourceIdentity(
      source.size, source.modifiedTime);

  PreparedDesktopImage result;
  result.displayName = image.displayName;
  result.width = decoded.width;
  result.height = decoded.height;
  result.asset = std::move(image);
  result.sourcePath = rawPath;
  result.sourceModifiedTime = source.modifiedTime;
  return result;
}

DesktopImageImport persistPreparedDesktopImage(
    catalog::CatalogDatabase& database,
    const inference::ImageDecoder& imageDecoder,
    PreparedDesktopImage image,
    std::optional<std::string_view> collectionId) {
  DesktopImageImport result;
  if (!sourceMatches(image)) {
    image = prepareDesktopImage(imageDecoder, image.sourcePath, image.asset.importedAt);
  }
  try {
    result.persisted = database.importDesktopImageAsset(image.asset, collectionId);
  } catch (const catalog::DesktopImageReuseInvalidated&) {
    // A deleted record must be recreated from current pixels, never from a token.
    image = prepareDesktopImage(imageDecoder, image.sourcePath, image.asset.importedAt);
    result.persisted = database.importDesktopImageAsset(image.asset, collectionId);
  }
  if (result.persisted.created || image.asset.sourceAnalysisIdentity) {
    try {
      if (auto meta = extractAigcMetadataFromFile(
              image.sourcePath, result.persisted.imageUuid,
              image.asset.importedAt)) {
        database.upsertImageGenerationMetadata(*meta);
      }
    } catch (const std::exception&) {
      // Malformed optional AIGC chunks must never abort image import.
    }
  }
  result.displayName = std::move(image.displayName);
  result.width = image.width;
  result.height = image.height;
  return result;
}

std::vector<std::optional<DesktopImageImport>> persistPreparedDesktopImages(
    catalog::CatalogDatabase& database,
    const inference::ImageDecoder& imageDecoder,
    std::vector<std::optional<PreparedDesktopImage>> images,
    std::optional<std::string_view> collectionId,
    std::vector<std::string>* failureCodes) {
  std::vector<std::optional<DesktopImageImport>> results(images.size());
  std::vector<std::size_t> readyIndices;
  std::vector<catalog::NewImageAsset> assets;
  readyIndices.reserve(images.size());
  assets.reserve(images.size());
  for (std::size_t index = 0; index < images.size(); ++index) {
    if (!images[index]) continue;
    try {
      if (!sourceMatches(*images[index])) {
        images[index] = prepareDesktopImage(imageDecoder, images[index]->sourcePath,
                                            images[index]->asset.importedAt);
      }
    } catch (const std::exception& error) {
      if (failureCodes) (*failureCodes)[index] = preparationFailureCode(error);
      images[index] = std::nullopt;
      continue;
    }
    readyIndices.push_back(index);
    assets.push_back(images[index]->asset);
  }
  if (assets.empty()) return results;

  try {
    auto persisted = database.importDesktopImageAssets(assets, collectionId);
    for (std::size_t index = 0; index < persisted.size(); ++index) {
      auto& prepared = *images[readyIndices[index]];
      if (persisted[index].created || prepared.asset.sourceAnalysisIdentity) {
        try {
          if (auto meta = extractAigcMetadataFromFile(
                  prepared.sourcePath, persisted[index].imageUuid,
                  prepared.asset.importedAt)) {
            database.upsertImageGenerationMetadata(*meta);
          }
        } catch (const std::exception&) {
          // Malformed optional AIGC chunks must never abort batch import.
        }
      }
      results[readyIndices[index]] = DesktopImageImport{
          std::move(persisted[index]), std::move(prepared.displayName),
          prepared.width, prepared.height};
    }
    return results;
  } catch (const std::exception&) {
    // Preserve per-file failure isolation when an uncommon database conflict
    // prevents the fast-path transaction from committing.
  }

  for (const std::size_t index : readyIndices) {
    try {
      results[index] = persistPreparedDesktopImage(
          database, imageDecoder, std::move(*images[index]), collectionId);
    } catch (const inference::ImageDecodeError& error) {
      if (failureCodes) (*failureCodes)[index] = preparationFailureCode(error);
    } catch (const std::invalid_argument& error) {
      if (failureCodes) (*failureCodes)[index] = preparationFailureCode(error);
    } catch (const std::exception&) {
      results[index] = std::nullopt;
    }
  }
  return results;
}

DesktopImageImport importDesktopImage(
    catalog::CatalogDatabase& database,
    const inference::ImageDecoder& imageDecoder,
    const std::filesystem::path& rawPath,
    std::optional<std::string_view> collectionId,
    std::int64_t importedAt) {
  auto reusable = findReusableDesktopImages(database, {rawPath}, importedAt);
  return persistPreparedDesktopImage(
      database, imageDecoder,
      reusable.front() ? std::move(*reusable.front())
                       : prepareDesktopImage(imageDecoder, rawPath, importedAt),
      collectionId);
}

}  // namespace tagger::service
