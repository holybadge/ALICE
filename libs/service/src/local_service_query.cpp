#include "local_service_internal.hpp"

#include <json/json.h>
#include <openssl/sha.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <future>
#include <limits>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "tagger/core/portable_path.hpp"
#include "tagger/core/uuid.hpp"
#include "tagger/inference/model_registry.hpp"
#include "tagger/service/desktop_asset.hpp"
#include "tagger/service/desktop_image_import.hpp"
#include "tagger/service/directory_scan_worker.hpp"
#include "tagger/service/duplicate_detection_worker.hpp"
#include "tagger/service/model_install_worker.hpp"
#include "tagger/service/source_pixel_format.hpp"
#include "tagger/service/thumbnail_worker.hpp"

namespace tagger::service {
using namespace detail;
namespace {

std::string filenameMatchName(catalog::FilenameMatch match) {
  switch (match) {
    case catalog::FilenameMatch::exact: return "exact";
    case catalog::FilenameMatch::prefix: return "prefix";
    case catalog::FilenameMatch::substring: return "substring";
  }
  throw std::invalid_argument("filename match is invalid");
}

catalog::FilenameMatch parseFilenameMatch(std::string_view value) {
  if (value == "exact") return catalog::FilenameMatch::exact;
  if (value == "prefix") return catalog::FilenameMatch::prefix;
  if (value == "substring") return catalog::FilenameMatch::substring;
  throw std::invalid_argument("query.filename.match is invalid");
}

std::string orientationName(catalog::ImageOrientation value) {
  switch (value) {
    case catalog::ImageOrientation::landscape: return "landscape";
    case catalog::ImageOrientation::portrait: return "portrait";
    case catalog::ImageOrientation::square: return "square";
  }
  throw std::invalid_argument("image orientation is invalid");
}

catalog::ImageOrientation parseOrientation(std::string_view value) {
  if (value == "landscape") return catalog::ImageOrientation::landscape;
  if (value == "portrait") return catalog::ImageOrientation::portrait;
  if (value == "square") return catalog::ImageOrientation::square;
  throw std::invalid_argument("query.orientation is invalid");
}

std::string sortFieldName(catalog::CatalogSortField value) {
  switch (value) {
    case catalog::CatalogSortField::importedAt: return "importedAt";
    case catalog::CatalogSortField::modifiedAt: return "modifiedAt";
    case catalog::CatalogSortField::filename: return "filename";
    case catalog::CatalogSortField::width: return "width";
    case catalog::CatalogSortField::height: return "height";
    case catalog::CatalogSortField::fileSize: return "fileSize";
    case catalog::CatalogSortField::tagConfidence: return "tagConfidence";
    case catalog::CatalogSortField::hue: return "hue";
    case catalog::CatalogSortField::lightness: return "lightness";
    case catalog::CatalogSortField::random: return "random";
    case catalog::CatalogSortField::colorSimilarity: return "colorSimilarity";
    case catalog::CatalogSortField::colorWeight: return "colorWeight";
  }
  throw std::invalid_argument("catalog sort field is invalid");
}

catalog::CatalogSortField parseSortField(std::string_view value) {
  if (value == "importedAt") return catalog::CatalogSortField::importedAt;
  if (value == "modifiedAt") return catalog::CatalogSortField::modifiedAt;
  if (value == "filename") return catalog::CatalogSortField::filename;
  if (value == "width") return catalog::CatalogSortField::width;
  if (value == "height") return catalog::CatalogSortField::height;
  if (value == "fileSize") return catalog::CatalogSortField::fileSize;
  if (value == "tagConfidence") return catalog::CatalogSortField::tagConfidence;
  if (value == "hue") return catalog::CatalogSortField::hue;
  if (value == "lightness") return catalog::CatalogSortField::lightness;
  if (value == "random") return catalog::CatalogSortField::random;
  if (value == "colorSimilarity") return catalog::CatalogSortField::colorSimilarity;
  if (value == "colorWeight") return catalog::CatalogSortField::colorWeight;
  throw std::invalid_argument("query.sort.field is invalid");
}

std::string directionName(catalog::SortDirection value) {
  switch (value) {
    case catalog::SortDirection::ascending: return "asc";
    case catalog::SortDirection::descending: return "desc";
  }
  throw std::invalid_argument("catalog sort direction is invalid");
}

catalog::SortDirection parseDirection(std::string_view value) {
  if (value == "asc") return catalog::SortDirection::ascending;
  if (value == "desc") return catalog::SortDirection::descending;
  throw std::invalid_argument("query.sort.direction is invalid");
}

Json::Value canonicalQuery(const catalog::CatalogImageQuery& query) {
  Json::Value value(Json::objectValue);
  if (query.collectionUuid) value["collectionId"] = *query.collectionUuid;
  if (query.filename) {
    Json::Value filename(Json::objectValue);
    filename["match"] = filenameMatchName(query.filename->match);
    filename["value"] = query.filename->normalizedValue;
    filename["extensions"] = sortedStrings(query.filename->extensions);
    value["filename"] = std::move(filename);
  }
  if (query.textQuery) {
    value["textQuery"] = *query.textQuery;
  }
  Json::Value tags(Json::objectValue);
  tags["all"] = sortedStrings(query.tags.all);
  tags["any"] = sortedStrings(query.tags.any);
  tags["none"] = sortedStrings(query.tags.none);
  tags["sources"] = sortedStrings(query.tags.sources);
  if (query.tags.minimumConfidence) {
    tags["minimumConfidence"] = *query.tags.minimumConfidence;
  }
  value["tags"] = std::move(tags);
  if (query.minimumWidth) value["minimumWidth"] = *query.minimumWidth;
  if (query.maximumWidth) value["maximumWidth"] = *query.maximumWidth;
  if (query.minimumHeight) value["minimumHeight"] = *query.minimumHeight;
  if (query.maximumHeight) value["maximumHeight"] = *query.maximumHeight;
  if (query.orientation) value["orientation"] = orientationName(*query.orientation);
  value["colorBuckets"] = sortedIntegers(query.colorBuckets);
  Json::Value colors(Json::objectValue);
  const auto colorTerms = [](const std::vector<catalog::DominantColorTerm>& terms) {
    // Order within a group does not change the query or its cursor identity.
    std::vector<std::string> canonical;
    for (const auto& term : terms) {
      Json::Value item(Json::objectValue);
      if (term.bucket) item["bucket"] = *term.bucket;
      if (term.rgb) {
        item["rgb"] = *term.rgb;
        item["tolerance"] = term.tolerance;
      }
      canonical.push_back(writeJson(item));
    }
    return sortedStrings(std::move(canonical));
  };
  colors["all"] = colorTerms(query.colors.all);
  colors["any"] = colorTerms(query.colors.any);
  colors["none"] = colorTerms(query.colors.none);
  value["colors"] = std::move(colors);
  if (query.colorSimilarity) {
    Json::Value color(Json::objectValue);
    color["rgb"] = query.colorSimilarity->rgb;
    color["tolerance"] = query.colorSimilarity->tolerance;
    value["colorSimilarity"] = std::move(color);
  }
  if (query.minimumHue) value["minimumHue"] = *query.minimumHue;
  if (query.maximumHue) value["maximumHue"] = *query.maximumHue;
  if (query.minimumLightness) value["minimumLightness"] = *query.minimumLightness;
  if (query.maximumLightness) value["maximumLightness"] = *query.maximumLightness;
  if (query.minimumSaturation) value["minimumSaturation"] = *query.minimumSaturation;
  if (query.maximumSaturation) value["maximumSaturation"] = *query.maximumSaturation;
  if (query.minimumTransparentRatio) value["minimumTransparentRatio"] = *query.minimumTransparentRatio;
  if (query.modifiedAfter) value["modifiedAfter"] = Json::Int64(*query.modifiedAfter);
  if (query.modifiedBefore) value["modifiedBefore"] = Json::Int64(*query.modifiedBefore);
  if (query.hasAlpha) value["hasAlpha"] = *query.hasAlpha;
  if (query.animated) value["animated"] = *query.animated;
  if (query.favorite) value["favorite"] = *query.favorite;
  if (query.minimumRating) value["minimumRating"] = *query.minimumRating;
  if (query.maximumRating) value["maximumRating"] = *query.maximumRating;
  if (query.hasNote) value["hasNote"] = *query.hasNote;
  if (query.hasGenerationMetadata) {
    value["hasGenerationMetadata"] = *query.hasGenerationMetadata;
  }
  if (query.generator) value["generator"] = *query.generator;
  value["availability"] = sortedStrings(query.availability);
  value["duplicateStatuses"] = sortedStrings(query.duplicateStatuses);
  value["sortField"] = sortFieldName(query.sortField);
  if (query.sortTagUuid) value["sortTagId"] = *query.sortTagUuid;
  value["sortDirection"] = directionName(query.sortDirection);
  value["limit"] = Json::UInt64(query.limit);
  return value;
}

std::string sha256(std::string_view value) {
  std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
  SHA256(reinterpret_cast<const unsigned char*>(value.data()), value.size(),
         digest.data());
  constexpr char digits[] = "0123456789abcdef";
  std::string result = "sha256:";
  result.reserve(7 + digest.size() * 2);
  for (const auto byte : digest) {
    result.push_back(digits[byte >> 4]);
    result.push_back(digits[byte & 0x0f]);
  }
  return result;
}

std::string base64UrlEncode(std::string_view input) {
  constexpr std::string_view alphabet =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  std::string result;
  result.reserve((input.size() * 4 + 2) / 3);
  std::uint32_t buffer = 0;
  int bits = 0;
  for (const unsigned char byte : input) {
    buffer = (buffer << 8) | byte;
    bits += 8;
    while (bits >= 6) {
      bits -= 6;
      result.push_back(alphabet[(buffer >> bits) & 0x3f]);
    }
  }
  if (bits > 0) result.push_back(alphabet[(buffer << (6 - bits)) & 0x3f]);
  return result;
}

std::string base64UrlDecode(std::string_view input) {
  if (input.empty() || input.find('=') != std::string_view::npos) {
    throw std::invalid_argument("cursor must be unpadded base64url");
  }
  std::string result;
  result.reserve(input.size() * 3 / 4);
  std::uint32_t buffer = 0;
  int bits = 0;
  for (const char character : input) {
    int value = -1;
    if (character >= 'A' && character <= 'Z') value = character - 'A';
    if (character >= 'a' && character <= 'z') value = character - 'a' + 26;
    if (character >= '0' && character <= '9') value = character - '0' + 52;
    if (character == '-') value = 62;
    if (character == '_') value = 63;
    if (value < 0) throw std::invalid_argument("cursor contains invalid base64url");
    buffer = (buffer << 6) | static_cast<std::uint32_t>(value);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      result.push_back(static_cast<char>((buffer >> bits) & 0xff));
    }
  }
  if (bits >= 6 || (bits > 0 && (buffer & ((1U << bits) - 1U)) != 0)) {
    throw std::invalid_argument("cursor has invalid base64url padding bits");
  }
  return result;
}

}  // namespace

namespace detail {

catalog::CatalogImageQuery parseCatalogImageQueryObject(
    const Json::Value& value, bool requireSortAndLimit) {
  if (requireSortAndLimit) {
    requireObjectMembers(
        value,
        {"collectionId", "filename", "textQuery", "tags", "minimumWidth",
         "maximumWidth", "minimumHeight", "maximumHeight", "orientation",
         "colorBuckets", "colorSimilarity", "colors", "minimumHue",
         "maximumHue", "minimumLightness", "maximumLightness",
         "minimumSaturation", "maximumSaturation", "minimumTransparentRatio",
         "modifiedAfter", "modifiedBefore", "hasAlpha", "animated", "favorite",
         "minimumRating", "maximumRating", "hasNote", "hasGenerationMetadata",
         "generator", "availability", "duplicateStatuses", "sort", "limit"},
        {"sort", "limit"}, "query");
  } else {
    requireObjectMembers(
        value,
        {"collectionId", "filename", "textQuery", "tags", "minimumWidth",
         "maximumWidth", "minimumHeight", "maximumHeight", "orientation",
         "colorBuckets", "colorSimilarity", "colors", "minimumHue",
         "maximumHue", "minimumLightness", "maximumLightness",
         "minimumSaturation", "maximumSaturation", "minimumTransparentRatio",
         "modifiedAfter", "modifiedBefore", "hasAlpha", "animated", "favorite",
         "minimumRating", "maximumRating", "hasNote", "hasGenerationMetadata",
         "generator", "availability", "duplicateStatuses"},
        {}, "filter");
  }
  catalog::CatalogImageQuery result;
  if (value.isMember("collectionId")) {
    result.collectionUuid = requiredString(value, "collectionId", "query");
  }
  if (value.isMember("filename")) {
    const auto& filename = value["filename"];
    requireObjectMembers(filename, {"match", "value", "extensions"},
                         {"match", "value", "extensions"}, "query.filename");
    result.filename = catalog::FilenameFilter{
        parseFilenameMatch(requiredString(filename, "match", "query.filename")),
        requiredString(filename, "value", "query.filename"),
        stringArray(filename, "extensions", "query.filename")};
  }
  if (value.isMember("textQuery")) {
    result.textQuery = requiredString(value, "textQuery", "query");
  }
  if (value.isMember("tags")) {
    const auto& tags = value["tags"];
    requireObjectMembers(tags, {"all", "any", "none", "minimumConfidence", "sources"},
                         {"all", "any", "none", "sources"}, "query.tags");
    result.tags.all = stringArray(tags, "all", "query.tags");
    result.tags.any = stringArray(tags, "any", "query.tags");
    result.tags.none = stringArray(tags, "none", "query.tags");
    result.tags.sources = stringArray(tags, "sources", "query.tags");
    if (tags.isMember("minimumConfidence")) {
      if (!tags["minimumConfidence"].isNumeric()) {
        throw std::invalid_argument("query.tags.minimumConfidence must be numeric");
      }
      result.tags.minimumConfidence = tags["minimumConfidence"].asDouble();
    }
  }
  const auto optionalUInt = [&](const char* field, std::optional<std::uint32_t>& target) {
    if (!value.isMember(field)) return;
    if (!value[field].isUInt()) {
      throw std::invalid_argument(std::string("query.") + field + " must be unsigned");
    }
    target = value[field].asUInt();
  };
  optionalUInt("minimumWidth", result.minimumWidth);
  optionalUInt("maximumWidth", result.maximumWidth);
  optionalUInt("minimumHeight", result.minimumHeight);
  optionalUInt("maximumHeight", result.maximumHeight);
  if (value.isMember("orientation")) {
    result.orientation = parseOrientation(requiredString(value, "orientation", "query"));
  }
  if (value.isMember("colorBuckets")) {
    if (!value["colorBuckets"].isArray()) {
      throw std::invalid_argument("query.colorBuckets must be an array");
    }
    for (const auto& bucket : value["colorBuckets"]) {
      if (!bucket.isInt()) throw std::invalid_argument("color bucket must be integer");
      result.colorBuckets.push_back(bucket.asInt());
    }
  }
  if (value.isMember("colorSimilarity")) {
    const auto& color = value["colorSimilarity"];
    requireObjectMembers(color, {"rgb", "tolerance"}, {"rgb", "tolerance"},
                         "query.colorSimilarity");
    if ((color["rgb"].type() != Json::intValue &&
         color["rgb"].type() != Json::uintValue) ||
        !color["rgb"].isUInt() || color["rgb"].asUInt() > 0xffffffU) {
      throw std::invalid_argument(
          "query.colorSimilarity.rgb must be an integer within [0, 16777215]");
    }
    if (!color["tolerance"].isNumeric() ||
        !std::isfinite(color["tolerance"].asDouble()) ||
        color["tolerance"].asDouble() < 0.0 ||
        color["tolerance"].asDouble() > 1.0) {
      throw std::invalid_argument(
          "query.colorSimilarity.tolerance must be finite and within [0, 1]");
    }
    result.colorSimilarity = catalog::ColorSimilarityFilter{
        color["rgb"].asUInt(), color["tolerance"].asDouble()};
  }
  if (value.isMember("colors")) {
    const auto& colors = value["colors"];
    requireObjectMembers(colors, {"all", "any", "none"}, {}, "query.colors");
    std::size_t count = 0;
    const auto readTerms = [&](const char* group, std::vector<catalog::DominantColorTerm>& terms) {
      if (!colors.isMember(group)) return;
      const auto& entries = colors[group];
      if (!entries.isArray() || entries.size() > 24 || (count += entries.size()) > 24) {
        throw std::invalid_argument("query.colors requires arrays and at most 24 terms");
      }
      for (const auto& entry : entries) {
        catalog::DominantColorTerm term;
        if (entry.isObject() && entry.isMember("bucket")) {
          requireObjectMembers(entry, {"bucket"}, {"bucket"}, "color term");
          if (!entry["bucket"].isInt() || entry["bucket"].asInt() < 0 ||
              entry["bucket"].asInt() > 12) throw std::invalid_argument("invalid color bucket");
          term.bucket = entry["bucket"].asInt();
        } else {
          requireObjectMembers(entry, {"rgb", "tolerance"}, {"rgb", "tolerance"}, "color term");
          if ((entry["rgb"].type() != Json::intValue && entry["rgb"].type() != Json::uintValue) ||
              !entry["rgb"].isUInt() || entry["rgb"].asUInt() > 0xffffffU ||
              !entry["tolerance"].isNumeric() || !std::isfinite(entry["tolerance"].asDouble()) ||
              entry["tolerance"].asDouble() < 0 || entry["tolerance"].asDouble() > 1) {
            throw std::invalid_argument("invalid RGB or tolerance in color term");
          }
          term.rgb = entry["rgb"].asUInt();
          term.tolerance = entry["tolerance"].asDouble();
        }
        terms.push_back(term);
      }
    };
    readTerms("all", result.colors.all);
    readTerms("any", result.colors.any);
    readTerms("none", result.colors.none);
  }
  const auto optionalDouble = [&](const char* field, std::optional<double>& target) {
    if (!value.isMember(field)) return;
    if (!value[field].isNumeric()) {
      throw std::invalid_argument(std::string("query.") + field + " must be numeric");
    }
    target = value[field].asDouble();
  };
  optionalDouble("minimumLightness", result.minimumLightness);
  optionalDouble("maximumLightness", result.maximumLightness);
  optionalDouble("minimumHue", result.minimumHue);
  optionalDouble("maximumHue", result.maximumHue);
  optionalDouble("minimumSaturation", result.minimumSaturation);
  optionalDouble("maximumSaturation", result.maximumSaturation);
  optionalDouble("minimumTransparentRatio", result.minimumTransparentRatio);
  const auto optionalInt64 = [&](const char* field, std::optional<std::int64_t>& target) {
    if (!value.isMember(field)) return;
    if (!value[field].isInt64()) {
      throw std::invalid_argument(std::string("query.") + field + " must be integer");
    }
    target = value[field].asInt64();
  };
  optionalInt64("modifiedAfter", result.modifiedAfter);
  optionalInt64("modifiedBefore", result.modifiedBefore);
  const auto optionalBool = [&](const char* field, std::optional<bool>& target) {
    if (!value.isMember(field)) return;
    if (!value[field].isBool()) {
      throw std::invalid_argument(std::string("query.") + field + " must be boolean");
    }
    target = value[field].asBool();
  };
  optionalBool("hasAlpha", result.hasAlpha);
  optionalBool("animated", result.animated);
  optionalBool("favorite", result.favorite);
  optionalUInt("minimumRating", result.minimumRating);
  optionalUInt("maximumRating", result.maximumRating);
  optionalBool("hasNote", result.hasNote);
  optionalBool("hasGenerationMetadata", result.hasGenerationMetadata);
  if (value.isMember("generator") && !value["generator"].isNull()) {
    result.generator = requiredString(value, "generator", "query");
  }
  if (value.isMember("availability")) {
    result.availability = stringArray(value, "availability", "query");
  }
  if (value.isMember("duplicateStatuses")) {
    result.duplicateStatuses =
        stringArray(value, "duplicateStatuses", "query");
  }
  if (requireSortAndLimit) {
    const auto& sort = value["sort"];
    requireObjectMembers(sort, {"field", "direction", "tagId"},
                         {"field", "direction"}, "query.sort");
    result.sortField = parseSortField(requiredString(sort, "field", "query.sort"));
    result.sortDirection = parseDirection(requiredString(sort, "direction", "query.sort"));
    if (sort.isMember("tagId")) {
      result.sortTagUuid = requiredString(sort, "tagId", "query.sort");
    }
    if (!value["limit"].isUInt64() ||
        value["limit"].asUInt64() > std::numeric_limits<std::size_t>::max()) {
      throw std::invalid_argument("query.limit must be an unsigned integer");
    }
    result.limit = static_cast<std::size_t>(value["limit"].asUInt64());
  }
  return result;
}

}  // namespace detail

namespace {

catalog::CatalogImageQuery parseQuery(const Json::Value& value) {
  return detail::parseCatalogImageQueryObject(value, true);
}

}  // namespace

std::string imageQueryHash(const catalog::CatalogImageQuery& query) {
  return sha256(writeJson(canonicalQuery(query)));
}

std::string encodeImageQueryCursor(const catalog::CatalogImageQuery& query,
                                   const catalog::CatalogQueryCursor& cursor) {
  Json::Value value(Json::objectValue);
  value["v"] = 1;
  value["queryHash"] = imageQueryHash(query);
  value["snapshotImportedAt"] = Json::Int64(cursor.snapshotImportedAt);
  value["snapshotImageId"] = Json::Int64(cursor.snapshotImageId);
  value["imageId"] = Json::Int64(cursor.imageId);
  if (cursor.integerSortValue) value["integerSortValue"] = Json::Int64(*cursor.integerSortValue);
  if (cursor.realSortValue) value["realSortValue"] = *cursor.realSortValue;
  if (cursor.textSortValue) value["textSortValue"] = *cursor.textSortValue;
  return base64UrlEncode(writeJson(value));
}

catalog::CatalogQueryCursor decodeImageQueryCursor(
    const catalog::CatalogImageQuery& query, std::string_view encoded) {
  const Json::Value value = parseJson(base64UrlDecode(encoded), "cursor");
  requireObjectMembers(value,
                       {"v", "queryHash", "snapshotImportedAt", "snapshotImageId",
                        "imageId", "integerSortValue", "realSortValue", "textSortValue"},
                       {"v", "queryHash", "snapshotImportedAt", "snapshotImageId", "imageId"},
                       "cursor");
  if (!value["v"].isInt() || value["v"].asInt() != 1) {
    throw std::invalid_argument("cursor version is unsupported");
  }
  if (!value["queryHash"].isString() ||
      value["queryHash"].asString() != imageQueryHash(query)) {
    throw std::invalid_argument("cursor does not match normalized query");
  }
  catalog::CatalogQueryCursor cursor;
  cursor.snapshotImportedAt = requiredInteger(value, "snapshotImportedAt", "cursor");
  cursor.snapshotImageId = requiredInteger(value, "snapshotImageId", "cursor");
  cursor.imageId = requiredInteger(value, "imageId", "cursor");
  int sortValues = 0;
  if (value.isMember("integerSortValue")) {
    cursor.integerSortValue = requiredInteger(value, "integerSortValue", "cursor");
    ++sortValues;
  }
  if (value.isMember("realSortValue")) {
    if (!value["realSortValue"].isNumeric() ||
        !std::isfinite(value["realSortValue"].asDouble())) {
      throw std::invalid_argument("cursor.realSortValue must be finite");
    }
    cursor.realSortValue = value["realSortValue"].asDouble();
    ++sortValues;
  }
  if (value.isMember("textSortValue")) {
    cursor.textSortValue = requiredString(value, "textSortValue", "cursor");
    ++sortValues;
  }
  if (sortValues != 1 || cursor.snapshotImageId <= 0 || cursor.imageId <= 0) {
    throw std::invalid_argument("cursor has invalid sort value or image identity");
  }
  return cursor;
}

ImageQueryRequest parseImageQueryRequestJson(std::string_view json) {
  const Json::Value root = parseJson(json, "image query request");
  requireObjectMembers(root, {"schemaVersion", "query", "cursor"},
                       {"schemaVersion", "query"}, "image query request");
  requireSchemaVersion(root, "image query request");
  ImageQueryRequest result;
  result.query = parseQuery(root["query"]);
  if (root.isMember("cursor") && !root["cursor"].isNull()) {
    if (!root["cursor"].isString() || root["cursor"].asString().empty()) {
      throw std::invalid_argument("image query request.cursor must be string or null");
    }
    result.cursor = decodeImageQueryCursor(result.query, root["cursor"].asString());
  }
  return result;
}

std::string serializeImageQueryResponseJson(
    const catalog::CatalogImageQuery& query,
    const catalog::CatalogImagePage& page) {
  Json::Value root(Json::objectValue);
  root["schemaVersion"] = kLocalApiSchemaVersion;
  Json::Value items(Json::arrayValue);
  for (const auto& item : page.items) {
    items.append(imageSummaryJson(item));
  }
  root["items"] = std::move(items);
  if (page.totalCount) {
    root["totalCount"] = Json::UInt64(*page.totalCount);
  }
  root["nextCursor"] = page.nextCursor
                           ? Json::Value(encodeImageQueryCursor(query, *page.nextCursor))
                           : Json::Value();
  Json::Value snapshot(Json::objectValue);
  snapshot["importedAt"] = Json::Int64(page.snapshotImportedAt);
  snapshot["imageId"] = Json::Int64(page.snapshotImageId);
  root["snapshot"] = std::move(snapshot);
  return writeJson(root);
}

}  // namespace tagger::service
