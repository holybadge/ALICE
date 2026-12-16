#include "tagger/catalog/catalog_database.hpp"
#include "tagger/core/uuid.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace tagger::catalog;
namespace fs = std::filesystem;

void require(bool condition, std::string_view message) {
  if (!condition) throw std::runtime_error(std::string(message));
}

template <typename Function>
void requireThrows(Function&& function, std::string_view expected) {
  try {
    function();
  } catch (const std::exception& error) {
    if (std::string_view(error.what()).find(expected) == std::string_view::npos) {
      throw std::runtime_error("expected exception containing '" +
                               std::string(expected) + "', got: " + error.what());
    }
    return;
  }
  throw std::runtime_error("expected exception was not thrown");
}

std::string uuid(std::uint64_t timestamp, std::uint8_t discriminator) {
  std::array<std::uint8_t, 10> random{};
  random.back() = discriminator;
  return tagger::core::uuidV7FromParts(timestamp, random);
}

NewImageAsset image(std::string imageUuid, std::string assetUuid,
                    std::string name, std::int64_t importedAt) {
  NewImageAsset result;
  result.imageUuid = std::move(imageUuid);
  result.assetUuid = std::move(assetUuid);
  result.providerAssetId = "/pictures/" + name;
  result.normalizedPath = result.providerAssetId;
  result.displayName = name;
  result.normalizedName = name;
  result.extension = "png";
  result.mimeType = "image/png";
  result.modifiedAt = 150;
  result.fileSize = 100;
  result.width = 640;
  result.height = 480;
  result.importedAt = importedAt;
  return result;
}

NewDuplicateGroup group(std::string id,
                        std::vector<DuplicateImageMatch> members,
                        std::int64_t createdAt) {
  NewDuplicateGroup result;
  result.uuid = std::move(id);
  result.algorithm = "phash-ssim";
  result.algorithmVersion = 1;
  result.members = std::move(members);
  result.createdAt = createdAt;
  return result;
}

}  // namespace

int main() {
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path root = fs::temp_directory_path() /
                        ("tagger-catalog-duplicates-" + std::to_string(nonce));
  try {
    fs::create_directories(root);
    {
    auto database = CatalogDatabase::open(fs::absolute(root / "catalog.sqlite3"));
    const std::string first = uuid(1000, 1);
    const std::string second = uuid(1001, 2);
    const std::string third = uuid(1002, 3);
    static_cast<void>(database.addDesktopImageAsset(
        image(first, uuid(1000, 11), "first.png", 100)));
    static_cast<void>(database.addDesktopImageAsset(
        image(second, uuid(1001, 12), "second.png", 101)));
    static_cast<void>(database.addDesktopImageAsset(
        image(third, uuid(1002, 13), "third.png", 102)));

    const std::vector<std::uint8_t> digest = {0x00, 0x01, 0x00, 0xff, 0x42};
    database.updateImageFingerprint(
        {first, "sha256", digest, 0x0123456789abcdefULL,
         0xfedcba9876543210ULL, 0x0011223344556677ULL, 1, 200,
         1234, 150, 112.5, 31.25});
    database.updateImageFingerprint(
        {second, "sha256", digest, 0x0123456789abcdefULL,
         std::nullopt, std::nullopt, 1, 201});
    const auto exact = database.findImagesByExactHash("sha256", digest);
    require(exact.size() == 2 && exact[0] == first && exact[1] == second,
            "binary exact hash lookup is incorrect");
    const auto storedFingerprint = database.findImageFingerprint(first);
    require(storedFingerprint &&
                storedFingerprint->contentHash == digest &&
                storedFingerprint->perceptualHash == 0x0123456789abcdefULL &&
                storedFingerprint->differenceHash == 0xfedcba9876543210ULL &&
                storedFingerprint->centerPerceptualHash == 0x0011223344556677ULL &&
                storedFingerprint->sourceFileSize == 1234 &&
                storedFingerprint->sourceModifiedAt == 150 &&
                storedFingerprint->mean == 112.5 &&
                storedFingerprint->deviation == 31.25,
            "fingerprint cache metadata did not round trip");
    require(!database.findImageFingerprint(third),
            "image without fingerprint returned a cache record");
    require(database.findImagesByExactHash("blake3", digest).empty(),
            "hash lookup ignored algorithm identity");
    requireThrows(
        [&] {
          database.updateImageFingerprint(
              {uuid(9999, 9), "sha256", digest, std::nullopt, std::nullopt,
               std::nullopt, 1, 202});
        },
        "not found");
    requireThrows(
        [&] {
          database.updateImageFingerprint(
              {third, "sha256", {}, std::nullopt, std::nullopt, std::nullopt,
               1, 202});
        },
        "content hash");

    require(!database.searchFingerprints(first, 1, 10).referenceIndexed,
            "stale reference fingerprint was accepted");
    const std::vector<std::uint8_t> sha(32, 1);
    database.updateImageFingerprint({first, "sha256", sha, 0, 0, 0, 1, 300, 100, 150});
    database.updateImageFingerprint({third, "sha256", std::vector<std::uint8_t>(32, 2),
                                     3, 4, 1, 1, 300, 100, 150});
    database.updateImageFingerprint({second, "sha256", sha, 0, 0, 0, 1, 300, 100, 149});
    const auto stale = database.searchFingerprints(first, 1, 2);
    require(stale.compared == 1 && stale.hits[0].imageUuid == third &&
                !database.searchFingerprints(second, 1, 2).referenceIndexed,
            "changed mtime did not invalidate both sides of a fingerprint search");
    database.updateImageFingerprint({second, "sha256", sha, 0, 0, 0, 1, 300, 100, 150});
    const auto similar = database.searchFingerprints(first, 1, 2);
    require(similar.referenceIndexed && similar.compared == 2 && similar.hits.size() == 2 &&
                similar.hits[0].imageUuid == second && similar.hits[0].sameContentHash &&
                !similar.hits[1].sameContentHash && similar.hits[1].differingBits == 4,
            "fingerprint search did not distinguish exact hashes and visual distance");
    const auto top = database.searchFingerprints(third, 1, 1);
    require(top.compared == 2 && top.hits.size() == 1 && top.hits[0].imageUuid == first,
            "fingerprint top-k tie break was unstable");
    require(!database.searchFingerprints(first, 2, 2).referenceIndexed,
            "incompatible fingerprint version returned results");
    requireThrows([&] { static_cast<void>(database.searchFingerprints(first, 1, 101)); },
                  "limit");

    const std::string groupId = uuid(2000, 1);
    NewDuplicateGroup candidate = group(
        groupId, {{first, 0.0}, {second, 0.125}, {third, std::nullopt}}, 300);
    const DuplicateGroup created = database.createDuplicateGroup(candidate);
    require(created.uuid == groupId &&
                created.status == DuplicateGroupStatus::candidate &&
                !created.canonicalImageUuid && created.members.size() == 3 &&
                created.members[0].imageUuid == first &&
                created.members[1].distance == 0.125,
            "duplicate candidate group is incorrect");
    requireThrows(
        [&] { static_cast<void>(database.createDuplicateGroup(candidate)); },
        "failed to execute SQLite statement");

    requireThrows(
        [&] {
          auto invalid = group(uuid(2001, 2), {{first, -1.0}, {second, 0.0}}, 301);
          static_cast<void>(database.createDuplicateGroup(invalid));
        },
        "finite and non-negative");
    requireThrows(
        [&] {
          auto invalid = group(uuid(2002, 3), {{first, 0.0}, {second, 0.0}}, 302);
          invalid.canonicalImageUuid = third;
          static_cast<void>(database.createDuplicateGroup(invalid));
        },
        "must not have a canonical image");
    const std::string missingGroupId = uuid(2003, 4);
    requireThrows(
        [&] {
          static_cast<void>(database.createDuplicateGroup(group(
              missingGroupId, {{first, 0.0}, {uuid(9000, 9), 1.0}}, 303)));
        },
        "was not found");
    require(!database.findDuplicateGroup(missingGroupId),
            "failed group creation left a row");
    requireThrows(
        [&] {
          auto invalid = group(uuid(2004, 5), {{first, 0.0}, {second, 0.0}}, 304);
          invalid.members[1].distance =
              std::numeric_limits<double>::quiet_NaN();
          static_cast<void>(database.createDuplicateGroup(invalid));
        },
        "finite and non-negative");

    requireThrows(
        [&] {
          database.reviewDuplicateGroup(groupId, DuplicateGroupStatus::confirmed,
                                        std::nullopt, 310);
        },
        "requires a canonical image");
    requireThrows(
        [&] {
          database.reviewDuplicateGroup(groupId, DuplicateGroupStatus::confirmed,
                                        uuid(9998, 8), 310);
        },
        "was not found");
    database.reviewDuplicateGroup(groupId, DuplicateGroupStatus::confirmed,
                                  second, 311);
    auto reviewed = database.findDuplicateGroup(groupId);
    require(reviewed && reviewed->status == DuplicateGroupStatus::confirmed &&
                reviewed->canonicalImageUuid == second && reviewed->updatedAt == 311,
            "duplicate group confirmation is incorrect");
    database.reviewDuplicateGroup(groupId, DuplicateGroupStatus::ignored,
                                  std::nullopt, 312);
    reviewed = database.findDuplicateGroup(groupId);
    require(reviewed && reviewed->status == DuplicateGroupStatus::ignored &&
                !reviewed->canonicalImageUuid,
            "duplicate group ignore did not clear canonical image");
    const auto ignored =
        database.listDuplicateGroups(DuplicateGroupStatus::ignored, 10);
    require(ignored.size() == 1 && ignored[0].uuid == groupId,
            "duplicate group status list is incorrect");
    requireThrows(
        [&] { static_cast<void>(database.listDuplicateGroups(std::nullopt, 0)); },
        "within [1, 1000]");

    require(!database.isDuplicatePairExcluded(first, second),
            "pair was unexpectedly excluded");
    database.excludeDuplicatePair(second, first, 400);
    database.excludeDuplicatePair(first, second, 401);
    require(database.isDuplicatePairExcluded(first, second) &&
                database.isDuplicatePairExcluded(second, first),
            "duplicate exclusion was not order independent and idempotent");
    requireThrows([&] { database.excludeDuplicatePair(first, first, 402); },
                  "itself");
    requireThrows(
        [&] {
          static_cast<void>(database.createDuplicateGroup(group(
              uuid(3000, 1), {{first, 0.0}, {second, 0.1}}, 410)));
        },
        "user-excluded");
    require(!database.findDuplicateGroup(uuid(3000, 1)),
            "excluded candidate group was persisted");
    const auto allowed = database.createDuplicateGroup(
        group(uuid(3001, 2), {{first, 0.0}, {third, 0.2}}, 411));
    require(allowed.members.size() == 2,
            "non-excluded candidate pair was rejected");
    CatalogImageQuery candidateImages;
    candidateImages.duplicateStatuses = {"candidate"};
    const auto candidatePage = database.queryImages(candidateImages);
    require(candidatePage.items.size() == 2 &&
                candidatePage.items[0].uuid == third &&
                candidatePage.items[1].uuid == first,
            "duplicate status image filter is incorrect");
    requireThrows(
        [&] {
          CatalogImageQuery invalid;
          invalid.duplicateStatuses = {"semantic_similar"};
          static_cast<void>(database.queryImages(invalid));
        },
        "duplicate status filter");

    const std::string fourth = uuid(5000, 4);
    const std::string fifth = uuid(5001, 5);
    const std::string fourthAsset = uuid(5000, 14);
    static_cast<void>(database.addDesktopImageAsset(
        image(fourth, fourthAsset, "fourth.png", 500)));
    static_cast<void>(database.addDesktopImageAsset(
        image(fifth, uuid(5001, 15), "fifth.png", 501)));
    const std::string physicalDeleteGroup = uuid(5100, 1);
    static_cast<void>(database.createDuplicateGroup(group(
        physicalDeleteGroup, {{fourth, 0.0}, {fifth, 0.1}}, 510)));
    database.deleteDesktopImageRecord(fourth, fourthAsset);
    require(!database.findDuplicateGroup(physicalDeleteGroup) &&
                database.listDuplicateGroups(std::nullopt, 100).size() == 2,
            "physical image deletion left an underfilled duplicate group");

    const std::string sixth = uuid(6000, 6);
    const std::string seventh = uuid(6001, 7);
    static_cast<void>(database.addDesktopImageAsset(
        image(sixth, uuid(6000, 16), "sixth.png", 600)));
    static_cast<void>(database.addDesktopImageAsset(
        image(seventh, uuid(6001, 17), "seventh.png", 601)));
    const std::string deletedCollection = uuid(6100, 1);
    static_cast<void>(database.createCollection(deletedCollection, "Deleted", 610));
    database.addImageToCollection(deletedCollection, sixth, 611);
    database.addImageToCollection(deletedCollection, seventh, 612);
    const std::string collectionDeleteGroup = uuid(6200, 1);
    static_cast<void>(database.createDuplicateGroup(group(
        collectionDeleteGroup, {{sixth, 0.0}, {seventh, 0.1}}, 620)));
    const auto deletion = database.deleteCollection(deletedCollection);
    require(deletion.deletedImageCount == 2 &&
                !database.findDuplicateGroup(collectionDeleteGroup) &&
                database.listDuplicateGroups(std::nullopt, 100).size() == 2,
            "collection deletion left an empty duplicate group");
    }

    fs::remove_all(root);
    std::cout << "catalog_duplicates_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::error_code ignored;
    fs::remove_all(root, ignored);
    std::cerr << "catalog_duplicates_test failed: " << error.what() << '\n';
    return 1;
  }
}
