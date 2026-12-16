#pragma once

#include <cstddef>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "tagger/inference/types.hpp"

namespace tagger::inference {

struct TagMetadata {
  ExternalTagId externalTagId;
  std::string name;
  TagCategory category;
  std::uint64_t sourceCount;

  friend bool operator==(const TagMetadata&, const TagMetadata&) = default;
};

class TagVocabulary {
 public:
  static TagVocabulary loadSelectedTagsCsv(const std::filesystem::path& path);
  static TagVocabulary parseSelectedTagsCsv(std::string_view csv, std::string sourceName = "<memory>");

  [[nodiscard]] std::size_t size() const noexcept;
  [[nodiscard]] bool empty() const noexcept;
  [[nodiscard]] const TagMetadata& at(TagIndex index) const;
  [[nodiscard]] std::span<const TagMetadata> tags() const noexcept;

 private:
  explicit TagVocabulary(std::vector<TagMetadata> tags);

  std::vector<TagMetadata> tags_;
};

}  // namespace tagger::inference
