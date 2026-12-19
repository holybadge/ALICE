#include "catalog_database_internal.hpp"

#include "tagger/core/portable_path.hpp"
#include "tagger/core/uuid.hpp"

#include <json/json.h>
#include <sqlite3.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace tagger::catalog {
using namespace detail;

std::int64_t CatalogDatabase::addDesktopImageAsset(
    const NewImageAsset& image,
    std::optional<std::string_view> collectionUuid) {
  if (collectionUuid) requireUuid(*collectionUuid, "collection UUID");
  Transaction transaction(connection_.get());
  const std::optional<std::int64_t> collectionId = collectionUuid
      ? std::optional<std::int64_t>(
            requireId(connection_.get(), "collections", *collectionUuid))
      : std::nullopt;
  const std::int64_t imageId =
      addDesktopImageAssetUncommitted(image, collectionId);
  transaction.commit();
  return imageId;
}

std::int64_t CatalogDatabase::addDesktopImageAssetUncommitted(
    const NewImageAsset& image,
    std::optional<std::int64_t> collectionId) {
  if (image.reuseSnapshot) throw DesktopImageReuseInvalidated();
  requireUuid(image.imageUuid, "image UUID");
  requireUuid(image.assetUuid, "asset UUID");
  if (image.providerAssetId.empty() || image.normalizedPath.empty() ||
      image.displayName.empty() || image.normalizedName.empty()) {
    throw std::invalid_argument("desktop image asset fields must not be empty");
  }
  if ((image.width && *image.width == 0) ||
      (image.height && *image.height == 0)) {
    throw std::invalid_argument("image dimensions must be positive");
  }

  Statement insertImage(
      connection_.get(),
      "INSERT INTO images(uuid,mime_type,file_size,width,height,modified_at,"
      "orientation,has_alpha,frame_count,primary_oklab_l,primary_oklab_a,"
      "primary_oklab_b,hue,saturation,lightness,color_bucket,transparent_ratio,"
      "analysis_version,imported_at,updated_at) "
      "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?) RETURNING id");
  insertImage.bindText(1, image.imageUuid);
  if (image.mimeType) insertImage.bindText(2, *image.mimeType);
  else insertImage.bindNull(2);
  bindOptionalInteger(insertImage, 3, image.fileSize, "file size");
  if (image.width) insertImage.bindInteger(4, *image.width);
  else insertImage.bindNull(4);
  if (image.height) insertImage.bindInteger(5, *image.height);
  else insertImage.bindNull(5);
  if (image.modifiedAt) insertImage.bindInteger(6, *image.modifiedAt);
  else insertImage.bindNull(6);
  insertImage.bindInteger(7, image.orientation);
  insertImage.bindInteger(8, image.hasAlpha ? 1 : 0);
  insertImage.bindInteger(9, image.animated ? 2 : 1);
  if (image.primaryOklabL) insertImage.bindReal(10, *image.primaryOklabL); else insertImage.bindNull(10);
  if (image.primaryOklabA) insertImage.bindReal(11, *image.primaryOklabA); else insertImage.bindNull(11);
  if (image.primaryOklabB) insertImage.bindReal(12, *image.primaryOklabB); else insertImage.bindNull(12);
  if (image.hue) insertImage.bindReal(13, *image.hue); else insertImage.bindNull(13);
  if (image.saturation) insertImage.bindReal(14, *image.saturation); else insertImage.bindNull(14);
  if (image.lightness) insertImage.bindReal(15, *image.lightness); else insertImage.bindNull(15);
  if (image.colorBucket) insertImage.bindInteger(16, *image.colorBucket); else insertImage.bindNull(16);
  if (image.transparentRatio) insertImage.bindReal(17, *image.transparentRatio); else insertImage.bindNull(17);
  insertImage.bindInteger(18, kDesktopImageAnalysisVersion);
  insertImage.bindInteger(19, image.importedAt);
  insertImage.bindInteger(20, image.importedAt);
  if (insertImage.step() != SQLITE_ROW) fail(connection_.get(), "failed to create image");
  const std::int64_t imageId = sqlite3_column_int64(insertImage.get(), 0);
  if (insertImage.step() != SQLITE_DONE) {
    fail(connection_.get(), "failed to finish image creation");
  }

  Statement insertAsset(
      connection_.get(),
      "INSERT INTO image_assets(uuid,image_id,provider,provider_asset_id,"
      "normalized_path,display_name,normalized_name,extension,created_at,updated_at,file_identity) "
      "VALUES(?,?,'desktop_path',?,?,?,?,?,?,?,?)");
  insertAsset.bindText(1, image.assetUuid);
  insertAsset.bindInteger(2, imageId);
  insertAsset.bindText(3, image.providerAssetId);
  insertAsset.bindText(4, core::pathToPortableUtf8(image.normalizedPath));
  insertAsset.bindText(5, image.displayName);
  insertAsset.bindText(6, image.normalizedName);
  if (image.extension) insertAsset.bindText(7, *image.extension);
  else insertAsset.bindNull(7);
  insertAsset.bindInteger(8, image.importedAt);
  insertAsset.bindInteger(9, image.importedAt);
  if (image.sourceAnalysisIdentity) insertAsset.bindText(10, *image.sourceAnalysisIdentity);
  else insertAsset.bindNull(10);
  if (insertAsset.step() != SQLITE_DONE) fail(connection_.get(), "failed to create image asset");

  if (!image.dominantColors.empty()) {
    Statement swatch(
        connection_.get(),
        "INSERT INTO image_color_swatches(image_id,rank,weight,oklab_l,"
        "oklab_a,oklab_b,color_bucket,rgb) VALUES(?,?,?,?,?,?,?,?)");
    for (const ColorSwatch& color : image.dominantColors) {
      swatch.reset();
      swatch.bindInteger(1, imageId);
      swatch.bindInteger(2, color.rank);
      swatch.bindReal(3, color.weight);
      swatch.bindReal(4, color.oklabL);
      swatch.bindReal(5, color.oklabA);
      swatch.bindReal(6, color.oklabB);
      if (color.colorBucket) swatch.bindInteger(7, *color.colorBucket);
      else swatch.bindNull(7);
      swatch.bindInteger(8, static_cast<std::int64_t>(color.rgb));
      if (swatch.step() != SQLITE_DONE) {
        fail(connection_.get(), "failed to create image color swatch");
      }
    }
  }

  if (collectionId) {
    Statement membership(connection_.get(),
                         "INSERT INTO collection_images(collection_id,image_id,added_at) "
                         "VALUES(?,?,?)");
    membership.bindInteger(1, *collectionId);
    membership.bindInteger(2, imageId);
    membership.bindInteger(3, image.importedAt);
    if (membership.step() != SQLITE_DONE) fail(connection_.get(), "failed to add image to collection");
  }
  return imageId;
}

DesktopImageImportResult CatalogDatabase::importDesktopImageAsset(
    const NewImageAsset& image,
    std::optional<std::string_view> collectionUuid) {
  return importDesktopImageAssets({image}, collectionUuid).front();
}

std::string desktopImageAnalysisSourceIdentity(
    std::uint64_t size, std::filesystem::file_time_type modified) {
#if defined(_WIN32)
  constexpr std::string_view clock = "windows-file-clock";
#elif defined(__GLIBCXX__)
  constexpr std::string_view clock = "libstdcxx-file-clock";
#elif defined(_LIBCPP_VERSION)
  constexpr std::string_view clock = "libcxx-file-clock";
#else
  constexpr std::string_view clock = "native-file-clock";
#endif
  using Period = std::filesystem::file_time_type::duration::period;
  // libc++ may use a 128-bit clock representation without a to_string overload.
  // Extract signed remainders so even its minimum value needs no overflowing negation.
  auto count = modified.time_since_epoch().count();
  const bool negative = count < 0;
  std::string ticks;
  do {
    auto digit = count % 10;
    if (digit < 0) digit = -digit;
    ticks.push_back(static_cast<char>('0' + digit));
    count /= 10;
  } while (count != 0);
  if (negative) ticks.push_back('-');
  std::ranges::reverse(ticks);
  return "alice:desktop-import:color-v" + std::to_string(kDesktopImageColorAnalysisVersion) +
      // v1 imports may predate generation-metadata extraction; prepare them again once.
      ":source-v2:" + std::string(clock) + ":" + std::to_string(Period::num) +
      "/" + std::to_string(Period::den) + ":" + std::to_string(size) + ":" +
      ticks;
}

std::vector<std::optional<DesktopImageReuseSnapshot>>
CatalogDatabase::findReusableDesktopImages(
    const std::vector<std::filesystem::path>& normalizedPaths) const {
  std::vector<std::optional<DesktopImageReuseSnapshot>> result(normalizedPaths.size());
  if (normalizedPaths.empty()) return result;
  if (normalizedPaths.size() > 32) {
    throw std::invalid_argument("desktop image reuse batch must not exceed 32 items");
  }
  // Conservatively require a material palette as well as current provenance.
  // Fully transparent images keep their normal complete preparation path.
  std::string sql =
      "SELECT i.id,i.uuid,ia.uuid,ia.normalized_path,i.file_size,i.modified_at,"
      "i.updated_at,ia.updated_at,ia.display_name,i.width,i.height,ia.file_identity "
      "FROM image_assets ia JOIN images i ON i.id=ia.image_id "
      "WHERE ia.provider='desktop_path' AND ia.availability='available' "
      "AND i.availability='available' AND ia.file_identity LIKE ? "
      "AND ia.provider_asset_id=ia.normalized_path AND ia.display_name<>'' "
      "AND i.mime_type IN ('image/jpeg','image/png','image/gif','image/webp') "
      "AND i.file_size>0 AND i.modified_at IS NOT NULL "
      "AND i.width>0 AND i.height>0 AND i.orientation BETWEEN 1 AND 8 "
      "AND i.primary_oklab_l IS NOT NULL AND i.primary_oklab_a IS NOT NULL "
      "AND i.primary_oklab_b IS NOT NULL AND i.hue IS NOT NULL "
      "AND i.saturation IS NOT NULL AND i.lightness IS NOT NULL "
      "AND i.color_bucket BETWEEN 0 AND 12 AND i.transparent_ratio IS NOT NULL "
      "AND EXISTS(SELECT 1 FROM image_color_swatches cs WHERE cs.image_id=i.id "
      "AND cs.rank=0 AND cs.weight>0 AND cs.color_bucket BETWEEN 0 AND 12 "
      "AND cs.oklab_l=i.primary_oklab_l AND cs.oklab_a=i.primary_oklab_a "
      "AND cs.oklab_b=i.primary_oklab_b AND cs.color_bucket=i.color_bucket) "
      "AND NOT EXISTS(SELECT 1 FROM image_color_swatches cs WHERE cs.image_id=i.id "
      "AND (cs.color_bucket IS NULL OR cs.color_bucket NOT BETWEEN 0 AND 12 "
      "OR cs.weight<=0 OR cs.weight>1)) AND ia.provider_asset_id IN (";
  for (std::size_t index = 0; index < normalizedPaths.size(); ++index) {
    if (index) sql += ',';
    sql += '?';
  }
  sql += ')';
  Statement query(connection_.get(), sql.c_str());
  query.bindText(1, "alice:desktop-import:color-v" +
                       std::to_string(kDesktopImageColorAnalysisVersion) + ":source-v2:%");
  std::unordered_map<std::string, std::vector<std::size_t>> indices;
  for (std::size_t index = 0; index < normalizedPaths.size(); ++index) {
    const auto key = core::pathToPortableUtf8(normalizedPaths[index]);
    query.bindText(static_cast<int>(index + 2), key);
    indices[key].push_back(index);
  }
  while (query.step() == SQLITE_ROW) {
    DesktopImageReuseSnapshot snapshot;
    snapshot.imageId = sqlite3_column_int64(query.get(), 0);
    snapshot.imageUuid = columnText(query.get(), 1);
    snapshot.assetUuid = columnText(query.get(), 2);
    const std::string path(columnText(query.get(), 3));
    snapshot.normalizedPath = core::pathFromPortableUtf8(path);
    snapshot.fileSize = static_cast<std::uint64_t>(sqlite3_column_int64(query.get(), 4));
    snapshot.modifiedAt = sqlite3_column_int64(query.get(), 5);
    snapshot.imageUpdatedAt = sqlite3_column_int64(query.get(), 6);
    snapshot.assetUpdatedAt = sqlite3_column_int64(query.get(), 7);
    snapshot.displayName = columnText(query.get(), 8);
    snapshot.width = static_cast<std::uint32_t>(sqlite3_column_int64(query.get(), 9));
    snapshot.height = static_cast<std::uint32_t>(sqlite3_column_int64(query.get(), 10));
    snapshot.sourceAnalysisIdentity = columnText(query.get(), 11);
    for (const auto index : indices.at(path)) result[index] = snapshot;
  }
  return result;
}

std::vector<DesktopImageImportResult>
CatalogDatabase::importDesktopImageAssets(
    const std::vector<NewImageAsset>& images,
    std::optional<std::string_view> collectionUuid) {
  if (images.empty()) {
    throw std::invalid_argument("desktop image import batch must not be empty");
  }
  if (images.size() > 32) {
    throw std::invalid_argument(
        "desktop image import batch must not exceed 32 items");
  }
  if (collectionUuid) requireUuid(*collectionUuid, "collection UUID");
  for (const auto& image : images) {
    if (!image.normalizedPath.is_absolute()) {
      throw std::invalid_argument("desktop image path must be absolute");
    }
    if (image.orientation < 1 || image.orientation > 8) {
      throw std::invalid_argument("image orientation must be between 1 and 8");
    }
  }

  Transaction transaction(connection_.get());
  const std::optional<std::int64_t> collectionId = collectionUuid
      ? std::optional<std::int64_t>(
            requireId(connection_.get(), "collections", *collectionUuid))
      : std::nullopt;
  std::vector<std::filesystem::path> reusePaths;
  for (const auto& image : images) {
    if (image.reuseSnapshot) reusePaths.push_back(image.normalizedPath);
  }
  const auto reuseSnapshots = findReusableDesktopImages(reusePaths);
  std::size_t reuseIndex = 0;
  std::unordered_set<std::string> refreshedPaths;
  bool embeddingsInvalidated = false;
  std::vector<DesktopImageImportResult> results;
  results.reserve(images.size());
  for (const auto& image : images) {
    // Verify after acquiring the SQLite write lock, including fully decoded work
    // that may have waited behind another writer. Old pixels must not be stamped
    // with the identity of a replacement file.
    if (image.sourceAnalysisIdentity) {
      std::error_code sourceError;
      const auto ioPath = core::pathForFilesystem(image.normalizedPath);
      const auto status = std::filesystem::symlink_status(ioPath, sourceError);
      if (sourceError || !std::filesystem::is_regular_file(status) ||
          std::filesystem::is_symlink(status)) throw DesktopImageReuseInvalidated();
      const auto size = std::filesystem::file_size(ioPath, sourceError);
      if (sourceError || size != image.fileSize) throw DesktopImageReuseInvalidated();
      const auto modified = std::filesystem::last_write_time(ioPath, sourceError);
      if (sourceError || core::fileTimeToUnixMilliseconds(modified) != image.modifiedAt ||
          desktopImageAnalysisSourceIdentity(size, modified) != *image.sourceAnalysisIdentity) {
        throw DesktopImageReuseInvalidated();
      }
    }
    if (image.reuseSnapshot) {
      const auto& current = reuseSnapshots[reuseIndex++];
      const auto& expected = *image.reuseSnapshot;
      if (!current || refreshedPaths.contains(image.providerAssetId) ||
          *current != expected || image.imageUuid != current->imageUuid ||
          image.assetUuid != current->assetUuid ||
          image.providerAssetId != core::pathToPortableUtf8(current->normalizedPath) ||
          image.normalizedPath != current->normalizedPath ||
          image.fileSize != current->fileSize || image.modifiedAt != current->modifiedAt ||
          image.width != current->width || image.height != current->height ||
          image.sourceAnalysisIdentity != current->sourceAnalysisIdentity) {
        throw DesktopImageReuseInvalidated();
      }
      DesktopImageImportResult result;
      result.imageId = current->imageId;
      result.imageUuid = current->imageUuid;
      if (collectionId) {
        Statement membership(connection_.get(),
            "INSERT OR IGNORE INTO collection_images(collection_id,image_id,added_at) "
            "VALUES(?,?,?)");
        membership.bindInteger(1, *collectionId);
        membership.bindInteger(2, result.imageId);
        membership.bindInteger(3, image.importedAt);
        if (membership.step() != SQLITE_DONE) {
          fail(connection_.get(), "failed to add reused image to collection");
        }
        result.membershipAdded = sqlite3_changes(connection_.get()) == 1;
      }
      results.push_back(std::move(result));
      continue;
    }
    refreshedPaths.insert(image.providerAssetId);
    Statement existing(
        connection_.get(),
        "SELECT i.id,i.uuid,i.file_size,i.modified_at,i.width,i.height,ia.file_identity "
        "FROM image_assets ia JOIN images i "
        "ON i.id=ia.image_id WHERE ia.provider='desktop_path' "
        "AND ia.provider_asset_id=?");
    existing.bindText(1, image.providerAssetId);
    if (existing.step() == SQLITE_ROW) {
      DesktopImageImportResult result;
      result.imageId = sqlite3_column_int64(existing.get(), 0);
      result.imageUuid = std::string(columnText(existing.get(), 1));
      std::optional<std::uint64_t> oldFileSize;
      if (sqlite3_column_type(existing.get(), 2) != SQLITE_NULL) {
        const auto rawSize = sqlite3_column_int64(existing.get(), 2);
        if (rawSize >= 0) oldFileSize = static_cast<std::uint64_t>(rawSize);
      }
      std::optional<std::int64_t> oldModifiedAt;
      if (sqlite3_column_type(existing.get(), 3) != SQLITE_NULL) {
        oldModifiedAt = sqlite3_column_int64(existing.get(), 3);
      }
      std::optional<std::uint32_t> oldWidth;
      if (sqlite3_column_type(existing.get(), 4) != SQLITE_NULL) {
        const auto rawWidth = sqlite3_column_int64(existing.get(), 4);
        if (rawWidth >= 0) oldWidth = static_cast<std::uint32_t>(rawWidth);
      }
      std::optional<std::uint32_t> oldHeight;
      if (sqlite3_column_type(existing.get(), 5) != SQLITE_NULL) {
        const auto rawHeight = sqlite3_column_int64(existing.get(), 5);
        if (rawHeight >= 0) oldHeight = static_cast<std::uint32_t>(rawHeight);
      }
      std::optional<std::string> oldFileIdentity;
      if (sqlite3_column_type(existing.get(), 6) != SQLITE_NULL) {
        oldFileIdentity = std::string(columnText(existing.get(), 6));
      }
      if (existing.step() != SQLITE_DONE) {
        fail(connection_.get(), "duplicate desktop asset identity");
      }
      const bool contentChanged =
          (oldFileIdentity && image.sourceAnalysisIdentity &&
           *oldFileIdentity != *image.sourceAnalysisIdentity) ||
          (oldFileSize != image.fileSize) ||
          (oldModifiedAt != image.modifiedAt) ||
          (oldWidth != image.width) ||
          (oldHeight != image.height);
      Statement refresh(
          connection_.get(),
          "UPDATE images SET mime_type=?,file_size=?,width=?,height=?,modified_at=?,"
          "orientation=?,has_alpha=?,frame_count=?,primary_oklab_l=?,primary_oklab_a=?,"
          "primary_oklab_b=?,hue=?,saturation=?,lightness=?,color_bucket=?,"
          "transparent_ratio=?,analysis_version=?,availability='available',updated_at=? "
          "WHERE id=?");
      if (image.mimeType) refresh.bindText(1, *image.mimeType); else refresh.bindNull(1);
      bindOptionalInteger(refresh, 2, image.fileSize, "file size");
      if (image.width) refresh.bindInteger(3, *image.width); else refresh.bindNull(3);
      if (image.height) refresh.bindInteger(4, *image.height); else refresh.bindNull(4);
      if (image.modifiedAt) refresh.bindInteger(5, *image.modifiedAt); else refresh.bindNull(5);
      refresh.bindInteger(6, image.orientation);
      refresh.bindInteger(7, image.hasAlpha ? 1 : 0);
      refresh.bindInteger(8, image.animated ? 2 : 1);
      if (image.primaryOklabL) refresh.bindReal(9, *image.primaryOklabL); else refresh.bindNull(9);
      if (image.primaryOklabA) refresh.bindReal(10, *image.primaryOklabA); else refresh.bindNull(10);
      if (image.primaryOklabB) refresh.bindReal(11, *image.primaryOklabB); else refresh.bindNull(11);
      if (image.hue) refresh.bindReal(12, *image.hue); else refresh.bindNull(12);
      if (image.saturation) refresh.bindReal(13, *image.saturation); else refresh.bindNull(13);
      if (image.lightness) refresh.bindReal(14, *image.lightness); else refresh.bindNull(14);
      if (image.colorBucket) refresh.bindInteger(15, *image.colorBucket); else refresh.bindNull(15);
      if (image.transparentRatio) refresh.bindReal(16, *image.transparentRatio); else refresh.bindNull(16);
      refresh.bindInteger(17, kDesktopImageAnalysisVersion);
      refresh.bindInteger(18, image.importedAt);
      refresh.bindInteger(19, result.imageId);
      if (refresh.step() != SQLITE_DONE) fail(connection_.get(), "failed to refresh imported image");
      if (contentChanged) {
        // File content at the same path was replaced: invalidate stale derived
        // semantic vectors and fingerprints in the same transaction while
        // preserving user-curated tags, favorites, ratings, notes, and collections.
        Statement clearEmbeddings(
            connection_.get(),
            "DELETE FROM image_embeddings WHERE image_id=?");
        clearEmbeddings.bindInteger(1, result.imageId);
        if (clearEmbeddings.step() != SQLITE_DONE) {
          fail(connection_.get(), "failed to invalidate stale image embeddings");
        }
        if (sqlite3_changes(connection_.get()) > 0) {
          embeddingsInvalidated = true;
        }
        Statement clearFingerprint(
            connection_.get(),
            "UPDATE images SET exact_hash_algorithm=NULL,content_hash=NULL,"
            "phash=NULL,dhash=NULL,center_phash=NULL,fingerprint_file_size=NULL,"
            "fingerprint_modified_at=NULL,fingerprint_mean=NULL,"
            "fingerprint_deviation=NULL,fingerprint_updated_at=NULL "
            "WHERE id=?");
        clearFingerprint.bindInteger(1, result.imageId);
        if (clearFingerprint.step() != SQLITE_DONE) {
          fail(connection_.get(), "failed to invalidate stale image fingerprint");
        }
        Statement clearGenMeta(
            connection_.get(),
            "DELETE FROM image_generation_metadata WHERE image_id=?");
        clearGenMeta.bindInteger(1, result.imageId);
        if (clearGenMeta.step() != SQLITE_DONE) {
          fail(connection_.get(),
               "failed to invalidate stale generation metadata");
        }
      }
      if (image.sourceAnalysisIdentity || !image.dominantColors.empty()) {
        Statement clearSwatches(connection_.get(),
                                "DELETE FROM image_color_swatches WHERE image_id=?");
        clearSwatches.bindInteger(1, result.imageId);
        if (clearSwatches.step() != SQLITE_DONE) {
          fail(connection_.get(), "failed to clear image color swatches");
        }
        Statement swatch(
            connection_.get(),
            "INSERT INTO image_color_swatches(image_id,rank,weight,oklab_l,"
            "oklab_a,oklab_b,color_bucket,rgb) VALUES(?,?,?,?,?,?,?,?)");
        for (const ColorSwatch& color : image.dominantColors) {
          swatch.reset();
          swatch.bindInteger(1, result.imageId);
          swatch.bindInteger(2, color.rank);
          swatch.bindReal(3, color.weight);
          swatch.bindReal(4, color.oklabL);
          swatch.bindReal(5, color.oklabA);
          swatch.bindReal(6, color.oklabB);
          if (color.colorBucket) swatch.bindInteger(7, *color.colorBucket);
          else swatch.bindNull(7);
          swatch.bindInteger(8, static_cast<std::int64_t>(color.rgb));
          if (swatch.step() != SQLITE_DONE) {
            fail(connection_.get(), "failed to refresh image color swatch");
          }
        }
      }
      Statement refreshAsset(connection_.get(),
          "UPDATE image_assets SET availability='available',updated_at=?,file_identity=? "
          "WHERE provider='desktop_path' AND provider_asset_id=?");
      refreshAsset.bindInteger(1, image.importedAt);
      if (image.sourceAnalysisIdentity) refreshAsset.bindText(2, *image.sourceAnalysisIdentity);
      else refreshAsset.bindNull(2);
      refreshAsset.bindText(3, image.providerAssetId);
      if (refreshAsset.step() != SQLITE_DONE) {
        fail(connection_.get(), "failed to refresh imported asset availability");
      }
      if (collectionId) {
        Statement membership(
            connection_.get(),
            "INSERT OR IGNORE INTO collection_images"
            "(collection_id,image_id,added_at) VALUES(?,?,?)");
        membership.bindInteger(1, *collectionId);
        membership.bindInteger(2, result.imageId);
        membership.bindInteger(3, image.importedAt);
        if (membership.step() != SQLITE_DONE) {
          fail(connection_.get(), "failed to add imported image to collection");
        }
        result.membershipAdded = sqlite3_changes(connection_.get()) == 1;
      }
      results.push_back(std::move(result));
      continue;
    }

    DesktopImageImportResult result;
    result.imageId = addDesktopImageAssetUncommitted(image, collectionId);
    result.imageUuid = image.imageUuid;
    result.created = true;
    result.membershipAdded = collectionId.has_value();
    results.push_back(std::move(result));
  }
  transaction.commit();
  if (embeddingsInvalidated && semanticCache_) {
    semanticCache_->invalidate();
  }
  return results;
}

void CatalogDatabase::addImageToCollection(std::string_view collectionUuid,
                                           std::string_view imageUuid,
                                           std::int64_t addedAt) {
  requireUuid(collectionUuid, "collection UUID");
  requireUuid(imageUuid, "image UUID");
  const std::int64_t collectionId =
      requireId(connection_.get(), "collections", collectionUuid);
  const std::int64_t imageId = requireId(connection_.get(), "images", imageUuid);
  Statement statement(connection_.get(),
                      "INSERT INTO collection_images(collection_id,image_id,added_at) "
                      "VALUES(?,?,?) ON CONFLICT(collection_id,image_id) DO NOTHING");
  statement.bindInteger(1, collectionId);
  statement.bindInteger(2, imageId);
  statement.bindInteger(3, addedAt);
  if (statement.step() != SQLITE_DONE) fail(connection_.get(), "failed to add collection image");
}

std::size_t CatalogDatabase::addImagesToCollection(
    std::string_view collectionUuid,
    const std::vector<std::string>& imageUuids, std::int64_t addedAt) {
  requireUuid(collectionUuid, "collection UUID");
  if (imageUuids.empty()) {
    throw std::invalid_argument("collection image addition must not be empty");
  }
  const std::int64_t collectionId =
      requireId(connection_.get(), "collections", collectionUuid);
  std::vector<std::int64_t> imageIds;
  imageIds.reserve(imageUuids.size());
  for (const auto& imageUuid : imageUuids) {
    requireUuid(imageUuid, "image UUID");
    imageIds.push_back(requireId(connection_.get(), "images", imageUuid));
  }
  Transaction transaction(connection_.get());
  std::size_t added = 0;
  for (const std::int64_t imageId : imageIds) {
    Statement statement(
        connection_.get(),
        "INSERT INTO collection_images(collection_id,image_id,added_at) "
        "VALUES(?,?,?) ON CONFLICT(collection_id,image_id) DO NOTHING");
    statement.bindInteger(1, collectionId);
    statement.bindInteger(2, imageId);
    statement.bindInteger(3, addedAt);
    if (statement.step() != SQLITE_DONE) {
      fail(connection_.get(), "failed to add collection images");
    }
    added += static_cast<std::size_t>(sqlite3_changes(connection_.get()));
  }
  transaction.commit();
  return added;
}

void CatalogDatabase::removeImageFromCollection(
    std::string_view collectionUuid, std::string_view imageUuid) {
  requireUuid(collectionUuid, "collection UUID");
  requireUuid(imageUuid, "image UUID");
  const std::int64_t collectionId =
      requireId(connection_.get(), "collections", collectionUuid);
  const std::int64_t imageId = requireId(connection_.get(), "images", imageUuid);
  Transaction transaction(connection_.get());
  Statement clearCover(connection_.get(),
                       "UPDATE collections SET cover_image_id=NULL WHERE id=? AND cover_image_id=?");
  clearCover.bindInteger(1, collectionId);
  clearCover.bindInteger(2, imageId);
  if (clearCover.step() != SQLITE_DONE) fail(connection_.get(), "failed to clear collection cover");
  Statement statement(connection_.get(),
                      "DELETE FROM collection_images WHERE collection_id=? AND image_id=?");
  statement.bindInteger(1, collectionId);
  statement.bindInteger(2, imageId);
  if (statement.step() != SQLITE_DONE) fail(connection_.get(), "failed to remove collection image");
  transaction.commit();
}

std::size_t CatalogDatabase::removeImagesFromCollection(
    std::string_view collectionUuid,
    const std::vector<std::string>& imageUuids) {
  requireUuid(collectionUuid, "collection UUID");
  if (imageUuids.empty()) {
    throw std::invalid_argument("collection image removal must not be empty");
  }
  const std::int64_t collectionId =
      requireId(connection_.get(), "collections", collectionUuid);
  std::vector<std::int64_t> imageIds;
  imageIds.reserve(imageUuids.size());
  for (const auto& imageUuid : imageUuids) {
    requireUuid(imageUuid, "image UUID");
    imageIds.push_back(requireId(connection_.get(), "images", imageUuid));
  }
  Transaction transaction(connection_.get());
  std::size_t removed = 0;
  for (const std::int64_t imageId : imageIds) {
    Statement clearCover(connection_.get(),
                         "UPDATE collections SET cover_image_id=NULL WHERE id=? AND cover_image_id=?");
    clearCover.bindInteger(1, collectionId);
    clearCover.bindInteger(2, imageId);
    if (clearCover.step() != SQLITE_DONE) fail(connection_.get(), "failed to clear collection cover");
    Statement statement(
        connection_.get(),
        "DELETE FROM collection_images WHERE collection_id=? AND image_id=?");
    statement.bindInteger(1, collectionId);
    statement.bindInteger(2, imageId);
    if (statement.step() != SQLITE_DONE) {
      fail(connection_.get(), "failed to remove collection images");
    }
    removed += static_cast<std::size_t>(sqlite3_changes(connection_.get()));
  }
  transaction.commit();
  return removed;
}

bool CatalogDatabase::imageExists(std::string_view imageUuid) const {
  requireUuid(imageUuid, "image UUID");
  Statement statement(connection_.get(), "SELECT 1 FROM images WHERE uuid=?");
  statement.bindText(1, imageUuid);
  return statement.step() == SQLITE_ROW;
}

void CatalogDatabase::deleteDesktopImageRecord(std::string_view imageUuid,
                                               std::string_view assetUuid) {
  requireUuid(imageUuid, "image UUID");
  requireUuid(assetUuid, "asset UUID");
  Transaction transaction(connection_.get());
  Statement statement(
      connection_.get(),
      "DELETE FROM images WHERE uuid=? AND EXISTS (SELECT 1 FROM image_assets "
      "WHERE image_assets.image_id=images.id AND image_assets.uuid=? AND "
      "image_assets.provider='desktop_path')");
  statement.bindText(1, imageUuid);
  statement.bindText(2, assetUuid);
  if (statement.step() != SQLITE_DONE) {
    fail(connection_.get(), "failed to delete desktop image record");
  }
  if (sqlite3_changes(connection_.get()) != 1) {
    throw std::out_of_range("desktop image asset was not found");
  }
  Statement deleteUnderfilledDuplicateGroups(
      connection_.get(),
      "DELETE FROM duplicate_groups WHERE (SELECT COUNT(*) FROM "
      "duplicate_group_members dgm WHERE dgm.group_id=duplicate_groups.id)<2");
  if (deleteUnderfilledDuplicateGroups.step() != SQLITE_DONE) {
    fail(connection_.get(), "failed to delete underfilled duplicate groups");
  }
  transaction.commit();
  if (semanticCache_) semanticCache_->invalidate();
}

std::optional<DesktopImageAssetReference>
CatalogDatabase::findDesktopImageAsset(std::string_view imageUuid) const {
  requireUuid(imageUuid, "image UUID");
  Statement statement(
      connection_.get(),
      "SELECT i.uuid,ia.uuid,ia.normalized_path,i.file_size,i.modified_at,"
      "(SELECT COUNT(*) FROM image_assets ac WHERE ac.image_id=i.id) "
      "FROM images i JOIN image_assets ia ON ia.id=(SELECT MIN(ia0.id) "
      "FROM image_assets ia0 WHERE ia0.image_id=i.id AND "
      "ia0.provider='desktop_path') WHERE i.uuid=?");
  statement.bindText(1, imageUuid);
  if (statement.step() != SQLITE_ROW) return std::nullopt;
  DesktopImageAssetReference result;
  result.imageUuid = std::string(columnText(statement.get(), 0));
  result.assetUuid = std::string(columnText(statement.get(), 1));
  result.normalizedPath =
      core::pathFromPortableUtf8(columnText(statement.get(), 2));
  if (sqlite3_column_type(statement.get(), 3) != SQLITE_NULL) {
    result.fileSize = static_cast<std::uint64_t>(
        sqlite3_column_int64(statement.get(), 3));
  }
  if (sqlite3_column_type(statement.get(), 4) != SQLITE_NULL) {
    result.modifiedAt = sqlite3_column_int64(statement.get(), 4);
  }
  result.assetCount =
      static_cast<std::size_t>(sqlite3_column_int64(statement.get(), 5));
  if (statement.step() != SQLITE_DONE) {
    fail(connection_.get(), "desktop image has multiple primary assets");
  }
  return result;
}

std::size_t CatalogDatabase::collectionImageCount(
    std::string_view collectionUuid) const {
  requireUuid(collectionUuid, "collection UUID");
  Statement statement(
      connection_.get(),
      "SELECT COUNT(*) FROM collection_images ci JOIN collections c ON c.id=ci.collection_id "
      "WHERE c.uuid=?");
  statement.bindText(1, collectionUuid);
  if (statement.step() != SQLITE_ROW) return 0;
  return static_cast<std::size_t>(sqlite3_column_int64(statement.get(), 0));
}

void CatalogDatabase::updateDesktopImageAvailability(
    std::string_view imageUuid, std::string_view availability,
    std::int64_t updatedAt) {
  requireUuid(imageUuid, "image UUID");
  if (availability != "available" && availability != "missing" &&
      availability != "permission_denied") {
    throw std::invalid_argument("desktop image availability is invalid");
  }
  {
    // Scans check every file, including newly imported and unchanged assets.
    // Read the current image and all desktop assets before taking a write lock;
    // unchanged availability must not open a write transaction or touch timestamps.
    Statement current(
        connection_.get(),
        "SELECT i.availability,EXISTS(SELECT 1 FROM image_assets ia "
        "WHERE ia.image_id=i.id AND ia.provider='desktop_path' "
        "AND ia.availability<>?) FROM images i WHERE i.uuid=?");
    current.bindText(1, availability);
    current.bindText(2, imageUuid);
    if (current.step() != SQLITE_ROW) {
      throw std::out_of_range("image was not found");
    }
    if (columnText(current.get(), 0) == availability &&
        sqlite3_column_int(current.get(), 1) == 0) {
      return;
    }
  }
  Transaction transaction(connection_.get());
  Statement image(connection_.get(),
                  "UPDATE images SET availability=?,updated_at=? WHERE uuid=?");
  image.bindText(1, availability);
  image.bindInteger(2, updatedAt);
  image.bindText(3, imageUuid);
  if (image.step() != SQLITE_DONE || sqlite3_changes(connection_.get()) != 1) {
    throw std::out_of_range("image was not found");
  }
  Statement asset(
      connection_.get(),
      "UPDATE image_assets SET availability=?,updated_at=? WHERE image_id="
      "(SELECT id FROM images WHERE uuid=?) AND provider='desktop_path'");
  asset.bindText(1, availability);
  asset.bindInteger(2, updatedAt);
  asset.bindText(3, imageUuid);
  if (asset.step() != SQLITE_DONE) {
    fail(connection_.get(), "failed to update desktop asset availability");
  }
  transaction.commit();
}

void CatalogDatabase::updateDesktopImageAvailabilityBatch(
    const std::vector<DesktopImageAvailabilityUpdate>& updates,
    std::int64_t updatedAt) {
  if (updates.empty()) return;
  for (const auto& entry : updates) {
    requireUuid(entry.imageUuid, "image UUID");
    if (entry.availability != "available" && entry.availability != "missing" &&
        entry.availability != "permission_denied") {
      throw std::invalid_argument("desktop image availability is invalid");
    }
  }
  Transaction transaction(connection_.get());
  Statement current(
      connection_.get(),
      "SELECT i.availability,EXISTS(SELECT 1 FROM image_assets ia "
      "WHERE ia.image_id=i.id AND ia.provider='desktop_path' "
      "AND ia.availability<>?) FROM images i WHERE i.uuid=?");
  Statement image(connection_.get(),
                  "UPDATE images SET availability=?,updated_at=? WHERE uuid=?");
  Statement asset(
      connection_.get(),
      "UPDATE image_assets SET availability=?,updated_at=? WHERE image_id="
      "(SELECT id FROM images WHERE uuid=?) AND provider='desktop_path'");
  for (const auto& entry : updates) {
    current.reset();
    current.bindText(1, entry.availability);
    current.bindText(2, entry.imageUuid);
    if (current.step() != SQLITE_ROW) {
      throw std::out_of_range("image was not found");
    }
    if (columnText(current.get(), 0) == entry.availability &&
        sqlite3_column_int(current.get(), 1) == 0) {
      continue;
    }
    image.reset();
    image.bindText(1, entry.availability);
    image.bindInteger(2, updatedAt);
    image.bindText(3, entry.imageUuid);
    if (image.step() != SQLITE_DONE || sqlite3_changes(connection_.get()) != 1) {
      throw std::out_of_range("image was not found");
    }
    asset.reset();
    asset.bindText(1, entry.availability);
    asset.bindInteger(2, updatedAt);
    asset.bindText(3, entry.imageUuid);
    if (asset.step() != SQLITE_DONE) {
      fail(connection_.get(), "failed to update desktop asset availability");
    }
  }
  transaction.commit();
}

ImageUserAttributes CatalogDatabase::updateImageUserAttributes(
    std::string_view imageUuid, bool favorite, std::optional<int> rating,
    std::string note, std::int64_t updatedAt) {
  requireUuid(imageUuid, "image UUID");
  if (rating && (*rating < 0 || *rating > 5)) {
    throw std::invalid_argument("image rating must be between 0 and 5");
  }
  if (note.size() > 4000) {
    throw std::invalid_argument("image note must not exceed 4000 bytes");
  }
  const std::int64_t imageId = requireId(connection_.get(), "images", imageUuid);
  Statement statement(
      connection_.get(),
      "INSERT INTO image_user_attributes(image_id,favorite,rating,note,updated_at) "
      "VALUES(?,?,?,?,?) ON CONFLICT(image_id) DO UPDATE SET favorite=excluded.favorite,"
      "rating=excluded.rating,note=excluded.note,updated_at=excluded.updated_at");
  statement.bindInteger(1, imageId);
  statement.bindInteger(2, favorite ? 1 : 0);
  if (rating) statement.bindInteger(3, *rating);
  else statement.bindNull(3);
  statement.bindText(4, note);
  statement.bindInteger(5, updatedAt);
  if (statement.step() != SQLITE_DONE) {
    fail(connection_.get(), "failed to update image user attributes");
  }
  return {std::string(imageUuid), favorite, rating, std::move(note), updatedAt};
}

void CatalogDatabase::upsertImageGenerationMetadata(
    const ImageGenerationMetadata& metadata) {
  upsertImageGenerationMetadataBatch({metadata});
}

void CatalogDatabase::upsertImageGenerationMetadataBatch(
    const std::vector<ImageGenerationMetadata>& batch) {
  if (batch.empty()) return;
  for (const auto& metadata : batch) {
    requireUuid(metadata.imageUuid, "image UUID");
    if (metadata.generator != "a1111" && metadata.generator != "comfyui" &&
        metadata.generator != "novelai" && metadata.generator != "other") {
      throw std::invalid_argument("generation metadata generator is invalid");
    }
    if (metadata.steps && *metadata.steps < 0) {
      throw std::invalid_argument("generation metadata steps must be non-negative");
    }
    if (metadata.cfgScale &&
        (!std::isfinite(*metadata.cfgScale) || *metadata.cfgScale < 0.0)) {
      throw std::invalid_argument("generation metadata cfgScale must be non-negative");
    }
  }

  Transaction transaction(connection_.get());
  Statement findImage(connection_.get(), "SELECT id FROM images WHERE uuid=?");
  Statement statement(
      connection_.get(),
      "INSERT INTO image_generation_metadata("
      "image_id,generator,positive_prompt,negative_prompt,model_name,sampler,"
      "seed,steps,cfg_scale,raw_json,updated_at) "
      "VALUES(?,?,?,?,?,?,?,?,?,?,?) "
      "ON CONFLICT(image_id) DO UPDATE SET "
      "generator=excluded.generator,"
      "positive_prompt=excluded.positive_prompt,"
      "negative_prompt=excluded.negative_prompt,"
      "model_name=excluded.model_name,"
      "sampler=excluded.sampler,"
      "seed=excluded.seed,"
      "steps=excluded.steps,"
      "cfg_scale=excluded.cfg_scale,"
      "raw_json=excluded.raw_json,"
      "updated_at=excluded.updated_at");
  for (const auto& metadata : batch) {
    findImage.reset();
    findImage.bindText(1, metadata.imageUuid);
    if (findImage.step() != SQLITE_ROW) {
      throw std::out_of_range("image was not found");
    }
    const std::int64_t imageId = sqlite3_column_int64(findImage.get(), 0);
    statement.reset();
    statement.bindInteger(1, imageId);
    statement.bindText(2, metadata.generator);
    statement.bindText(3, metadata.positivePrompt);
    statement.bindText(4, metadata.negativePrompt);
    statement.bindText(5, metadata.modelName);
    statement.bindText(6, metadata.sampler);
    statement.bindText(7, metadata.seed);
    if (metadata.steps) statement.bindInteger(8, *metadata.steps);
    else statement.bindNull(8);
    if (metadata.cfgScale) statement.bindReal(9, *metadata.cfgScale);
    else statement.bindNull(9);
    statement.bindText(10, metadata.rawJson);
    statement.bindInteger(11, metadata.updatedAt);
    if (statement.step() != SQLITE_DONE) {
      fail(connection_.get(), "failed to upsert image generation metadata");
    }
  }
  transaction.commit();
}

std::optional<ImageGenerationMetadata>
CatalogDatabase::findImageGenerationMetadata(std::string_view imageUuid) const {
  requireUuid(imageUuid, "image UUID");
  const std::int64_t imageId = requireId(connection_.get(), "images", imageUuid);
  Statement statement(
      connection_.get(),
      "SELECT generator,positive_prompt,negative_prompt,model_name,sampler,"
      "seed,steps,cfg_scale,raw_json,updated_at "
      "FROM image_generation_metadata WHERE image_id=?");
  statement.bindInteger(1, imageId);
  if (statement.step() != SQLITE_ROW) {
    return std::nullopt;
  }
  ImageGenerationMetadata meta;
  meta.imageUuid = std::string(imageUuid);
  meta.generator = std::string(columnText(statement.get(), 0));
  meta.positivePrompt = std::string(columnText(statement.get(), 1));
  meta.negativePrompt = std::string(columnText(statement.get(), 2));
  meta.modelName = std::string(columnText(statement.get(), 3));
  meta.sampler = std::string(columnText(statement.get(), 4));
  meta.seed = std::string(columnText(statement.get(), 5));
  if (sqlite3_column_type(statement.get(), 6) != SQLITE_NULL) {
    meta.steps = sqlite3_column_int(statement.get(), 6);
  }
  if (sqlite3_column_type(statement.get(), 7) != SQLITE_NULL) {
    meta.cfgScale = sqlite3_column_double(statement.get(), 7);
  }
  meta.rawJson = std::string(columnText(statement.get(), 8));
  meta.updatedAt = sqlite3_column_int64(statement.get(), 9);
  return meta;
}

void CatalogDatabase::deleteImageGenerationMetadata(std::string_view imageUuid) {
  requireUuid(imageUuid, "image UUID");
  const std::int64_t imageId = requireId(connection_.get(), "images", imageUuid);
  Statement statement(
      connection_.get(),
      "DELETE FROM image_generation_metadata WHERE image_id=?");
  statement.bindInteger(1, imageId);
  if (statement.step() != SQLITE_DONE) {
    fail(connection_.get(), "failed to delete image generation metadata");
  }
}

namespace {

bool hasWindowsDriveRoot(std::string_view path) {
  return path.size() >= 3 && path[1] == ':' &&
         ((path[0] >= 'A' && path[0] <= 'Z') ||
          (path[0] >= 'a' && path[0] <= 'z')) &&
         (path[2] == '/' || path[2] == '\\');
}

struct RelinkPrefix {
  std::string path;
  bool windows = false;
};

RelinkPrefix normalizePrefixForRelink(std::string_view raw, const char* role) {
  bool unc = raw.starts_with("\\\\");
#ifdef _WIN32
  unc = unc || raw.starts_with("//");
#endif
  const bool drive = hasWindowsDriveRoot(raw);
  if (!drive && !unc && !raw.starts_with('/')) {
    throw std::invalid_argument(std::string(role) + " must be an absolute path");
  }
  const bool windows = drive || unc;
  std::string portable(raw);
  if (windows) std::replace(portable.begin(), portable.end(), '\\', '/');
  std::string out = core::pathToPortableUtf8(
      core::pathFromPortableUtf8(portable).lexically_normal());
  // POSIX lexical normalization collapses //; retain it for Windows UNC.
  if (unc && !out.starts_with("//")) out.insert(out.begin(), '/');
  while (out.size() > 1 && out.back() == '/') {
    if (drive && out.size() == 3) break;
    out.pop_back();
  }
  if ((drive && !hasWindowsDriveRoot(out)) ||
      (unc && (!out.starts_with("//") || out.find('/', 2) == std::string::npos))) {
    throw std::invalid_argument(std::string(role) + " must be an absolute path");
  }
  return {std::move(out), windows};
}

bool matchRelinkPrefix(std::string_view candidate, const RelinkPrefix& prefix,
                       std::string& suffixOut) {
  const std::string_view oldPrefix = prefix.path;
  const auto isSeparator = [&](char c) {
    return c == '/' || (prefix.windows && c == '\\');
  };
  if (candidate.size() < oldPrefix.size()) return false;
  for (std::size_t i = 0; i < oldPrefix.size(); ++i) {
    char a = candidate[i];
    char b = oldPrefix[i];
    if (prefix.windows) {
      if (isSeparator(a)) a = '/';
      if (a >= 'A' && a <= 'Z') a += 'a' - 'A';
      if (b >= 'A' && b <= 'Z') b += 'a' - 'A';
    }
    if (a != b) return false;
  }
  std::size_t start = oldPrefix.size();
  if (start < candidate.size() && !isSeparator(oldPrefix.back()) &&
      !isSeparator(candidate[start])) {
    return false;
  }
  while (start < candidate.size() && isSeparator(candidate[start])) ++start;
  suffixOut.assign(candidate.substr(start));
  if (prefix.windows) std::replace(suffixOut.begin(), suffixOut.end(), '\\', '/');
  return true;
}

}  // namespace

PathRelinkResult CatalogDatabase::relinkPathPrefix(
    std::string_view oldPrefix, std::string_view newPrefix, bool dryRun,
    bool verifyDisk, std::int64_t updatedAt, std::size_t sampleLimit) {
  const auto normOld = normalizePrefixForRelink(oldPrefix, "oldPrefix");
  const auto normNew = normalizePrefixForRelink(newPrefix, "newPrefix");
  if (!core::pathFromPortableUtf8(normNew.path).is_absolute()) {
    throw std::invalid_argument("newPrefix must be an absolute path on this platform");
  }
  if (normOld.path == normNew.path) {
    throw std::invalid_argument("oldPrefix and newPrefix must differ");
  }

  struct CandidateRow {
    std::int64_t assetId = 0;
    std::int64_t imageId = 0;
    std::string imageUuid;
    std::string oldPath;
    std::string newPath;
    bool targetExists = false;
  };

  std::unordered_set<std::string> occupiedPaths;
  std::vector<CandidateRow> candidates;
  {
    Statement stmt(
        connection_.get(),
        "SELECT ia.id,ia.image_id,i.uuid,ia.normalized_path,ia.provider_asset_id "
        "FROM image_assets ia JOIN images i ON i.id=ia.image_id "
        "WHERE ia.provider='desktop_path' ORDER BY ia.id ASC");
    while (stmt.step() == SQLITE_ROW) {
      const std::int64_t assetId = sqlite3_column_int64(stmt.get(), 0);
      const std::int64_t imageId = sqlite3_column_int64(stmt.get(), 1);
      const std::string imageUuid(columnText(stmt.get(), 2));
      const std::string currentPath(columnText(stmt.get(), 3));
      occupiedPaths.insert(std::string(columnText(stmt.get(), 4)));
      std::string suffix;
      if (!matchRelinkPrefix(currentPath, normOld, suffix)) continue;

      std::filesystem::path joined = core::pathFromPortableUtf8(normNew.path);
      if (!suffix.empty()) {
        const auto relative = core::pathFromPortableUtf8(suffix);
        if (relative.has_root_path() || std::ranges::any_of(relative, [](const auto& part) {
              return part == "..";
            })) {
          throw std::invalid_argument("relink suffix cannot be represented as a relative path");
        }
        joined /= relative;
      }
      const std::string mappedPath =
          core::pathToPortableUtf8(joined.lexically_normal());
      candidates.push_back(
          {assetId, imageId, imageUuid, currentPath, mappedPath, false});
    }
  }

  PathRelinkResult result;
  result.dryRun = dryRun;
  result.matchedCount = candidates.size();

  std::unordered_set<std::string> plannedTargets;
  std::vector<CandidateRow> applicable;
  applicable.reserve(candidates.size());
  for (auto& row : candidates) {
    if (occupiedPaths.count(row.newPath) > 0 ||
        !plannedTargets.insert(row.newPath).second) {
      ++result.conflictCount;
      continue;
    }
    if (verifyDisk) {
      std::error_code ec;
      row.targetExists = std::filesystem::is_regular_file(
          core::pathForFilesystem(core::pathFromPortableUtf8(row.newPath)), ec);
      if (row.targetExists) ++result.existingTargetCount;
      else ++result.missingTargetCount;
    }
    if (result.samples.size() < sampleLimit) {
      result.samples.push_back(
          {row.imageUuid, row.oldPath, row.newPath, row.targetExists});
    }
    applicable.push_back(std::move(row));
  }

  if (!dryRun && !applicable.empty()) {
    Transaction tx(connection_.get());
    Statement updateAsset(
        connection_.get(),
        "UPDATE image_assets SET provider_asset_id=?,normalized_path=?,"
        "updated_at=? WHERE id=?");
    Statement updateAssetWithAvail(
        connection_.get(),
        "UPDATE image_assets SET provider_asset_id=?,normalized_path=?,"
        "availability=?,updated_at=? WHERE id=?");
    Statement updateImageAvail(
        connection_.get(),
        "UPDATE images SET availability=?,updated_at=? WHERE id=?");

    for (const auto& row : applicable) {
      if (verifyDisk) {
        const char* avail = row.targetExists ? "available" : "missing";
        updateAssetWithAvail.reset();
        updateAssetWithAvail.bindText(1, row.newPath);
        updateAssetWithAvail.bindText(2, row.newPath);
        updateAssetWithAvail.bindText(3, avail);
        updateAssetWithAvail.bindInteger(4, updatedAt);
        updateAssetWithAvail.bindInteger(5, row.assetId);
        if (updateAssetWithAvail.step() != SQLITE_DONE) {
          fail(connection_.get(), "failed to relink desktop image asset");
        }
        updateImageAvail.reset();
        updateImageAvail.bindText(1, avail);
        updateImageAvail.bindInteger(2, updatedAt);
        updateImageAvail.bindInteger(3, row.imageId);
        if (updateImageAvail.step() != SQLITE_DONE) {
          fail(connection_.get(), "failed to update relinked image availability");
        }
      } else {
        updateAsset.reset();
        updateAsset.bindText(1, row.newPath);
        updateAsset.bindText(2, row.newPath);
        updateAsset.bindInteger(3, updatedAt);
        updateAsset.bindInteger(4, row.assetId);
        if (updateAsset.step() != SQLITE_DONE) {
          fail(connection_.get(), "failed to relink desktop image asset");
        }
      }
      ++result.updatedCount;
    }
    tx.commit();
  }
  return result;
}

}  // namespace tagger::catalog
