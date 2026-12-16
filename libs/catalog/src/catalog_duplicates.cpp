#include "catalog_database_internal.hpp"

#include "tagger/core/portable_path.hpp"
#include "tagger/core/uuid.hpp"

#include <json/json.h>
#include <sqlite3.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace tagger::catalog {
using namespace detail;

namespace {

std::array<std::uint8_t, 8> hashBytes(std::uint64_t value) {
  std::array<std::uint8_t, 8> result{};
  for (int index = 7; index >= 0; --index) {
    result[static_cast<std::size_t>(index)] =
        static_cast<std::uint8_t>(value & 0xffU);
    value >>= 8;
  }
  return result;
}

std::optional<std::uint64_t> readOptionalHash(sqlite3_stmt* statement,
                                              int index) {
  if (sqlite3_column_type(statement, index) == SQLITE_NULL) return std::nullopt;
  if (sqlite3_column_bytes(statement, index) != 8) {
    throw std::runtime_error("catalog contains invalid fingerprint hash bytes");
  }
  const auto* bytes = static_cast<const std::uint8_t*>(
      sqlite3_column_blob(statement, index));
  if (bytes == nullptr) {
    throw std::runtime_error("catalog contains an invalid fingerprint hash");
  }
  std::uint64_t value = 0;
  for (int offset = 0; offset < 8; ++offset) {
    value = (value << 8) | bytes[offset];
  }
  return value;
}

void bindOptionalHash(Statement& statement, int index,
                      const std::optional<std::uint64_t>& value) {
  if (!value) {
    statement.bindNull(index);
    return;
  }
  const auto bytes = hashBytes(*value);
  statement.bindBlob(index, bytes.data(), bytes.size());
}

std::string_view duplicateStatusName(DuplicateGroupStatus status) {
  switch (status) {
    case DuplicateGroupStatus::candidate: return "candidate";
    case DuplicateGroupStatus::confirmed: return "confirmed";
    case DuplicateGroupStatus::ignored: return "ignored";
  }
  throw std::invalid_argument("duplicate group status is invalid");
}

DuplicateGroupStatus parseDuplicateStatus(std::string_view value) {
  if (value == "candidate") return DuplicateGroupStatus::candidate;
  if (value == "confirmed") return DuplicateGroupStatus::confirmed;
  if (value == "ignored") return DuplicateGroupStatus::ignored;
  throw std::runtime_error("catalog contains invalid duplicate group status");
}

DuplicateGroup readDuplicateGroup(sqlite3* database, Statement& statement) {
  DuplicateGroup result;
  result.id = sqlite3_column_int64(statement.get(), 0);
  result.uuid = std::string(columnText(statement.get(), 1));
  result.algorithm = std::string(columnText(statement.get(), 2));
  result.algorithmVersion = sqlite3_column_int(statement.get(), 3);
  result.status = parseDuplicateStatus(columnText(statement.get(), 4));
  if (sqlite3_column_type(statement.get(), 5) != SQLITE_NULL) {
    result.canonicalImageUuid = std::string(columnText(statement.get(), 5));
  }
  result.createdAt = sqlite3_column_int64(statement.get(), 6);
  result.updatedAt = sqlite3_column_int64(statement.get(), 7);

  Statement members(
      database,
      "SELECT i.uuid,dgm.distance FROM duplicate_group_members dgm "
      "JOIN images i ON i.id=dgm.image_id WHERE dgm.group_id=? "
      "ORDER BY dgm.image_id");
  members.bindInteger(1, result.id);
  while (members.step() == SQLITE_ROW) {
    DuplicateImageMatch member;
    member.imageUuid = std::string(columnText(members.get(), 0));
    if (sqlite3_column_type(members.get(), 1) != SQLITE_NULL) {
      member.distance = sqlite3_column_double(members.get(), 1);
    }
    result.members.push_back(std::move(member));
  }
  return result;
}

}  // namespace

FingerprintSearch CatalogDatabase::searchFingerprints(
    std::string_view imageUuid, int version, std::size_t limit) const {
  requireUuid(imageUuid, "reference image UUID");
  if (limit == 0 || limit > 100 || version <= 0) {
    throw std::invalid_argument("invalid fingerprint search limit or version");
  }
  // Use the same catalog snapshot for both sides of the comparison. Keep the
  // reference row so an unindexed seed is distinct from zero other matches.
  Statement query(connection_.get(), R"sql(
    WITH eligible AS (
      SELECT id, uuid, content_hash, phash, dhash, center_phash FROM images
      WHERE availability='available' AND analysis_version=?
        AND exact_hash_algorithm='sha256' AND length(content_hash)=32
        AND file_size=fingerprint_file_size AND modified_at=fingerprint_modified_at
        AND length(phash)=8 AND length(dhash)=8 AND length(center_phash)=8
    )
    SELECT i.uuid, i.content_hash=s.content_hash, i.phash, i.dhash, i.center_phash,
           s.phash, s.dhash, s.center_phash
    FROM eligible s CROSS JOIN eligible i
    WHERE s.uuid=? AND NOT EXISTS (
      SELECT 1 FROM duplicate_exclusions
      WHERE image_id_a=min(s.id,i.id) AND image_id_b=max(s.id,i.id)
    )
  )sql");
  query.bindInteger(1, version);
  query.bindText(2, imageUuid);
  FingerprintSearch result;
  const auto better = [](const FingerprintHit& a, const FingerprintHit& b) {
    if (a.sameContentHash != b.sameContentHash) return a.sameContentHash;
    return std::tie(a.differingBits, a.imageUuid) < std::tie(b.differingBits, b.imageUuid);
  };
  auto& hits = result.hits;
  while (query.step() == SQLITE_ROW) {
    auto* row = query.get();
    const auto uuid = columnText(row, 0);
    if (uuid == imageUuid) {
      result.referenceIndexed = true;
      continue;
    }
    ++result.compared;
    int distance = 0;
    for (int i = 2; i <= 4; ++i) {
      distance += std::popcount(readOptionalHash(row, i).value() ^
                                readOptionalHash(row, i + 3).value());
    }
    hits.push_back({std::string(uuid), sqlite3_column_int(row, 1) != 0, distance});
    std::push_heap(hits.begin(), hits.end(), better);
    if (hits.size() > limit) {
      std::pop_heap(hits.begin(), hits.end(), better);
      hits.pop_back();
    }
  }
  std::sort_heap(hits.begin(), hits.end(), better);
  return result;
}

void CatalogDatabase::updateImageFingerprint(
    const ImageFingerprint& fingerprint) {
  requireUuid(fingerprint.imageUuid, "fingerprint image UUID");
  if (fingerprint.exactHashAlgorithm.empty() ||
      fingerprint.exactHashAlgorithm.size() > 64) {
    throw std::invalid_argument(
        "exact hash algorithm must be within [1, 64] characters");
  }
  if (fingerprint.contentHash.empty() || fingerprint.contentHash.size() > 128) {
    throw std::invalid_argument("content hash must be within [1, 128] bytes");
  }
  if (fingerprint.analysisVersion <= 0) {
    throw std::invalid_argument("fingerprint analysis version must be positive");
  }
  if ((fingerprint.mean && !std::isfinite(*fingerprint.mean)) ||
      (fingerprint.deviation &&
       (!std::isfinite(*fingerprint.deviation) || *fingerprint.deviation < 0.0))) {
    throw std::invalid_argument("fingerprint statistics are invalid");
  }
  Statement statement(
      connection_.get(),
      "UPDATE images SET exact_hash_algorithm=?,content_hash=?,phash=?,dhash=?,"
      "center_phash=?,analysis_version=?,updated_at=?,fingerprint_file_size=?,"
      "fingerprint_modified_at=?,fingerprint_mean=?,fingerprint_deviation=?,"
      "fingerprint_updated_at=? WHERE uuid=?");
  statement.bindText(1, fingerprint.exactHashAlgorithm);
  statement.bindBlob(2, fingerprint.contentHash.data(),
                     fingerprint.contentHash.size());
  bindOptionalHash(statement, 3, fingerprint.perceptualHash);
  bindOptionalHash(statement, 4, fingerprint.differenceHash);
  bindOptionalHash(statement, 5, fingerprint.centerPerceptualHash);
  statement.bindInteger(6, fingerprint.analysisVersion);
  statement.bindInteger(7, fingerprint.updatedAt);
  bindOptionalInteger(statement, 8, fingerprint.sourceFileSize,
                      "fingerprint source file size");
  if (fingerprint.sourceModifiedAt) statement.bindInteger(9, *fingerprint.sourceModifiedAt);
  else statement.bindNull(9);
  if (fingerprint.mean) statement.bindReal(10, *fingerprint.mean);
  else statement.bindNull(10);
  if (fingerprint.deviation) statement.bindReal(11, *fingerprint.deviation);
  else statement.bindNull(11);
  statement.bindInteger(12, fingerprint.updatedAt);
  statement.bindText(13, fingerprint.imageUuid);
  if (statement.step() != SQLITE_DONE) {
    fail(connection_.get(), "failed to update image fingerprint");
  }
  if (sqlite3_changes(connection_.get()) != 1) {
    throw std::out_of_range("fingerprint image UUID was not found");
  }
}

std::optional<ImageFingerprint> CatalogDatabase::findImageFingerprint(
    std::string_view imageUuid) const {
  requireUuid(imageUuid, "fingerprint image UUID");
  Statement statement(
      connection_.get(),
      "SELECT exact_hash_algorithm,content_hash,phash,dhash,center_phash,"
      "analysis_version,fingerprint_updated_at,fingerprint_file_size,"
      "fingerprint_modified_at,fingerprint_mean,fingerprint_deviation "
      "FROM images WHERE uuid=?");
  statement.bindText(1, imageUuid);
  if (statement.step() != SQLITE_ROW) return std::nullopt;
  if (sqlite3_column_type(statement.get(), 0) == SQLITE_NULL ||
      sqlite3_column_type(statement.get(), 1) == SQLITE_NULL ||
      sqlite3_column_type(statement.get(), 5) == SQLITE_NULL ||
      sqlite3_column_type(statement.get(), 6) == SQLITE_NULL) {
    return std::nullopt;
  }
  ImageFingerprint result;
  result.imageUuid = std::string(imageUuid);
  result.exactHashAlgorithm = std::string(columnText(statement.get(), 0));
  const int contentSize = sqlite3_column_bytes(statement.get(), 1);
  const auto* content = static_cast<const std::uint8_t*>(
      sqlite3_column_blob(statement.get(), 1));
  if (content == nullptr || contentSize <= 0 || contentSize > 128) {
    throw std::runtime_error("catalog contains invalid fingerprint content hash");
  }
  result.contentHash.assign(content, content + contentSize);
  result.perceptualHash = readOptionalHash(statement.get(), 2);
  result.differenceHash = readOptionalHash(statement.get(), 3);
  result.centerPerceptualHash = readOptionalHash(statement.get(), 4);
  result.analysisVersion = sqlite3_column_int(statement.get(), 5);
  result.updatedAt = sqlite3_column_int64(statement.get(), 6);
  if (sqlite3_column_type(statement.get(), 7) != SQLITE_NULL) {
    const auto size = sqlite3_column_int64(statement.get(), 7);
    if (size < 0) throw std::runtime_error("catalog contains invalid fingerprint file size");
    result.sourceFileSize = static_cast<std::uint64_t>(size);
  }
  if (sqlite3_column_type(statement.get(), 8) != SQLITE_NULL) {
    result.sourceModifiedAt = sqlite3_column_int64(statement.get(), 8);
  }
  if (sqlite3_column_type(statement.get(), 9) != SQLITE_NULL) {
    result.mean = sqlite3_column_double(statement.get(), 9);
  }
  if (sqlite3_column_type(statement.get(), 10) != SQLITE_NULL) {
    result.deviation = sqlite3_column_double(statement.get(), 10);
  }
  return result;
}

std::vector<std::string> CatalogDatabase::findImagesByExactHash(
    std::string_view algorithm, const std::vector<std::uint8_t>& contentHash,
    std::size_t limit) const {
  if (algorithm.empty() || algorithm.size() > 64 || contentHash.empty() ||
      contentHash.size() > 128) {
    throw std::invalid_argument("exact hash query identity is invalid");
  }
  if (limit == 0 || limit > 1000) {
    throw std::invalid_argument("exact hash query limit must be within [1, 1000]");
  }
  Statement statement(
      connection_.get(),
      "SELECT uuid FROM images WHERE exact_hash_algorithm=? AND content_hash=? "
      "ORDER BY id LIMIT ?");
  statement.bindText(1, algorithm);
  statement.bindBlob(2, contentHash.data(), contentHash.size());
  statement.bindInteger(3, checkedInteger(limit, "exact hash query limit"));
  std::vector<std::string> result;
  while (statement.step() == SQLITE_ROW) {
    result.emplace_back(columnText(statement.get(), 0));
  }
  return result;
}

DuplicateGroup CatalogDatabase::createDuplicateGroup(
    const NewDuplicateGroup& group) {
  core::requireUuidV7(group.uuid, "duplicate group UUID");
  if (group.algorithm.empty() || group.algorithm.size() > 128) {
    throw std::invalid_argument(
        "duplicate algorithm must be within [1, 128] characters");
  }
  if (group.algorithmVersion <= 0) {
    throw std::invalid_argument("duplicate algorithm version must be positive");
  }
  if (group.members.size() < 2 || group.members.size() > 100) {
    throw std::invalid_argument(
        "duplicate group must contain between 2 and 100 images");
  }
  std::unordered_set<std::string> unique;
  unique.reserve(group.members.size());
  for (const auto& member : group.members) {
    requireUuid(member.imageUuid, "duplicate member image UUID");
    if (!unique.insert(member.imageUuid).second) {
      throw std::invalid_argument("duplicate group members must be unique");
    }
    if (member.distance &&
        (!std::isfinite(*member.distance) || *member.distance < 0.0)) {
      throw std::invalid_argument(
          "duplicate member distance must be finite and non-negative");
    }
  }
  if (group.canonicalImageUuid) {
    throw std::invalid_argument(
        "candidate duplicate group must not have a canonical image");
  }

  Transaction transaction(connection_.get());
  std::vector<std::int64_t> imageIds;
  imageIds.reserve(group.members.size());
  for (const auto& member : group.members) {
    imageIds.push_back(requireId(connection_.get(), "images", member.imageUuid));
  }
  for (std::size_t left = 0; left < imageIds.size(); ++left) {
    for (std::size_t right = left + 1; right < imageIds.size(); ++right) {
      const auto [first, second] = std::minmax(imageIds[left], imageIds[right]);
      Statement excluded(
          connection_.get(),
          "SELECT 1 FROM duplicate_exclusions WHERE image_id_a=? AND image_id_b=?");
      excluded.bindInteger(1, first);
      excluded.bindInteger(2, second);
      if (excluded.step() == SQLITE_ROW) {
        throw std::invalid_argument(
            "duplicate group contains a user-excluded image pair");
      }
    }
  }

  Statement insertGroup(
      connection_.get(),
      "INSERT INTO duplicate_groups(uuid,algorithm,algorithm_version,status,"
      "canonical_image_id,created_at,updated_at) "
      "VALUES(?,?,?,'candidate',?,?,?) RETURNING id");
  insertGroup.bindText(1, group.uuid);
  insertGroup.bindText(2, group.algorithm);
  insertGroup.bindInteger(3, group.algorithmVersion);
  insertGroup.bindNull(4);
  insertGroup.bindInteger(5, group.createdAt);
  insertGroup.bindInteger(6, group.createdAt);
  if (insertGroup.step() != SQLITE_ROW) {
    fail(connection_.get(), "failed to create duplicate group");
  }
  const std::int64_t groupId = sqlite3_column_int64(insertGroup.get(), 0);
  if (insertGroup.step() != SQLITE_DONE) {
    fail(connection_.get(), "failed to finish duplicate group creation");
  }

  Statement insertMember(
      connection_.get(),
      "INSERT INTO duplicate_group_members(group_id,image_id,distance) VALUES(?,?,?)");
  for (std::size_t index = 0; index < group.members.size(); ++index) {
    insertMember.bindInteger(1, groupId);
    insertMember.bindInteger(2, imageIds[index]);
    if (group.members[index].distance) {
      insertMember.bindReal(3, *group.members[index].distance);
    } else {
      insertMember.bindNull(3);
    }
    if (insertMember.step() != SQLITE_DONE) {
      fail(connection_.get(), "failed to create duplicate group member");
    }
    insertMember.reset();
  }
  transaction.commit();
  const auto created = findDuplicateGroup(group.uuid);
  if (!created) throw std::runtime_error("created duplicate group disappeared");
  return *created;
}

std::optional<DuplicateGroup> CatalogDatabase::findDuplicateGroup(
    std::string_view uuid) const {
  requireUuid(uuid, "duplicate group UUID");
  Statement statement(
      connection_.get(),
      "SELECT dg.id,dg.uuid,dg.algorithm,dg.algorithm_version,dg.status,"
      "ci.uuid,dg.created_at,dg.updated_at FROM duplicate_groups dg "
      "LEFT JOIN images ci ON ci.id=dg.canonical_image_id WHERE dg.uuid=?");
  statement.bindText(1, uuid);
  if (statement.step() != SQLITE_ROW) return std::nullopt;
  return readDuplicateGroup(connection_.get(), statement);
}

std::vector<DuplicateGroup> CatalogDatabase::listDuplicateGroups(
    std::optional<DuplicateGroupStatus> status, std::size_t limit) const {
  if (limit == 0 || limit > 1000) {
    throw std::invalid_argument(
        "duplicate group list limit must be within [1, 1000]");
  }
  std::string sql =
      "SELECT dg.id,dg.uuid,dg.algorithm,dg.algorithm_version,dg.status,"
      "ci.uuid,dg.created_at,dg.updated_at FROM duplicate_groups dg "
      "LEFT JOIN images ci ON ci.id=dg.canonical_image_id "
      "WHERE (SELECT COUNT(*) FROM duplicate_group_members dgm "
      "WHERE dgm.group_id=dg.id)>=2";
  if (status) sql += " AND dg.status=?";
  sql += " ORDER BY dg.updated_at DESC,dg.id DESC LIMIT ?";
  Statement statement(connection_.get(), sql.c_str());
  int index = 1;
  if (status) statement.bindText(index++, duplicateStatusName(*status));
  statement.bindInteger(index, checkedInteger(limit, "duplicate group list limit"));
  std::vector<DuplicateGroup> result;
  while (statement.step() == SQLITE_ROW) {
    result.push_back(readDuplicateGroup(connection_.get(), statement));
  }
  return result;
}

void CatalogDatabase::reviewDuplicateGroup(
    std::string_view uuid, DuplicateGroupStatus status,
    std::optional<std::string_view> canonicalImageUuid,
    std::int64_t updatedAt) {
  requireUuid(uuid, "duplicate group UUID");
  if (status == DuplicateGroupStatus::confirmed && !canonicalImageUuid) {
    throw std::invalid_argument(
        "confirmed duplicate group requires a canonical image");
  }
  if (status != DuplicateGroupStatus::confirmed && canonicalImageUuid) {
    throw std::invalid_argument(
        "only confirmed duplicate groups may have a canonical image");
  }
  Transaction transaction(connection_.get());
  const std::int64_t groupId =
      requireId(connection_.get(), "duplicate_groups", uuid);
  std::optional<std::int64_t> canonicalId;
  if (canonicalImageUuid) {
    requireUuid(*canonicalImageUuid, "canonical image UUID");
    canonicalId = requireId(connection_.get(), "images", *canonicalImageUuid);
    Statement member(connection_.get(),
                     "SELECT 1 FROM duplicate_group_members "
                     "WHERE group_id=? AND image_id=?");
    member.bindInteger(1, groupId);
    member.bindInteger(2, *canonicalId);
    if (member.step() != SQLITE_ROW) {
      throw std::invalid_argument(
          "duplicate canonical image must be a group member");
    }
  }
  Statement update(
      connection_.get(),
      "UPDATE duplicate_groups SET status=?,canonical_image_id=?,updated_at=? "
      "WHERE id=?");
  update.bindText(1, duplicateStatusName(status));
  if (canonicalId) update.bindInteger(2, *canonicalId);
  else update.bindNull(2);
  update.bindInteger(3, updatedAt);
  update.bindInteger(4, groupId);
  if (update.step() != SQLITE_DONE || sqlite3_changes(connection_.get()) != 1) {
    fail(connection_.get(), "failed to review duplicate group");
  }
  transaction.commit();
}

void CatalogDatabase::excludeDuplicatePair(std::string_view imageUuidA,
                                           std::string_view imageUuidB,
                                           std::int64_t createdAt) {
  requireUuid(imageUuidA, "excluded image UUID");
  requireUuid(imageUuidB, "excluded image UUID");
  if (imageUuidA == imageUuidB) {
    throw std::invalid_argument("cannot exclude an image from itself");
  }
  const std::int64_t imageIdA =
      requireId(connection_.get(), "images", imageUuidA);
  const std::int64_t imageIdB =
      requireId(connection_.get(), "images", imageUuidB);
  const std::int64_t first = std::min(imageIdA, imageIdB);
  const std::int64_t second = std::max(imageIdA, imageIdB);
  Statement statement(
      connection_.get(),
      "INSERT INTO duplicate_exclusions(image_id_a,image_id_b,created_at) "
      "VALUES(?,?,?) ON CONFLICT(image_id_a,image_id_b) DO NOTHING");
  statement.bindInteger(1, first);
  statement.bindInteger(2, second);
  statement.bindInteger(3, createdAt);
  if (statement.step() != SQLITE_DONE) {
    fail(connection_.get(), "failed to exclude duplicate pair");
  }
}

bool CatalogDatabase::isDuplicatePairExcluded(
    std::string_view imageUuidA, std::string_view imageUuidB) const {
  requireUuid(imageUuidA, "excluded image UUID");
  requireUuid(imageUuidB, "excluded image UUID");
  if (imageUuidA == imageUuidB) return false;
  const std::int64_t imageIdA =
      requireId(connection_.get(), "images", imageUuidA);
  const std::int64_t imageIdB =
      requireId(connection_.get(), "images", imageUuidB);
  const std::int64_t first = std::min(imageIdA, imageIdB);
  const std::int64_t second = std::max(imageIdA, imageIdB);
  Statement statement(
      connection_.get(),
      "SELECT 1 FROM duplicate_exclusions WHERE image_id_a=? AND image_id_b=?");
  statement.bindInteger(1, first);
  statement.bindInteger(2, second);
  return statement.step() == SQLITE_ROW;
}

}  // namespace tagger::catalog
