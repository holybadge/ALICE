#include "tagger/inference/tag_vocabulary.hpp"

#include "tagger/core/portable_path.hpp"

#include <charconv>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <system_error>
#include <unordered_set>
#include <utility>

namespace tagger::inference {
namespace {

using CsvRecord = std::vector<std::string>;

[[noreturn]] void fail(const std::string& source, std::size_t record, const std::string& message) {
  throw std::runtime_error(source + ": record " + std::to_string(record) + ": " + message);
}

std::vector<CsvRecord> parseCsv(std::string_view csv, const std::string& source) {
  if (csv.starts_with("\xef\xbb\xbf")) {
    csv.remove_prefix(3);
  }

  std::vector<CsvRecord> records;
  CsvRecord record;
  std::string field;
  bool quoted = false;
  bool afterQuote = false;
  std::size_t recordNumber = 1;

  const auto finishField = [&]() {
    record.push_back(std::move(field));
    field.clear();
    afterQuote = false;
  };
  const auto finishRecord = [&]() {
    finishField();
    records.push_back(std::move(record));
    record.clear();
    ++recordNumber;
  };

  for (std::size_t index = 0; index < csv.size(); ++index) {
    const char character = csv[index];
    if (quoted) {
      if (character == '"') {
        if (index + 1 < csv.size() && csv[index + 1] == '"') {
          field.push_back('"');
          ++index;
        } else {
          quoted = false;
          afterQuote = true;
        }
      } else {
        field.push_back(character);
      }
      continue;
    }

    if (afterQuote) {
      if (character == ',') {
        finishField();
      } else if (character == '\n') {
        finishRecord();
      } else if (character == '\r' && index + 1 < csv.size() && csv[index + 1] == '\n') {
        ++index;
        finishRecord();
      } else {
        fail(source, recordNumber, "unexpected character after closing quote");
      }
      continue;
    }

    if (character == '"') {
      if (!field.empty()) {
        fail(source, recordNumber, "quote must begin an empty field");
      }
      quoted = true;
    } else if (character == ',') {
      finishField();
    } else if (character == '\n') {
      finishRecord();
    } else if (character == '\r' && index + 1 < csv.size() && csv[index + 1] == '\n') {
      ++index;
      finishRecord();
    } else {
      field.push_back(character);
    }
  }

  if (quoted) {
    fail(source, recordNumber, "unterminated quoted field");
  }
  if (afterQuote || !field.empty() || !record.empty()) {
    finishRecord();
  }
  return records;
}

template <typename Integer>
Integer parseInteger(std::string_view value, const std::string& source, std::size_t record,
                     std::string_view column) {
  if (value.empty()) {
    fail(source, record, std::string(column) + " is empty");
  }
  Integer parsed{};
  const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
  if (result.ec != std::errc() || result.ptr != value.data() + value.size()) {
    fail(source, record, std::string(column) + " is not a valid non-negative integer");
  }
  return parsed;
}

}  // namespace

TagVocabulary TagVocabulary::loadSelectedTagsCsv(const std::filesystem::path& path) {
  std::ifstream file(core::pathForFilesystem(path), std::ios::binary);
  if (!file) {
    throw std::runtime_error("cannot open tag vocabulary: " +
                             core::pathToPortableUtf8(path));
  }
  std::string csv((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  if (file.bad()) {
    throw std::runtime_error("failed to read tag vocabulary: " +
                             core::pathToPortableUtf8(path));
  }
  return parseSelectedTagsCsv(csv, core::pathToPortableUtf8(path));
}

TagVocabulary TagVocabulary::parseSelectedTagsCsv(std::string_view csv, std::string sourceName) {
  std::vector<CsvRecord> records = parseCsv(csv, sourceName);
  const CsvRecord expectedHeader = {"tag_id", "name", "category", "count"};
  if (records.empty() || records.front() != expectedHeader) {
    throw std::runtime_error(sourceName + ": expected CSV header tag_id,name,category,count");
  }

  std::vector<TagMetadata> tags;
  tags.reserve(records.size() - 1);
  std::unordered_set<ExternalTagId> externalIds;
  externalIds.reserve(records.size() - 1);
  for (std::size_t index = 1; index < records.size(); ++index) {
    CsvRecord& record = records[index];
    const std::size_t recordNumber = index + 1;
    if (record.size() != expectedHeader.size()) {
      fail(sourceName, recordNumber,
           "expected 4 columns, got " + std::to_string(record.size()));
    }
    if (record[1].empty()) {
      fail(sourceName, recordNumber, "name is empty");
    }

    const ExternalTagId externalTagId =
      parseInteger<ExternalTagId>(record[0], sourceName, recordNumber, "tag_id");
    const unsigned int categoryValue =
      parseInteger<unsigned int>(record[2], sourceName, recordNumber, "category");
    if (categoryValue > std::numeric_limits<TagCategory>::max()) {
      fail(sourceName, recordNumber, "category is out of range");
    }
    const std::uint64_t sourceCount =
      parseInteger<std::uint64_t>(record[3], sourceName, recordNumber, "count");
    if (!externalIds.insert(externalTagId).second) {
      fail(sourceName, recordNumber, "duplicate tag_id " + std::to_string(externalTagId));
    }
    tags.push_back(
      {externalTagId, std::move(record[1]), static_cast<TagCategory>(categoryValue), sourceCount});
  }
  if (tags.empty()) {
    throw std::runtime_error(sourceName + ": tag vocabulary is empty");
  }
  if (tags.size() > std::numeric_limits<TagIndex>::max()) {
    throw std::runtime_error(sourceName + ": tag vocabulary exceeds TagIndex capacity");
  }
  return TagVocabulary(std::move(tags));
}

TagVocabulary::TagVocabulary(std::vector<TagMetadata> tags) : tags_(std::move(tags)) {}

std::size_t TagVocabulary::size() const noexcept { return tags_.size(); }

bool TagVocabulary::empty() const noexcept { return tags_.empty(); }

const TagMetadata& TagVocabulary::at(TagIndex index) const { return tags_.at(index); }

std::span<const TagMetadata> TagVocabulary::tags() const noexcept { return tags_; }

}  // namespace tagger::inference
