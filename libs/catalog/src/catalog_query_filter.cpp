#include "catalog_database_internal.hpp"

#include <sqlite3.h>

#include <cmath>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace tagger::catalog {
namespace detail {

namespace {

std::size_t utf8CodepointCount(std::string_view value) noexcept {
  std::size_t count = 0;
  for (unsigned char byte : value) {
    if ((byte & 0xc0U) != 0x80U) {
      ++count;
    }
  }
  return count;
}

std::string quoteFts5Phrase(std::string_view value) {
  std::string out;
  out.reserve(value.size() + 4);
  out.push_back('"');
  for (char ch : value) {
    if (ch == '"') {
      out.push_back('"');
    }
    out.push_back(ch);
  }
  out.push_back('"');
  return out;
}

std::string asciiLower(std::string_view value) {
  std::string out(value);
  for (char& ch : out) {
    if (ch >= 'A' && ch <= 'Z') {
      ch = static_cast<char>(ch - 'A' + 'a');
    }
  }
  return out;
}

}  // namespace

CatalogImageFilterSql buildCatalogImageFilterSql(
    sqlite3* database, const CatalogImageQuery& query) {
  if ((query.minimumWidth && *query.minimumWidth == 0) ||
      (query.maximumWidth && *query.maximumWidth == 0) ||
      (query.minimumHeight && *query.minimumHeight == 0) ||
      (query.maximumHeight && *query.maximumHeight == 0)) {
    throw std::invalid_argument("catalog query dimensions must be positive");
  }
  if (query.minimumWidth && query.maximumWidth &&
      *query.minimumWidth > *query.maximumWidth) {
    throw std::invalid_argument("minimum width exceeds maximum width");
  }
  if (query.minimumHeight && query.maximumHeight &&
      *query.minimumHeight > *query.maximumHeight) {
    throw std::invalid_argument("minimum height exceeds maximum height");
  }
  if ((query.tags.minimumConfidence &&
       (!std::isfinite(*query.tags.minimumConfidence) ||
        *query.tags.minimumConfidence < 0.0 ||
        *query.tags.minimumConfidence > 1.0)) ||
      (query.minimumLightness &&
       (!std::isfinite(*query.minimumLightness) ||
        *query.minimumLightness < 0.0 || *query.minimumLightness > 1.0)) ||
      (query.maximumLightness &&
       (!std::isfinite(*query.maximumLightness) ||
        *query.maximumLightness < 0.0 || *query.maximumLightness > 1.0))) {
    throw std::invalid_argument("catalog query numeric filter is invalid");
  }
  if (query.minimumLightness && query.maximumLightness &&
      *query.minimumLightness > *query.maximumLightness) {
    throw std::invalid_argument("minimum lightness exceeds maximum lightness");
  }
  if (query.colorSimilarity &&
      (query.colorSimilarity->rgb > 0xffffffU ||
       !std::isfinite(query.colorSimilarity->tolerance) ||
       query.colorSimilarity->tolerance < 0.0 ||
       query.colorSimilarity->tolerance > 1.0)) {
    throw std::invalid_argument(
        "color similarity requires RGB within [0, 16777215] "
        "and finite tolerance within [0, 1]");
  }

  std::optional<std::int64_t> collectionId;
  if (query.collectionUuid) {
    requireUuid(*query.collectionUuid, "query collection UUID");
    collectionId = requireId(database, "collections", *query.collectionUuid);
  }
  if (query.filename) {
    if (query.filename->normalizedValue.empty()) {
      throw std::invalid_argument("filename filter value must not be empty");
    }
    switch (query.filename->match) {
      case FilenameMatch::exact:
      case FilenameMatch::prefix:
      case FilenameMatch::substring:
        break;
      default:
        throw std::invalid_argument("filename match mode is invalid");
    }
    for (const std::string& extension : query.filename->extensions) {
      if (extension.empty()) {
        throw std::invalid_argument("filename extension must not be empty");
      }
    }
  }

  const auto requireUniqueStrings = [](const std::vector<std::string>& values,
                                       const char* role) {
    std::unordered_set<std::string> unique;
    unique.reserve(values.size());
    for (const std::string& value : values) {
      if (value.empty() || !unique.insert(value).second) {
        throw std::invalid_argument(std::string(role) +
                                    " must be non-empty and unique");
      }
    }
  };
  requireUniqueStrings(query.tags.all, "all tag UUIDs");
  requireUniqueStrings(query.tags.any, "any tag UUIDs");
  requireUniqueStrings(query.tags.none, "none tag UUIDs");
  requireUniqueStrings(query.tags.sources, "tag sources");
  requireUniqueStrings(query.availability, "availability values");
  requireUniqueStrings(query.duplicateStatuses, "duplicate statuses");
  for (const std::string& status : query.duplicateStatuses) {
    if (status != "candidate" && status != "confirmed" && status != "ignored") {
      throw std::invalid_argument("duplicate status filter is invalid");
    }
  }
  if (query.filename) {
    requireUniqueStrings(query.filename->extensions, "filename extensions");
  }
  for (const std::string& source : query.tags.sources) {
    if (source != "model" && source != "manual" && source != "imported") {
      throw std::invalid_argument("tag source is invalid");
    }
  }
  for (const std::string& availability : query.availability) {
    if (availability != "available" && availability != "missing" &&
        availability != "permission_denied" && availability != "corrupt") {
      throw std::invalid_argument("image availability value is invalid");
    }
  }

  const auto tagIds = [&](const std::vector<std::string>& uuids) {
    std::vector<std::int64_t> result;
    result.reserve(uuids.size());
    for (const std::string& uuid : uuids) {
      requireUuid(uuid, "query tag UUID");
      result.push_back(requireId(database, "tags", uuid));
    }
    return result;
  };
  const std::vector<std::int64_t> allTagIds = tagIds(query.tags.all);
  const std::vector<std::int64_t> anyTagIds = tagIds(query.tags.any);
  const std::vector<std::int64_t> noneTagIds = tagIds(query.tags.none);

  const std::size_t colorTermCount = query.colors.all.size() +
      query.colors.any.size() + query.colors.none.size();
  if (colorTermCount > 24) {
    throw std::invalid_argument("color query accepts at most 24 terms");
  }
  CatalogImageFilterSql result;
  const auto appendTerms = [&](const std::vector<DominantColorTerm>& terms, int kind) {
    for (const auto& term : terms) {
      if (term.bucket.has_value() == term.rgb.has_value() ||
          (term.bucket && (*term.bucket < 0 || *term.bucket > 12)) ||
          (term.rgb && *term.rgb > 0xffffffU) ||
          !std::isfinite(term.tolerance) || term.tolerance < 0 || term.tolerance > 1) {
        throw std::invalid_argument("invalid dominant color term");
      }
      result.ctePrefix += result.ctePrefix.empty() ?
          "WITH color_terms(kind,bucket,l,a,b,tolerance2) AS (VALUES " : ",";
      result.ctePrefix += "(?,?,?,?,?,?)";
      const auto lab = rgbToOklabQuery(term.rgb.value_or(0));
      result.cteValues.emplace_back(kind);
      result.cteValues.emplace_back(term.bucket.value_or(-1));
      result.cteValues.emplace_back(lab.l);
      result.cteValues.emplace_back(lab.a);
      result.cteValues.emplace_back(lab.b);
      result.cteValues.emplace_back(term.tolerance * term.tolerance);
    }
  };
  appendTerms(query.colors.all, 0);
  appendTerms(query.colors.any, 1);
  appendTerms(query.colors.none, 2);
  if (!result.ctePrefix.empty()) result.ctePrefix += ") ";

  const std::string colorDistance =
      "((cs.oklab_l-ct.l)*(cs.oklab_l-ct.l)+"
      "(cs.oklab_a-ct.a)*(cs.oklab_a-ct.a)+"
      "(cs.oklab_b-ct.b)*(cs.oklab_b-ct.b))";
  const std::string colorMatch = "((ct.bucket>=0 AND cs.color_bucket=ct.bucket) OR "
      "(ct.bucket=-1 AND " + colorDistance + "<=ct.tolerance2))";

  std::string& sql = result.whereClauses;
  std::vector<QueryValue>& values = result.whereValues;
  if (colorTermCount != 0) {
    sql += " AND NOT EXISTS (SELECT 1 FROM color_terms ct WHERE ct.kind=0 "
        "AND NOT EXISTS (SELECT 1 FROM image_color_swatches cs "
        "WHERE cs.image_id=i.id AND " + colorMatch + "))";
    sql += " AND (NOT EXISTS (SELECT 1 FROM color_terms WHERE kind=1) OR "
        "EXISTS (SELECT 1 FROM color_terms ct JOIN image_color_swatches cs "
        "ON cs.image_id=i.id WHERE ct.kind=1 AND " + colorMatch + "))";
    sql += " AND NOT EXISTS (SELECT 1 FROM color_terms ct JOIN image_color_swatches cs "
        "ON cs.image_id=i.id WHERE ct.kind=2 AND " + colorMatch + ")";
  }
  if (collectionId) {
    sql += " AND EXISTS (SELECT 1 FROM collection_images ci "
           "WHERE ci.image_id=i.id AND ci.collection_id=?)";
    values.emplace_back(*collectionId);
  }
  if (query.filename) {
    if (query.filename->match == FilenameMatch::substring &&
        utf8CodepointCount(query.filename->normalizedValue) >= 3) {
      sql += " AND i.id IN (SELECT rowid FROM image_search_fts WHERE display_name MATCH ?)";
      values.emplace_back(quoteFts5Phrase(query.filename->normalizedValue));
    }
    sql += " AND EXISTS (SELECT 1 FROM image_assets fa WHERE fa.image_id=i.id AND ";
    if (query.filename->match == FilenameMatch::exact) {
      sql += "fa.normalized_name=?";
    } else if (query.filename->match == FilenameMatch::prefix) {
      sql += "substr(fa.normalized_name,1,length(?))=?";
      values.emplace_back(query.filename->normalizedValue);
    } else {
      sql += "instr(fa.normalized_name,?)>0";
    }
    values.emplace_back(query.filename->normalizedValue);
    if (!query.filename->extensions.empty()) {
      sql += " AND fa.extension IN (" +
             placeholders(query.filename->extensions.size()) + ")";
      for (const std::string& extension : query.filename->extensions) {
        values.emplace_back(extension);
      }
    }
    sql += ')';
  }
  if (query.textQuery) {
    if (query.textQuery->empty()) {
      throw std::invalid_argument("text query filter value must not be empty");
    }
    const std::string lowered = asciiLower(*query.textQuery);
    if (utf8CodepointCount(*query.textQuery) >= 3) {
      sql += " AND i.id IN (SELECT rowid FROM image_search_fts WHERE image_search_fts MATCH ?)";
      values.emplace_back(quoteFts5Phrase(*query.textQuery));
    }
    sql += " AND (EXISTS (SELECT 1 FROM image_assets fa WHERE fa.image_id=i.id AND "
           "instr(fa.normalized_name,?)>0) OR "
           "EXISTS (SELECT 1 FROM image_user_attributes iua WHERE iua.image_id=i.id AND "
           "instr(lower(iua.note),?)>0) OR "
           "EXISTS (SELECT 1 FROM image_generation_metadata gm WHERE gm.image_id=i.id AND ("
           "instr(lower(gm.positive_prompt),?)>0 OR "
           "instr(lower(gm.negative_prompt),?)>0 OR "
           "instr(lower(gm.model_name),?)>0 OR "
           "instr(lower(gm.sampler),?)>0 OR "
           "instr(lower(gm.seed),?)>0)))";
    values.emplace_back(lowered);
    values.emplace_back(lowered);
    values.emplace_back(lowered);
    values.emplace_back(lowered);
    values.emplace_back(lowered);
    values.emplace_back(lowered);
    values.emplace_back(lowered);
  }
  const auto appendTagConditions = [&](const std::vector<std::int64_t>& ids,
                                       std::string_view mode) {
    if (ids.empty()) return;
    if (mode == "all") {
      for (const std::int64_t tagId : ids) {
        sql += " AND EXISTS (SELECT 1 FROM effective_image_tags eit WHERE "
               "eit.image_id=i.id AND eit.tag_id=?";
        values.emplace_back(tagId);
        if (!query.tags.sources.empty()) {
          sql += " AND eit.source IN (" +
                 placeholders(query.tags.sources.size()) + ")";
          for (const std::string& source : query.tags.sources) {
            values.emplace_back(source);
          }
        }
        if (query.tags.minimumConfidence) {
          sql += " AND (eit.source='manual' OR eit.confidence>=?)";
          values.emplace_back(*query.tags.minimumConfidence);
        }
        sql += ')';
      }
      return;
    }
    sql += mode == "none"
               ? " AND NOT EXISTS (SELECT 1 FROM effective_image_tags eit WHERE "
               : " AND EXISTS (SELECT 1 FROM effective_image_tags eit WHERE ";
    sql += "eit.image_id=i.id AND eit.tag_id IN (" + placeholders(ids.size()) + ')';
    for (const std::int64_t tagId : ids) values.emplace_back(tagId);
    if (!query.tags.sources.empty()) {
      sql += " AND eit.source IN (" + placeholders(query.tags.sources.size()) + ')';
      for (const std::string& source : query.tags.sources) {
        values.emplace_back(source);
      }
    }
    if (query.tags.minimumConfidence) {
      sql += " AND (eit.source='manual' OR eit.confidence>=?)";
      values.emplace_back(*query.tags.minimumConfidence);
    }
    sql += ')';
  };
  appendTagConditions(allTagIds, "all");
  appendTagConditions(anyTagIds, "any");
  appendTagConditions(noneTagIds, "none");

  const auto appendIntegerFilter = [&](std::string_view expression,
                                       std::string_view operation,
                                       std::int64_t value) {
    sql += " AND " + std::string(expression) + std::string(operation) + '?';
    values.emplace_back(value);
  };
  if (query.minimumWidth) appendIntegerFilter("i.width", ">=", *query.minimumWidth);
  if (query.maximumWidth) appendIntegerFilter("i.width", "<=", *query.maximumWidth);
  if (query.minimumHeight) appendIntegerFilter("i.height", ">=", *query.minimumHeight);
  if (query.maximumHeight) appendIntegerFilter("i.height", "<=", *query.maximumHeight);
  if (query.modifiedAfter) appendIntegerFilter("i.modified_at", ">", *query.modifiedAfter);
  if (query.modifiedBefore) appendIntegerFilter("i.modified_at", "<", *query.modifiedBefore);
  if (query.hasAlpha) appendIntegerFilter("i.has_alpha", "=", *query.hasAlpha ? 1 : 0);
  if (query.animated) {
    sql += *query.animated ? " AND i.frame_count>1" : " AND i.frame_count=1";
  }
  if (query.favorite) {
    sql += *query.favorite
               ? " AND EXISTS (SELECT 1 FROM image_user_attributes iua WHERE "
                 "iua.image_id=i.id AND iua.favorite=1)"
               : " AND NOT EXISTS (SELECT 1 FROM image_user_attributes iua WHERE "
                 "iua.image_id=i.id AND iua.favorite=1)";
  }
  if (query.minimumRating && (*query.minimumRating < 1 || *query.minimumRating > 5)) {
    throw std::invalid_argument("minimum rating must be within [1, 5]");
  }
  if (query.maximumRating && (*query.maximumRating < 1 || *query.maximumRating > 5)) {
    throw std::invalid_argument("maximum rating must be within [1, 5]");
  }
  if (query.minimumRating && query.maximumRating &&
      *query.minimumRating > *query.maximumRating) {
    throw std::invalid_argument("minimum rating exceeds maximum rating");
  }
  if (query.minimumRating) {
    sql += " AND EXISTS (SELECT 1 FROM image_user_attributes iua WHERE "
           "iua.image_id=i.id AND iua.rating>=?)";
    values.emplace_back(static_cast<std::int64_t>(*query.minimumRating));
  }
  if (query.maximumRating) {
    sql += " AND EXISTS (SELECT 1 FROM image_user_attributes iua WHERE "
           "iua.image_id=i.id AND iua.rating IS NOT NULL AND iua.rating<=?)";
    values.emplace_back(static_cast<std::int64_t>(*query.maximumRating));
  }
  if (query.hasNote) {
    sql += *query.hasNote
               ? " AND EXISTS (SELECT 1 FROM image_user_attributes iua WHERE "
                 "iua.image_id=i.id AND iua.note<>'')"
               : " AND NOT EXISTS (SELECT 1 FROM image_user_attributes iua WHERE "
                 "iua.image_id=i.id AND iua.note<>'')";
  }
  if (query.orientation) {
    switch (*query.orientation) {
      case ImageOrientation::landscape:
        sql += " AND i.width>i.height";
        break;
      case ImageOrientation::portrait:
        sql += " AND i.height>i.width";
        break;
      case ImageOrientation::square:
        sql += " AND i.width=i.height";
        break;
      default:
        throw std::invalid_argument("image orientation filter is invalid");
    }
  }
  if (!query.colorBuckets.empty()) {
    std::unordered_set<int> uniqueBuckets;
    for (const int bucket : query.colorBuckets) {
      if (!uniqueBuckets.insert(bucket).second) {
        throw std::invalid_argument("color buckets must be unique");
      }
      if (bucket < 0 || bucket > 12) {
        throw std::invalid_argument("color buckets must be within [0, 12]");
      }
    }
    sql += " AND EXISTS (SELECT 1 FROM image_color_swatches ics WHERE "
           "ics.image_id=i.id AND ics.color_bucket IN (" +
           placeholders(query.colorBuckets.size()) + "))";
    for (const int bucket : query.colorBuckets) values.emplace_back(bucket);
  }
  if (query.colorSimilarity) {
    const auto color = rgbToOklabQuery(query.colorSimilarity->rgb);
    sql += " AND EXISTS (SELECT 1 FROM image_color_swatches similarity WHERE "
           "similarity.image_id=i.id AND "
           "(similarity.oklab_l-?)*(similarity.oklab_l-?)+"
           "(similarity.oklab_a-?)*(similarity.oklab_a-?)+"
           "(similarity.oklab_b-?)*(similarity.oklab_b-?)<=?)";
    for (const double component : {color.l, color.a, color.b}) {
      values.emplace_back(component);
      values.emplace_back(component);
    }
    values.emplace_back(query.colorSimilarity->tolerance *
                        query.colorSimilarity->tolerance);
  }
  if (query.minimumLightness) {
    sql += " AND i.lightness>=?";
    values.emplace_back(*query.minimumLightness);
  }
  const auto requireUnit = [](const std::optional<double>& value, const char* role) {
    if (value && (!std::isfinite(*value) || *value < 0.0 || *value > 1.0)) {
      throw std::invalid_argument(std::string(role) + " must be within [0, 1]");
    }
  };
  requireUnit(query.minimumSaturation, "minimum saturation");
  requireUnit(query.maximumSaturation, "maximum saturation");
  requireUnit(query.minimumTransparentRatio, "minimum transparent ratio");
  if (query.minimumSaturation && query.maximumSaturation &&
      *query.minimumSaturation > *query.maximumSaturation) {
    throw std::invalid_argument("minimum saturation exceeds maximum saturation");
  }
  for (const auto& hue : {query.minimumHue, query.maximumHue}) {
    if (hue && (!std::isfinite(*hue) || *hue < 0.0 || *hue > 360.0)) {
      throw std::invalid_argument("catalog query hue must be within [0, 360]");
    }
  }
  if (query.minimumHue && query.maximumHue && *query.minimumHue > *query.maximumHue) {
    throw std::invalid_argument("minimum hue exceeds maximum hue");
  }
  if (query.minimumHue) { sql += " AND i.hue>=?"; values.emplace_back(*query.minimumHue); }
  if (query.maximumHue) { sql += " AND i.hue<=?"; values.emplace_back(*query.maximumHue); }
  if (query.minimumSaturation) { sql += " AND i.saturation>=?"; values.emplace_back(*query.minimumSaturation); }
  if (query.maximumSaturation) { sql += " AND i.saturation<=?"; values.emplace_back(*query.maximumSaturation); }
  if (query.minimumTransparentRatio) { sql += " AND i.transparent_ratio>=?"; values.emplace_back(*query.minimumTransparentRatio); }
  if (query.maximumLightness) {
    sql += " AND i.lightness<=?";
    values.emplace_back(*query.maximumLightness);
  }
  if (query.hasGenerationMetadata) {
    if (*query.hasGenerationMetadata) {
      sql += " AND EXISTS (SELECT 1 FROM image_generation_metadata gm "
             "WHERE gm.image_id=i.id)";
    } else {
      sql += " AND NOT EXISTS (SELECT 1 FROM image_generation_metadata gm "
             "WHERE gm.image_id=i.id)";
    }
  }
  if (query.generator) {
    if (*query.generator != "a1111" && *query.generator != "comfyui" &&
        *query.generator != "novelai" && *query.generator != "other") {
      throw std::invalid_argument("catalog query generator is invalid");
    }
    sql += " AND EXISTS (SELECT 1 FROM image_generation_metadata gm "
           "WHERE gm.image_id=i.id AND gm.generator=?)";
    values.emplace_back(*query.generator);
  }
  if (!query.availability.empty()) {
    sql += " AND i.availability IN (" + placeholders(query.availability.size()) + ')';
    for (const std::string& availability : query.availability) {
      values.emplace_back(availability);
    }
  }
  if (!query.duplicateStatuses.empty()) {
    sql += " AND EXISTS (SELECT 1 FROM duplicate_group_members dgm "
           "JOIN duplicate_groups dg ON dg.id=dgm.group_id "
           "WHERE dgm.image_id=i.id AND dg.status IN (" +
           placeholders(query.duplicateStatuses.size()) + "))";
    for (const std::string& status : query.duplicateStatuses) {
      values.emplace_back(status);
    }
  }
  return result;
}

}  // namespace detail

}  // namespace tagger::catalog
