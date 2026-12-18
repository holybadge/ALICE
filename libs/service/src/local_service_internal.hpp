#pragma once

#include "tagger/service/local_service.hpp"

#include <json/json.h>

#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tagger::service::detail {

[[nodiscard]] Json::Value parseJson(std::string_view json, std::string_view role);
[[nodiscard]] std::string writeJson(const Json::Value& value);
void requireObjectMembers(const Json::Value& object,
                          std::initializer_list<std::string_view> allowed,
                          std::initializer_list<std::string_view> required,
                          std::string_view role);
void requireSchemaVersion(const Json::Value& object, std::string_view role);
[[nodiscard]] std::string requiredString(const Json::Value& object,
                                         const char* field,
                                         std::string_view role);
[[nodiscard]] std::int64_t requiredInteger(const Json::Value& object,
                                           const char* field,
                                           std::string_view role);
[[nodiscard]] std::uint64_t requiredUnsigned(const Json::Value& object,
                                             const char* field,
                                             std::string_view role);
[[nodiscard]] std::vector<std::string> stringArray(const Json::Value& object,
                                                   const char* field,
                                                   std::string_view role);
[[nodiscard]] Json::Value sortedStrings(std::vector<std::string> values);
[[nodiscard]] Json::Value sortedIntegers(std::vector<int> values);
[[nodiscard]] Json::Value optionalIntegerJson(
    const std::optional<std::int64_t>& value);
[[nodiscard]] std::string jobStatusName(catalog::JobStatus status);
[[nodiscard]] catalog::JobStatus parseJobStatus(std::string_view value);
[[nodiscard]] std::string duplicateStatusName(
    catalog::DuplicateGroupStatus status);
[[nodiscard]] catalog::DuplicateGroupStatus parseDuplicateStatus(
    std::string_view status);
[[nodiscard]] Json::Value duplicateGroupJson(
    const catalog::DuplicateGroup& group);
[[nodiscard]] Json::Value jobJson(const catalog::Job& job);
[[nodiscard]] Json::Value savedQueryJson(const catalog::SavedQuery& savedQuery);
[[nodiscard]] Json::Value envelope(Json::Value body);
[[nodiscard]] Json::Value imageSummaryJson(
    const catalog::CatalogImageSummary& item);
[[nodiscard]] Json::Value imageTagDetailsJson(
    const catalog::ImageTagDetails& details);
[[nodiscard]] Json::Value generationMetadataJson(
    const catalog::ImageGenerationMetadata& metadata);
void applySourcePixelFormat(const catalog::CatalogDatabase& database,
                            catalog::ImageTagDetails& details);
[[nodiscard]] std::unique_ptr<CatalogLoopbackAdapter> createInferenceAdapter(
    catalog::CatalogDatabase& database,
    const inference::ModelRegistry* modelRegistry);
[[nodiscard]] catalog::CatalogImageQuery parseCatalogImageQueryObject(
    const Json::Value& value, bool requireSortAndLimit = true);

}  // namespace tagger::service::detail
