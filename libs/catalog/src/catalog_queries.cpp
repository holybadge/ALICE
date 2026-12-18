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

std::vector<TagSearchResult> CatalogDatabase::searchTags(
    std::string_view query, std::size_t limit) const {
  const std::string normalizedQuery = normalizedTagName(query);
  if (limit == 0 || limit > 100) {
    throw std::invalid_argument("tag search limit must be within [1, 100]");
  }
  Statement statement(
      connection_.get(),
      "SELECT uuid,name,category,source_count FROM tags "
      "WHERE instr(normalized_name,?)>0 "
      "ORDER BY normalized_name=? DESC,source_count DESC,normalized_name,uuid "
      "LIMIT ?");
  statement.bindText(1, normalizedQuery);
  statement.bindText(2, normalizedQuery);
  statement.bindInteger(3, checkedInteger(limit, "tag search limit"));
  std::vector<TagSearchResult> result;
  while (statement.step() == SQLITE_ROW) {
    result.push_back({std::string(columnText(statement.get(), 0)),
                      std::string(columnText(statement.get(), 1)),
                      sqlite3_column_int(statement.get(), 2),
                      static_cast<std::uint64_t>(
                          sqlite3_column_int64(statement.get(), 3))});
  }
  return result;
}

std::vector<TagSearchResult> CatalogDatabase::findTagsByNames(
    const std::vector<std::string>& names) const {
  if (names.empty() || names.size() > 100) {
    throw std::invalid_argument(
        "tag name lookup must contain 1 to 100 tag names");
  }
  std::vector<std::string> normalizedNames;
  normalizedNames.reserve(names.size());
  std::unordered_map<std::string, std::size_t> rankByName;
  rankByName.reserve(names.size());
  for (const std::string& name : names) {
    const std::string normalized = normalizedTagName(name);
    if (rankByName.emplace(normalized, normalizedNames.size()).second) {
      normalizedNames.push_back(normalized);
    }
  }

  const std::string sql =
      "SELECT uuid,name,category,source_count,normalized_name FROM tags "
      "WHERE normalized_name IN (" +
      placeholders(normalizedNames.size()) + ")";
  Statement statement(connection_.get(), sql.c_str());
  for (std::size_t index = 0; index < normalizedNames.size(); ++index) {
    statement.bindText(static_cast<int>(index + 1), normalizedNames[index]);
  }

  struct RankedTag {
    std::size_t rank = 0;
    TagSearchResult tag;
  };
  std::vector<RankedTag> ranked;
  ranked.reserve(normalizedNames.size());
  while (statement.step() == SQLITE_ROW) {
    const std::string normalized(columnText(statement.get(), 4));
    const auto it = rankByName.find(normalized);
    const std::size_t rank =
        it == rankByName.end() ? normalizedNames.size() : it->second;
    ranked.push_back(
        {rank,
         {std::string(columnText(statement.get(), 0)),
          std::string(columnText(statement.get(), 1)),
          sqlite3_column_int(statement.get(), 2),
          static_cast<std::uint64_t>(sqlite3_column_int64(statement.get(), 3))}});
  }
  std::sort(ranked.begin(), ranked.end(),
            [](const RankedTag& left, const RankedTag& right) {
              if (left.rank != right.rank) return left.rank < right.rank;
              if (left.tag.sourceCount != right.tag.sourceCount) {
                return left.tag.sourceCount > right.tag.sourceCount;
              }
              return left.tag.uuid < right.tag.uuid;
            });
  std::vector<TagSearchResult> result;
  result.reserve(ranked.size());
  for (auto& entry : ranked) {
    result.push_back(std::move(entry.tag));
  }
  return result;
}

std::vector<TagSearchResult> CatalogDatabase::ensureCustomTags(
    const std::vector<std::string>& names, std::int64_t createdAt,
    std::size_t* createdCount) {
  if (createdCount) *createdCount = 0;
  if (names.empty() || names.size() > 500) {
    throw std::invalid_argument(
        "custom tag ensure batch must contain 1 to 500 tag names");
  }
  std::vector<std::pair<std::string, std::string>> uniqueNames;
  uniqueNames.reserve(names.size());
  std::unordered_set<std::string> seen;
  seen.reserve(names.size());
  for (const std::string& raw : names) {
    const std::string normalized = normalizedTagName(raw);
    if (seen.insert(normalized).second) {
      uniqueNames.emplace_back(normalized, normalized);
    }
  }

  std::unordered_map<std::string, TagSearchResult> resolved;
  resolved.reserve(uniqueNames.size());
  for (std::size_t offset = 0; offset < uniqueNames.size(); offset += 100) {
    const std::size_t end = std::min(uniqueNames.size(), offset + 100);
    std::vector<std::string> batch;
    batch.reserve(end - offset);
    for (std::size_t i = offset; i < end; ++i) {
      batch.push_back(uniqueNames[i].first);
    }
    for (auto& existing : findTagsByNames(batch)) {
      const std::string norm = normalizedTagName(existing.name);
      resolved.try_emplace(norm, std::move(existing));
    }
  }

  std::vector<std::string> missing;
  for (const auto& [norm, display] : uniqueNames) {
    if (!resolved.contains(norm)) missing.push_back(display);
  }

  if (!missing.empty()) {
    Transaction transaction(connection_.get());
    std::int64_t vocabId = 0;
    {
      Statement findVocab(
          connection_.get(),
          "SELECT id FROM tag_vocabularies WHERE name='alice-custom' AND revision='1'");
      if (findVocab.step() == SQLITE_ROW) {
        vocabId = sqlite3_column_int64(findVocab.get(), 0);
      } else {
        Statement createVocab(
            connection_.get(),
            "INSERT INTO tag_vocabularies(uuid,name,revision,tag_count,created_at) "
            "VALUES(?,'alice-custom','1',0,?)");
        createVocab.bindText(1, core::generateUuidV7());
        createVocab.bindInteger(2, createdAt);
        if (createVocab.step() != SQLITE_DONE) {
          fail(connection_.get(), "failed to create custom tag vocabulary");
        }
        vocabId = sqlite3_last_insert_rowid(connection_.get());
      }
    }

    std::int64_t nextIndex = 0;
    {
      Statement maxIdx(
          connection_.get(),
          "SELECT COALESCE(MAX(tag_index), -1) + 1 FROM tags WHERE vocabulary_id=?");
      maxIdx.bindInteger(1, vocabId);
      if (maxIdx.step() == SQLITE_ROW) {
        nextIndex = sqlite3_column_int64(maxIdx.get(), 0);
      }
    }

    Statement insertTag(
        connection_.get(),
        "INSERT INTO tags(uuid,vocabulary_id,tag_index,external_tag_id,name,"
        "normalized_name,category,source_count) VALUES(?,?,?,?,?,?,0,0)");
    std::size_t inserted = 0;
    for (const std::string& tagName : missing) {
      const std::string tagUuid = core::generateUuidV7();
      insertTag.reset();
      insertTag.bindText(1, tagUuid);
      insertTag.bindInteger(2, vocabId);
      insertTag.bindInteger(3, nextIndex);
      insertTag.bindInteger(4, nextIndex);
      insertTag.bindText(5, tagName);
      insertTag.bindText(6, tagName);
      if (insertTag.step() != SQLITE_DONE) {
        fail(connection_.get(), "failed to insert custom tag");
      }
      resolved.emplace(tagName, TagSearchResult{tagUuid, tagName, 0, 0});
      ++nextIndex;
      ++inserted;
    }

    Statement updateCount(
        connection_.get(),
        "UPDATE tag_vocabularies SET tag_count=(SELECT COUNT(*) FROM tags "
        "WHERE vocabulary_id=?) WHERE id=?");
    updateCount.bindInteger(1, vocabId);
    updateCount.bindInteger(2, vocabId);
    if (updateCount.step() != SQLITE_DONE) {
      fail(connection_.get(), "failed to update custom tag vocabulary count");
    }
    transaction.commit();
    if (createdCount) *createdCount = inserted;
  }

  std::vector<TagSearchResult> output;
  output.reserve(uniqueNames.size());
  for (const auto& [norm, _] : uniqueNames) {
    if (auto it = resolved.find(norm); it != resolved.end()) {
      output.push_back(it->second);
    }
  }
  return output;
}

ImageTagDetails CatalogDatabase::imageTagDetails(
    std::string_view imageUuid) const {
  auto results = imageTagDetailsBatch({std::string(imageUuid)});
  return std::move(results.front());
}

std::vector<ImageTagDetails> CatalogDatabase::imageTagDetailsBatch(
    const std::vector<std::string>& imageUuids) const {
  if (imageUuids.empty() || imageUuids.size() > 100) {
    throw std::invalid_argument("image tag batch must contain 1 to 100 images");
  }
  std::unordered_map<std::string, std::size_t> resultIndex;
  resultIndex.reserve(imageUuids.size());
  std::vector<ImageTagDetails> results(imageUuids.size());
  for (std::size_t index = 0; index < imageUuids.size(); ++index) {
    core::requireUuidV7(imageUuids[index], "image UUID");
    if (!resultIndex.emplace(imageUuids[index], index).second) {
      throw std::invalid_argument("image tag batch IDs must be unique");
    }
    results[index].imageUuid = imageUuids[index];
  }

  const std::string existingSql =
      "SELECT uuid,has_alpha FROM images WHERE uuid IN (" +
      placeholders(imageUuids.size()) + ")";
  Statement existing(connection_.get(), existingSql.c_str());
  for (std::size_t index = 0; index < imageUuids.size(); ++index) {
    existing.bindText(static_cast<int>(index + 1), imageUuids[index]);
  }
  std::size_t found = 0;
  while (existing.step() == SQLITE_ROW) {
    auto& result = results[resultIndex.at(std::string(columnText(existing.get(), 0)))];
    result.pixelFormat = sqlite3_column_int(existing.get(), 1) != 0 ? "RGBA32" : "RGB24";
    ++found;
  }
  if (found != imageUuids.size()) {
    throw std::out_of_range("images UUID was not found");
  }

  const std::string collectionsSql =
      "SELECT i.uuid,c.uuid,c.name FROM collection_images ci "
      "JOIN images i ON i.id=ci.image_id "
      "JOIN collections c ON c.id=ci.collection_id WHERE i.uuid IN (" +
      placeholders(imageUuids.size()) +
      ") ORDER BY i.uuid,c.name COLLATE NOCASE,c.uuid";
  Statement collections(connection_.get(), collectionsSql.c_str());
  for (std::size_t index = 0; index < imageUuids.size(); ++index) {
    collections.bindText(static_cast<int>(index + 1), imageUuids[index]);
  }
  while (collections.step() == SQLITE_ROW) {
    auto& result = results[resultIndex.at(std::string(columnText(collections.get(), 0)))];
    result.collections.push_back({std::string(columnText(collections.get(), 1)),
                                  std::string(columnText(collections.get(), 2))});
  }

  const std::string effectiveSql =
      "SELECT i.uuid,t.uuid,t.name,t.category,e.confidence,e.source "
      "FROM effective_image_tags e JOIN images i ON i.id=e.image_id "
      "JOIN tags t ON t.id=e.tag_id WHERE i.uuid IN (" +
      placeholders(imageUuids.size()) +
      ") ORDER BY i.uuid,t.category,t.name,t.uuid";
  Statement effective(connection_.get(), effectiveSql.c_str());
  for (std::size_t index = 0; index < imageUuids.size(); ++index) {
    effective.bindText(static_cast<int>(index + 1), imageUuids[index]);
  }
  while (effective.step() == SQLITE_ROW) {
    auto& result = results[resultIndex.at(std::string(columnText(effective.get(), 0)))];
    EffectiveImageTag tag;
    tag.uuid = columnText(effective.get(), 1);
    tag.name = columnText(effective.get(), 2);
    tag.category = sqlite3_column_int(effective.get(), 3);
    if (sqlite3_column_type(effective.get(), 4) != SQLITE_NULL) {
      tag.confidence = sqlite3_column_double(effective.get(), 4);
    }
    tag.source = columnText(effective.get(), 5);
    result.effectiveTags.push_back(std::move(tag));
  }

  const std::string manualSql =
      "SELECT i.uuid,t.uuid,t.name,t.category,d.state "
      "FROM manual_tag_decisions d JOIN images i ON i.id=d.image_id "
      "JOIN tags t ON t.id=d.tag_id WHERE i.uuid IN (" +
      placeholders(imageUuids.size()) +
      ") ORDER BY i.uuid,t.category,t.name,t.uuid";
  Statement manual(connection_.get(), manualSql.c_str());
  for (std::size_t index = 0; index < imageUuids.size(); ++index) {
    manual.bindText(static_cast<int>(index + 1), imageUuids[index]);
  }
  while (manual.step() == SQLITE_ROW) {
    auto& result = results[resultIndex.at(std::string(columnText(manual.get(), 0)))];
    const std::string_view state = columnText(manual.get(), 4);
    if (state != "accepted" && state != "rejected") {
      throw std::runtime_error("manual tag decision state is invalid");
    }
    result.manualDecisions.push_back(
        {std::string(columnText(manual.get(), 1)),
         std::string(columnText(manual.get(), 2)),
         sqlite3_column_int(manual.get(), 3),
         state == "accepted" ? ManualTagDecision::accepted
                             : ManualTagDecision::rejected});
  }
  return results;
}

CatalogImagePage CatalogDatabase::queryImages(
    const CatalogImageQuery& query,
    std::optional<CatalogQueryCursor> cursor) const {
  if (query.limit == 0 || query.limit > 500) {
    throw std::invalid_argument("catalog query limit must be within [1, 500]");
  }
  switch (query.sortField) {
    case CatalogSortField::importedAt:
    case CatalogSortField::modifiedAt:
    case CatalogSortField::filename:
    case CatalogSortField::width:
    case CatalogSortField::height:
    case CatalogSortField::fileSize:
    case CatalogSortField::tagConfidence:
    case CatalogSortField::hue:
    case CatalogSortField::lightness:
    case CatalogSortField::random:
    case CatalogSortField::colorSimilarity:
    case CatalogSortField::colorWeight:
      break;
    default:
      throw std::invalid_argument("catalog query sort field is invalid");
  }
  if (query.sortDirection != SortDirection::ascending &&
      query.sortDirection != SortDirection::descending) {
    throw std::invalid_argument("catalog query sort direction is invalid");
  }
  std::optional<std::int64_t> sortTagId;
  if (query.sortField == CatalogSortField::tagConfidence) {
    if (!query.sortTagUuid) {
      throw std::invalid_argument(
          "tag confidence sort requires a tag UUID");
    }
    requireUuid(*query.sortTagUuid, "sort tag UUID");
    sortTagId = requireId(connection_.get(), "tags", *query.sortTagUuid);
  } else if (query.sortTagUuid) {
    throw std::invalid_argument(
        "sort tag UUID is only valid for tag confidence sorting");
  }

  CatalogImageFilterSql filterSql =
      buildCatalogImageFilterSql(connection_.get(), query);

  std::int64_t snapshotImportedAt = 0;
  std::int64_t snapshotImageId = 0;
  if (cursor) {
    if (cursor->imageId <= 0 || cursor->snapshotImageId <= 0) {
      throw std::invalid_argument("catalog query cursor image ID is invalid");
    }
    snapshotImportedAt = cursor->snapshotImportedAt;
    snapshotImageId = cursor->snapshotImageId;
  } else {
    Statement snapshot(
        connection_.get(),
        "SELECT COALESCE(MAX(imported_at),0),COALESCE(MAX(id),0) FROM images");
    if (snapshot.step() != SQLITE_ROW) {
      fail(connection_.get(), "failed to read catalog query snapshot");
    }
    snapshotImportedAt = sqlite3_column_int64(snapshot.get(), 0);
    snapshotImageId = sqlite3_column_int64(snapshot.get(), 1);
  }

  const bool colorSort = query.sortField == CatalogSortField::colorSimilarity ||
                         query.sortField == CatalogSortField::colorWeight;
  if (colorSort && query.colors.all.empty() && query.colors.any.empty()) {
    throw std::invalid_argument("color sorting requires at least one positive color term");
  }
  const std::string& colorCte = filterSql.ctePrefix;
  const std::string colorDistance =
      "((cs.oklab_l-ct.l)*(cs.oklab_l-ct.l)+"
      "(cs.oklab_a-ct.a)*(cs.oklab_a-ct.a)+"
      "(cs.oklab_b-ct.b)*(cs.oklab_b-ct.b))";
  const std::string colorMatch = "((ct.bucket>=0 AND cs.color_bucket=ct.bucket) OR "
      "(ct.bucket=-1 AND " + colorDistance + "<=ct.tolerance2))";
  const bool textSort = query.sortField == CatalogSortField::filename;
  const bool realSort = query.sortField == CatalogSortField::tagConfidence ||
                        query.sortField == CatalogSortField::hue ||
                        query.sortField == CatalogSortField::lightness || colorSort;
  if (cursor &&
      ((textSort && (!cursor->textSortValue || cursor->integerSortValue ||
                     cursor->realSortValue)) ||
       (realSort && (!cursor->realSortValue || cursor->integerSortValue ||
                     cursor->textSortValue)) ||
       (!textSort && !realSort &&
        (!cursor->integerSortValue || cursor->realSortValue ||
         cursor->textSortValue)))) {
    throw std::invalid_argument(
        "catalog query cursor does not match the requested sort field");
  }

  std::string sortExpression;
  switch (query.sortField) {
    case CatalogSortField::importedAt:
      sortExpression = "i.imported_at";
      break;
    case CatalogSortField::modifiedAt:
      sortExpression = "COALESCE(i.modified_at,-1)";
      break;
    case CatalogSortField::filename:
      sortExpression = "ia.normalized_name";
      break;
    case CatalogSortField::width:
      sortExpression = "COALESCE(i.width,-1)";
      break;
    case CatalogSortField::height:
      sortExpression = "COALESCE(i.height,-1)";
      break;
    case CatalogSortField::fileSize:
      sortExpression = "COALESCE(i.file_size,-1)";
      break;
    case CatalogSortField::tagConfidence:
      sortExpression =
          "COALESCE((SELECT eit_sort.confidence FROM effective_image_tags "
          "eit_sort WHERE eit_sort.image_id=i.id AND eit_sort.tag_id=" +
          std::to_string(*sortTagId) + "),-1.0)";
      break;
    case CatalogSortField::hue:
      sortExpression = "COALESCE(i.hue,-1.0)";
      break;
    case CatalogSortField::lightness:
      sortExpression = "COALESCE(i.lightness,-1.0)";
      break;
    case CatalogSortField::random:
      sortExpression = "((i.id * 1103515245 + 12345) & 2147483647)";
      break;
    case CatalogSortField::colorSimilarity:
      // Each positive term contributes its best matching swatch. Missing OR
      // alternatives contribute zero, so matching more requested colors ranks higher.
      sortExpression = "(SELECT AVG(COALESCE((SELECT MAX(CASE WHEN ct.bucket>=0 "
          "THEN 1.0 ELSE MAX(0.0,1.0-" + colorDistance + ") END) "
          "FROM image_color_swatches cs WHERE cs.image_id=i.id AND " + colorMatch +
          "),0.0)) FROM color_terms ct WHERE ct.kind<2)";
      break;
    case CatalogSortField::colorWeight:
      // Sum each swatch once even when several positive terms match it.
      sortExpression = "COALESCE((SELECT SUM(cs.weight) FROM image_color_swatches cs "
          "WHERE cs.image_id=i.id AND EXISTS (SELECT 1 FROM color_terms ct "
          "WHERE ct.kind<2 AND " + colorMatch + ")),0.0)";
      break;
  }
  const bool ascending = query.sortDirection == SortDirection::ascending;
  const std::string comparison = ascending ? ">" : "<";
  const std::string direction = ascending ? "ASC" : "DESC";

  const std::string selectPrefix =
      "SELECT i.id,i.uuid,ia.display_name,ia.normalized_name,i.file_size,"
      "i.width,i.height,i.modified_at,i.imported_at,i.color_bucket,"
      "i.availability," +
      sortExpression +
      ",ia.normalized_path,i.created_at,i.mime_type,i.hue,i.saturation,"
      "i.lightness,i.transparent_ratio,(SELECT rgb FROM image_color_swatches "
      "WHERE image_id=i.id AND rank=0),COALESCE((SELECT favorite FROM "
      "image_user_attributes WHERE image_id=i.id),0),(SELECT rating FROM "
      "image_user_attributes WHERE image_id=i.id),COALESCE((SELECT note FROM "
      "image_user_attributes WHERE image_id=i.id),'') ";
  std::string sql =
      "FROM images i JOIN image_assets ia ON ia.id=(SELECT MIN(ia0.id) "
      "FROM image_assets ia0 WHERE ia0.image_id=i.id) "
      "WHERE i.imported_at<=? AND i.id<=?";
  std::vector<QueryValue> values = std::move(filterSql.cteValues);
  values.emplace_back(snapshotImportedAt);
  values.emplace_back(snapshotImageId);
  if (sortTagId) {
    sql += " AND EXISTS (SELECT 1 FROM effective_image_tags eit_sort_filter "
           "WHERE eit_sort_filter.image_id=i.id AND eit_sort_filter.tag_id=?)";
    values.emplace_back(*sortTagId);
  }
  sql += filterSql.whereClauses;
  for (auto& value : filterSql.whereValues) {
    values.push_back(std::move(value));
  }
  CatalogImagePage page;
  page.snapshotImportedAt = snapshotImportedAt;
  page.snapshotImageId = snapshotImageId;
  if (!cursor) {
    const std::string countSql = colorCte + "SELECT COUNT(*) " + sql;
    Statement countStatement(connection_.get(), countSql.c_str());
    bindQueryValues(countStatement, values);
    if (countStatement.step() == SQLITE_ROW) {
      page.totalCount = static_cast<std::uint64_t>(
          sqlite3_column_int64(countStatement.get(), 0));
    }
  }
  sql = colorCte + selectPrefix + sql;
  if (cursor) {
    sql += " AND (" + sortExpression + comparison + "? OR (" + sortExpression +
           "=? AND i.id" + comparison + "?))";
    if (textSort) {
      values.emplace_back(*cursor->textSortValue);
      values.emplace_back(*cursor->textSortValue);
    } else if (realSort) {
      values.emplace_back(*cursor->realSortValue);
      values.emplace_back(*cursor->realSortValue);
    } else {
      values.emplace_back(*cursor->integerSortValue);
      values.emplace_back(*cursor->integerSortValue);
    }
    values.emplace_back(cursor->imageId);
  }
  sql += " ORDER BY " + sortExpression + ' ' + direction + ",i.id " + direction +
         " LIMIT ?";
  values.emplace_back(checkedInteger(query.limit + 1, "catalog query limit"));

  Statement statement(connection_.get(), sql.c_str());
  bindQueryValues(statement, values);
  std::vector<double> colorSortValues;
  while (statement.step() == SQLITE_ROW) {
    CatalogImageSummary item;
    item.id = sqlite3_column_int64(statement.get(), 0);
    item.uuid = std::string(columnText(statement.get(), 1));
    item.normalizedPath =
        core::pathFromPortableUtf8(columnText(statement.get(), 12));
    item.displayName = std::string(columnText(statement.get(), 2));
    item.normalizedName = std::string(columnText(statement.get(), 3));
    if (sqlite3_column_type(statement.get(), 4) != SQLITE_NULL) {
      item.fileSize = static_cast<std::uint64_t>(
          sqlite3_column_int64(statement.get(), 4));
    }
    if (sqlite3_column_type(statement.get(), 5) != SQLITE_NULL) {
      item.width = static_cast<std::uint32_t>(
          sqlite3_column_int64(statement.get(), 5));
    }
    if (sqlite3_column_type(statement.get(), 6) != SQLITE_NULL) {
      item.height = static_cast<std::uint32_t>(
          sqlite3_column_int64(statement.get(), 6));
    }
    if (sqlite3_column_type(statement.get(), 7) != SQLITE_NULL) {
      item.modifiedAt = sqlite3_column_int64(statement.get(), 7);
    }
    item.importedAt = sqlite3_column_int64(statement.get(), 8);
    if (sqlite3_column_type(statement.get(), 9) != SQLITE_NULL) {
      item.colorBucket = sqlite3_column_int(statement.get(), 9);
    }
    item.availability = std::string(columnText(statement.get(), 10));
    if (sqlite3_column_type(statement.get(), 13) != SQLITE_NULL) {
      item.createdAt = sqlite3_column_int64(statement.get(), 13);
    }
    if (sqlite3_column_type(statement.get(), 14) != SQLITE_NULL) {
      item.mimeType = std::string(columnText(statement.get(), 14));
    }
    if (sqlite3_column_type(statement.get(), 15) != SQLITE_NULL) item.hue = sqlite3_column_double(statement.get(), 15);
    if (sqlite3_column_type(statement.get(), 16) != SQLITE_NULL) item.saturation = sqlite3_column_double(statement.get(), 16);
    if (sqlite3_column_type(statement.get(), 17) != SQLITE_NULL) item.lightness = sqlite3_column_double(statement.get(), 17);
    if (sqlite3_column_type(statement.get(), 18) != SQLITE_NULL) item.transparentRatio = sqlite3_column_double(statement.get(), 18);
    if (sqlite3_column_type(statement.get(), 19) != SQLITE_NULL) item.primaryRgb = static_cast<std::uint32_t>(sqlite3_column_int64(statement.get(), 19));
    item.favorite = sqlite3_column_int(statement.get(), 20) != 0;
    if (sqlite3_column_type(statement.get(), 21) != SQLITE_NULL) {
      item.rating = sqlite3_column_int(statement.get(), 21);
    }
    item.note = std::string(columnText(statement.get(), 22));
    if (query.sortField == CatalogSortField::tagConfidence) {
      item.tagConfidence = sqlite3_column_double(statement.get(), 11);
    }
    if (colorSort) colorSortValues.push_back(sqlite3_column_double(statement.get(), 11));
    page.items.push_back(std::move(item));
  }
  if (page.items.size() > query.limit) {
    page.items.pop_back();
    const CatalogImageSummary& last = page.items.back();
    CatalogQueryCursor next;
    next.snapshotImportedAt = snapshotImportedAt;
    next.snapshotImageId = snapshotImageId;
    next.imageId = last.id;
    if (textSort) {
      next.textSortValue = last.normalizedName;
    } else if (realSort) {
      if (colorSort) next.realSortValue = colorSortValues.at(page.items.size() - 1);
      else if (query.sortField == CatalogSortField::tagConfidence) next.realSortValue = *last.tagConfidence;
      else if (query.sortField == CatalogSortField::hue) next.realSortValue = last.hue.value_or(-1.0);
      else next.realSortValue = last.lightness.value_or(-1.0);
    } else {
      switch (query.sortField) {
        case CatalogSortField::importedAt:
          next.integerSortValue = last.importedAt;
          break;
        case CatalogSortField::modifiedAt:
          next.integerSortValue = last.modifiedAt.value_or(-1);
          break;
        case CatalogSortField::width:
          next.integerSortValue = last.width ? *last.width : -1;
          break;
        case CatalogSortField::height:
          next.integerSortValue = last.height ? *last.height : -1;
          break;
        case CatalogSortField::fileSize:
          next.integerSortValue = last.fileSize
                                      ? checkedInteger(*last.fileSize, "file size")
                                      : -1;
          break;
        case CatalogSortField::random:
          next.integerSortValue = (last.id * 1103515245 + 12345) & 2147483647;
          break;
        case CatalogSortField::filename:
        case CatalogSortField::tagConfidence:
        case CatalogSortField::hue:
        case CatalogSortField::lightness:
        case CatalogSortField::colorSimilarity:
        case CatalogSortField::colorWeight:
          break;
      }
    }
    page.nextCursor = std::move(next);
  }
  loadDominantColors(connection_.get(), page.items);
  return page;
}

std::vector<CatalogImageSummary> CatalogDatabase::findImageSummaries(
    const std::vector<std::string>& imageUuids) const {
  if (imageUuids.empty() || imageUuids.size() > 100) {
    throw std::invalid_argument(
        "image summary IDs must contain between 1 and 100 items");
  }
  std::unordered_set<std::string> unique;
  unique.reserve(imageUuids.size());
  for (const auto& uuid : imageUuids) {
    requireUuid(uuid, "image summary UUID");
    if (!unique.insert(uuid).second) {
      throw std::invalid_argument("image summary UUIDs must be unique");
    }
  }
  const std::string sql =
      "SELECT i.id,i.uuid,ia.display_name,ia.normalized_name,i.file_size,"
      "i.width,i.height,i.modified_at,i.imported_at,i.color_bucket,"
      "i.availability,ia.normalized_path,i.created_at,i.mime_type,i.hue,"
      "i.saturation,i.lightness,i.transparent_ratio,ics.rgb,"
      "COALESCE(iua.favorite,0),iua.rating,COALESCE(iua.note,'') FROM images i "
      "JOIN image_assets ia ON ia.id=(SELECT MIN(ia0.id) FROM image_assets ia0 "
      "WHERE ia0.image_id=i.id) LEFT JOIN image_color_swatches ics ON "
      "ics.image_id=i.id AND ics.rank=0 LEFT JOIN image_user_attributes iua ON "
      "iua.image_id=i.id WHERE i.uuid IN (" +
      placeholders(imageUuids.size()) + ")";
  Statement statement(connection_.get(), sql.c_str());
  int binding = 1;
  for (const auto& uuid : imageUuids) statement.bindText(binding++, uuid);
  std::unordered_map<std::string, CatalogImageSummary> byUuid;
  while (statement.step() == SQLITE_ROW) {
    CatalogImageSummary item;
    item.id = sqlite3_column_int64(statement.get(), 0);
    item.uuid = std::string(columnText(statement.get(), 1));
    item.displayName = std::string(columnText(statement.get(), 2));
    item.normalizedName = std::string(columnText(statement.get(), 3));
    if (sqlite3_column_type(statement.get(), 4) != SQLITE_NULL) {
      item.fileSize = static_cast<std::uint64_t>(
          sqlite3_column_int64(statement.get(), 4));
    }
    if (sqlite3_column_type(statement.get(), 5) != SQLITE_NULL) {
      item.width = static_cast<std::uint32_t>(
          sqlite3_column_int64(statement.get(), 5));
    }
    if (sqlite3_column_type(statement.get(), 6) != SQLITE_NULL) {
      item.height = static_cast<std::uint32_t>(
          sqlite3_column_int64(statement.get(), 6));
    }
    if (sqlite3_column_type(statement.get(), 7) != SQLITE_NULL) {
      item.modifiedAt = sqlite3_column_int64(statement.get(), 7);
    }
    item.importedAt = sqlite3_column_int64(statement.get(), 8);
    if (sqlite3_column_type(statement.get(), 9) != SQLITE_NULL) {
      item.colorBucket = sqlite3_column_int(statement.get(), 9);
    }
    item.availability = std::string(columnText(statement.get(), 10));
    item.normalizedPath =
        core::pathFromPortableUtf8(columnText(statement.get(), 11));
    if (sqlite3_column_type(statement.get(), 12) != SQLITE_NULL) {
      item.createdAt = sqlite3_column_int64(statement.get(), 12);
    }
    if (sqlite3_column_type(statement.get(), 13) != SQLITE_NULL) {
      item.mimeType = std::string(columnText(statement.get(), 13));
    }
    if (sqlite3_column_type(statement.get(), 14) != SQLITE_NULL) {
      item.hue = sqlite3_column_double(statement.get(), 14);
    }
    if (sqlite3_column_type(statement.get(), 15) != SQLITE_NULL) {
      item.saturation = sqlite3_column_double(statement.get(), 15);
    }
    if (sqlite3_column_type(statement.get(), 16) != SQLITE_NULL) {
      item.lightness = sqlite3_column_double(statement.get(), 16);
    }
    if (sqlite3_column_type(statement.get(), 17) != SQLITE_NULL) {
      item.transparentRatio = sqlite3_column_double(statement.get(), 17);
    }
    if (sqlite3_column_type(statement.get(), 18) != SQLITE_NULL) {
      item.primaryRgb = static_cast<std::uint32_t>(
          sqlite3_column_int64(statement.get(), 18));
    }
    item.favorite = sqlite3_column_int(statement.get(), 19) != 0;
    if (sqlite3_column_type(statement.get(), 20) != SQLITE_NULL) {
      item.rating = sqlite3_column_int(statement.get(), 20);
    }
    item.note = std::string(columnText(statement.get(), 21));
    byUuid.emplace(item.uuid, std::move(item));
  }
  std::vector<CatalogImageSummary> result;
  result.reserve(imageUuids.size());
  for (const auto& uuid : imageUuids) {
    auto found = byUuid.find(uuid);
    if (found == byUuid.end()) {
      throw std::out_of_range("image summary UUID was not found");
    }
    result.push_back(std::move(found->second));
  }
  loadDominantColors(connection_.get(), result);
  return result;
}

std::vector<DesktopImageAssetReference>
CatalogDatabase::listDesktopImageAssets() const {
  Statement statement(
      connection_.get(),
      "SELECT i.uuid,ia.uuid,ia.normalized_path,i.file_size,i.modified_at,"
      "(SELECT COUNT(*) FROM image_assets ac WHERE ac.image_id=i.id) "
      "FROM images i JOIN image_assets ia ON ia.id=(SELECT MIN(ia0.id) "
      "FROM image_assets ia0 WHERE ia0.image_id=i.id AND "
      "ia0.provider='desktop_path') ORDER BY i.id");
  std::vector<DesktopImageAssetReference> result;
  while (statement.step() == SQLITE_ROW) {
    DesktopImageAssetReference item;
    item.imageUuid = std::string(columnText(statement.get(), 0));
    item.assetUuid = std::string(columnText(statement.get(), 1));
    item.normalizedPath =
        core::pathFromPortableUtf8(columnText(statement.get(), 2));
    if (sqlite3_column_type(statement.get(), 3) != SQLITE_NULL) {
      item.fileSize = static_cast<std::uint64_t>(
          sqlite3_column_int64(statement.get(), 3));
    }
    if (sqlite3_column_type(statement.get(), 4) != SQLITE_NULL) {
      item.modifiedAt = sqlite3_column_int64(statement.get(), 4);
    }
    item.assetCount =
        static_cast<std::size_t>(sqlite3_column_int64(statement.get(), 5));
    result.push_back(std::move(item));
  }
  return result;
}

std::vector<DesktopImageAvailabilityState>
CatalogDatabase::listDesktopImageAvailabilityUnderPrefix(
    const std::filesystem::path& normalizedRoot) const {
  std::string prefix = core::pathToPortableUtf8(normalizedRoot);
  if (prefix.empty()) return {};
  if (prefix.back() != '/') {
    prefix.push_back('/');
  }
  std::string upperBound = prefix;
  upperBound.back() = static_cast<char>('/' + 1);

  Statement statement(
      connection_.get(),
      "SELECT i.uuid,ia.normalized_path,i.availability,"
      "NOT EXISTS(SELECT 1 FROM image_assets ia2 "
      "WHERE ia2.image_id=i.id AND ia2.provider='desktop_path' "
      "AND ia2.availability<>i.availability) "
      "FROM image_assets ia "
      "JOIN images i ON i.id=ia.image_id "
      "WHERE ia.provider='desktop_path' "
      "AND ia.normalized_path>=? AND ia.normalized_path<? "
      "AND ia.id=(SELECT MIN(ia0.id) FROM image_assets ia0 "
      "WHERE ia0.image_id=i.id AND ia0.provider='desktop_path') "
      "ORDER BY i.id");
  statement.bindText(1, prefix);
  statement.bindText(2, upperBound);
  std::vector<DesktopImageAvailabilityState> result;
  while (statement.step() == SQLITE_ROW) {
    DesktopImageAvailabilityState item;
    item.imageUuid = std::string(columnText(statement.get(), 0));
    item.normalizedPath =
        core::pathFromPortableUtf8(columnText(statement.get(), 1));
    item.availability = std::string(columnText(statement.get(), 2));
    item.assetsMatch = sqlite3_column_int(statement.get(), 3) != 0;
    result.push_back(std::move(item));
  }
  return result;
}

}  // namespace tagger::catalog
