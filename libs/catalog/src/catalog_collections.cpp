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

Collection CatalogDatabase::createCollection(std::string uuid, std::string name,
                                             std::int64_t now) {
  requireUuid(uuid, "collection UUID");
  if (name.empty()) throw std::invalid_argument("collection name must not be empty");
  Statement statement(connection_.get(),
                      "INSERT INTO collections(uuid,name,created_at,updated_at) "
                      "VALUES(?,?,?,?) RETURNING id");
  statement.bindText(1, uuid);
  statement.bindText(2, name);
  statement.bindInteger(3, now);
  statement.bindInteger(4, now);
  if (statement.step() != SQLITE_ROW) fail(connection_.get(), "failed to create collection");
  return {sqlite3_column_int64(statement.get(), 0), std::move(uuid),
          std::move(name), now, now, 0};
}

Collection CatalogDatabase::renameCollection(std::string_view uuid,
                                             std::string name,
                                             std::int64_t updatedAt) {
  requireUuid(uuid, "collection UUID");
  if (name.empty()) throw std::invalid_argument("collection name must not be empty");
  Statement statement(
      connection_.get(),
      "UPDATE collections SET name=?,updated_at=? WHERE uuid=? "
      "RETURNING id,created_at");
  statement.bindText(1, name);
  statement.bindInteger(2, updatedAt);
  statement.bindText(3, uuid);
  if (statement.step() != SQLITE_ROW) {
    throw std::out_of_range("collection was not found");
  }
  const std::int64_t id = sqlite3_column_int64(statement.get(), 0);
  const std::int64_t createdAt = sqlite3_column_int64(statement.get(), 1);
  if (statement.step() != SQLITE_DONE) {
    fail(connection_.get(), "failed to finish collection rename");
  }
  std::optional<std::string> coverImageUuid;
  Statement cover(
      connection_.get(),
      "SELECT i.uuid FROM images i WHERE i.id=COALESCE("
      "(SELECT cover_image_id FROM collections WHERE id=?),"
      "(SELECT ci.image_id FROM collection_images ci WHERE ci.collection_id=? "
      "ORDER BY ci.position IS NULL,ci.position,ci.added_at,ci.image_id LIMIT 1))");
  cover.bindInteger(1, id);
  cover.bindInteger(2, id);
  if (cover.step() == SQLITE_ROW) {
    coverImageUuid = std::string(
        reinterpret_cast<const char*>(sqlite3_column_text(cover.get(), 0)));
    if (cover.step() != SQLITE_DONE) {
      fail(connection_.get(), "failed to finish collection cover lookup");
    }
  }
  return {id, std::string(uuid), std::move(name), createdAt, updatedAt,
          collectionImageCount(uuid), std::move(coverImageUuid)};
}

Collection CatalogDatabase::setCollectionCover(
    std::string_view uuid, std::optional<std::string_view> imageUuid,
    std::int64_t updatedAt) {
  requireUuid(uuid, "collection UUID");
  const std::int64_t collectionId =
      requireId(connection_.get(), "collections", uuid);
  std::optional<std::int64_t> imageId;
  if (imageUuid) {
    requireUuid(*imageUuid, "cover image UUID");
    imageId = requireId(connection_.get(), "images", *imageUuid);
    Statement membership(connection_.get(),
                         "SELECT 1 FROM collection_images WHERE collection_id=? AND image_id=?");
    membership.bindInteger(1, collectionId);
    membership.bindInteger(2, *imageId);
    if (membership.step() != SQLITE_ROW) {
      throw std::invalid_argument("collection cover image must be a collection member");
    }
  }
  Statement update(connection_.get(),
                   "UPDATE collections SET cover_image_id=?,updated_at=? WHERE id=?");
  if (imageId) update.bindInteger(1, *imageId);
  else update.bindNull(1);
  update.bindInteger(2, updatedAt);
  update.bindInteger(3, collectionId);
  if (update.step() != SQLITE_DONE) fail(connection_.get(), "failed to set collection cover");
  const auto collections = listCollections();
  const auto found = std::ranges::find_if(
      collections, [&](const Collection& collection) { return collection.id == collectionId; });
  if (found == collections.end()) throw std::out_of_range("collection was not found");
  return *found;
}

CollectionDeletionResult CatalogDatabase::deleteCollection(
    std::string_view uuid) {
  requireUuid(uuid, "collection UUID");
  Transaction transaction(connection_.get());
  const std::size_t removedImages = collectionImageCount(uuid);
  std::vector<std::int64_t> memberImageIds;
  Statement selectMembers(
      connection_.get(),
      "SELECT ci.image_id FROM collection_images ci JOIN collections c "
      "ON c.id=ci.collection_id WHERE c.uuid=? ORDER BY ci.image_id");
  selectMembers.bindText(1, uuid);
  while (selectMembers.step() == SQLITE_ROW) {
    memberImageIds.push_back(sqlite3_column_int64(selectMembers.get(), 0));
  }
  Statement deleteQueries(
      connection_.get(),
      "DELETE FROM saved_queries WHERE "
      "CASE WHEN json_valid(query_json) "
      "THEN json_extract(query_json,'$.collectionId') END=?");
  deleteQueries.bindText(1, uuid);
  if (deleteQueries.step() != SQLITE_DONE) {
    fail(connection_.get(), "failed to delete collection saved queries");
  }
  const std::size_t deletedSavedQueries =
      static_cast<std::size_t>(sqlite3_changes(connection_.get()));
  Statement statement(connection_.get(), "DELETE FROM collections WHERE uuid=?");
  statement.bindText(1, uuid);
  if (statement.step() != SQLITE_DONE) {
    fail(connection_.get(), "failed to delete collection");
  }
  if (sqlite3_changes(connection_.get()) != 1) {
    throw std::out_of_range("collection was not found");
  }
  std::size_t deletedImages = 0;
  for (const std::int64_t imageId : memberImageIds) {
    Statement deleteOrphan(
        connection_.get(),
        "DELETE FROM images WHERE id=? AND NOT EXISTS (SELECT 1 FROM "
        "collection_images ci WHERE ci.image_id=images.id)");
    deleteOrphan.bindInteger(1, imageId);
    if (deleteOrphan.step() != SQLITE_DONE) {
      fail(connection_.get(), "failed to delete orphaned collection image");
    }
    deletedImages += static_cast<std::size_t>(sqlite3_changes(connection_.get()));
  }
  Statement deleteUnderfilledDuplicateGroups(
      connection_.get(),
      "DELETE FROM duplicate_groups WHERE (SELECT COUNT(*) FROM "
      "duplicate_group_members dgm WHERE dgm.group_id=duplicate_groups.id)<2");
  if (deleteUnderfilledDuplicateGroups.step() != SQLITE_DONE) {
    fail(connection_.get(), "failed to delete underfilled duplicate groups");
  }
  transaction.commit();
  if (deletedImages > 0 && semanticCache_) semanticCache_->invalidate();
  return {removedImages, deletedSavedQueries, deletedImages};
}

std::vector<Collection> CatalogDatabase::listCollections() const {
  Statement statement(
      connection_.get(),
      "SELECT c.id,c.uuid,c.name,c.created_at,c.updated_at,COUNT(ci.image_id),"
      "(SELECT i.uuid FROM images i WHERE i.id=c.cover_image_id),"
      "(SELECT i.uuid FROM images i WHERE i.id="
      "(SELECT cover_ci.image_id FROM collection_images cover_ci "
      "WHERE cover_ci.collection_id=c.id ORDER BY cover_ci.position IS NULL,"
      "cover_ci.position,cover_ci.added_at,cover_ci.image_id LIMIT 1)) "
      "FROM collections c LEFT JOIN collection_images ci ON ci.collection_id=c.id "
      "GROUP BY c.id ORDER BY c.created_at,c.id");
  std::vector<Collection> result;
  while (statement.step() == SQLITE_ROW) {
    Collection collection{
        sqlite3_column_int64(statement.get(), 0),
        reinterpret_cast<const char*>(sqlite3_column_text(statement.get(), 1)),
        reinterpret_cast<const char*>(sqlite3_column_text(statement.get(), 2)),
        sqlite3_column_int64(statement.get(), 3),
        sqlite3_column_int64(statement.get(), 4),
        static_cast<std::size_t>(sqlite3_column_int64(statement.get(), 5)),
    };
    if (sqlite3_column_type(statement.get(), 7) != SQLITE_NULL) {
      collection.automaticCoverImageUuid = std::string(
          reinterpret_cast<const char*>(sqlite3_column_text(statement.get(), 7)));
    }
    collection.hasExplicitCover = sqlite3_column_type(statement.get(), 6) != SQLITE_NULL;
    if (!collection.hasExplicitCover) {
      collection.coverImageUuid = collection.automaticCoverImageUuid;
    } else {
      collection.coverImageUuid = std::string(
          reinterpret_cast<const char*>(sqlite3_column_text(statement.get(), 6)));
    }
    result.push_back(std::move(collection));
  }
  return result;
}

SavedQuery CatalogDatabase::createSavedQuery(
    std::string uuid, std::string name, int queryVersion,
    std::string queryJson, std::int64_t createdAt) {
  requireUuid(uuid, "saved query UUID");
  if (name.empty()) throw std::invalid_argument("saved query name must not be empty");
  if (queryVersion <= 0 || queryJson.empty()) {
    throw std::invalid_argument("saved query payload is invalid");
  }
  Statement statement(
      connection_.get(),
      "INSERT INTO saved_queries(uuid,name,query_version,query_json,created_at,updated_at) "
      "VALUES(?,?,?,?,?,?) RETURNING id");
  statement.bindText(1, uuid);
  statement.bindText(2, name);
  statement.bindInteger(3, queryVersion);
  statement.bindText(4, queryJson);
  statement.bindInteger(5, createdAt);
  statement.bindInteger(6, createdAt);
  if (statement.step() != SQLITE_ROW) {
    fail(connection_.get(), "failed to create saved query");
  }
  return {sqlite3_column_int64(statement.get(), 0), std::move(uuid),
          std::move(name), queryVersion, std::move(queryJson), createdAt,
          createdAt};
}

std::vector<SavedQuery> CatalogDatabase::listSavedQueries() const {
  Statement statement(
      connection_.get(),
      "SELECT id,uuid,name,query_version,query_json,created_at,updated_at "
      "FROM saved_queries ORDER BY updated_at DESC,id DESC");
  std::vector<SavedQuery> result;
  while (statement.step() == SQLITE_ROW) {
    result.push_back({
        sqlite3_column_int64(statement.get(), 0),
        std::string(columnText(statement.get(), 1)),
        std::string(columnText(statement.get(), 2)),
        sqlite3_column_int(statement.get(), 3),
        std::string(columnText(statement.get(), 4)),
        sqlite3_column_int64(statement.get(), 5),
        sqlite3_column_int64(statement.get(), 6),
    });
  }
  return result;
}

SavedQuery CatalogDatabase::renameSavedQuery(std::string_view uuid,
                                             std::string name,
                                             std::int64_t updatedAt) {
  requireUuid(uuid, "saved query UUID");
  if (name.empty()) throw std::invalid_argument("saved query name must not be empty");
  Statement statement(
      connection_.get(),
      "UPDATE saved_queries SET name=?,updated_at=? WHERE uuid=? "
      "RETURNING id,query_version,query_json,created_at");
  statement.bindText(1, name);
  statement.bindInteger(2, updatedAt);
  statement.bindText(3, uuid);
  if (statement.step() != SQLITE_ROW) {
    throw std::out_of_range("saved query was not found");
  }
  return {sqlite3_column_int64(statement.get(), 0), std::string(uuid),
          std::move(name), sqlite3_column_int(statement.get(), 1),
          std::string(columnText(statement.get(), 2)),
          sqlite3_column_int64(statement.get(), 3), updatedAt};
}

void CatalogDatabase::deleteSavedQuery(std::string_view uuid) {
  requireUuid(uuid, "saved query UUID");
  Statement statement(connection_.get(),
                      "DELETE FROM saved_queries WHERE uuid=?");
  statement.bindText(1, uuid);
  if (statement.step() != SQLITE_DONE) {
    fail(connection_.get(), "failed to delete saved query");
  }
  if (sqlite3_changes(connection_.get()) != 1) {
    throw std::out_of_range("saved query was not found");
  }
}

}  // namespace tagger::catalog
