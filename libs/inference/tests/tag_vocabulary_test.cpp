#include "tagger/inference/tag_vocabulary.hpp"

#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

using tagger::inference::TagVocabulary;

void require(bool condition, std::string_view message) {
  if (!condition) {
    throw std::runtime_error(std::string(message));
  }
}

template <typename Function>
void requireThrows(Function&& function, std::string_view expectedMessage) {
  try {
    function();
  } catch (const std::runtime_error& error) {
    require(std::string_view(error.what()).find(expectedMessage) != std::string_view::npos,
            "exception did not contain the expected message");
    return;
  }
  throw std::runtime_error("expected std::runtime_error");
}

void testValidCsv() {
  const std::string csv =
    "\xef\xbb\xbftag_id,name,category,count\r\n"
    "9999999,general,9,100\r\n"
    "42,character_name,4,20\r\n"
    "7,\"tag_with_\"\"quote\"\"\",0,3\r\n";
  const TagVocabulary vocabulary = TagVocabulary::parseSelectedTagsCsv(csv, "valid.csv");

  require(vocabulary.size() == 3, "unexpected vocabulary size");
  require(vocabulary.at(0).externalTagId == 9999999, "external tag ID was not preserved");
  require(vocabulary.at(0).name == "general", "unexpected first tag name");
  require(vocabulary.at(0).category == tagger::inference::kRatingCategory,
          "unexpected rating category");
  require(vocabulary.at(1).externalTagId == 42, "tag index must not replace external ID");
  require(vocabulary.at(1).category == tagger::inference::kCharacterCategory,
          "unexpected character category");
  require(vocabulary.at(2).name == "tag_with_\"quote\"", "quoted field was decoded incorrectly");
  require(vocabulary.at(2).sourceCount == 3, "source count was not preserved");
  require(vocabulary.tags().data() == &vocabulary.at(0), "tags span does not reference vocabulary");
}

void testInvalidCsv() {
  requireThrows(
    [] { TagVocabulary::parseSelectedTagsCsv("id,name,category,count\n1,a,0,1\n", "bad.csv"); },
    "expected CSV header");
  requireThrows(
    [] {
      TagVocabulary::parseSelectedTagsCsv(
        "tag_id,name,category,count\n1,a,0,1\n1,b,4,2\n", "duplicate.csv");
    },
    "duplicate tag_id 1");
  requireThrows(
    [] {
      TagVocabulary::parseSelectedTagsCsv("tag_id,name,category,count\n1,a,no,1\n",
                                           "integer.csv");
    },
    "record 2: category is not a valid");
  requireThrows(
    [] {
      TagVocabulary::parseSelectedTagsCsv("tag_id,name,category,count\n1,\"broken,0,1\n",
                                           "quote.csv");
    },
    "unterminated quoted field");
  requireThrows(
    [] { TagVocabulary::parseSelectedTagsCsv("tag_id,name,category,count\n", "empty.csv"); },
    "tag vocabulary is empty");
}

void testRealVocabulary(const std::filesystem::path& path) {
  if (path.empty()) {
    return;
  }
  const TagVocabulary vocabulary = TagVocabulary::loadSelectedTagsCsv(path);
  require(vocabulary.size() == 10861, "unexpected EVA02 vocabulary size");
  require(vocabulary.at(0).name == "general", "unexpected EVA02 first output");
  require(vocabulary.at(0).externalTagId == 9999999, "unexpected EVA02 first external tag ID");
  require(vocabulary.at(0).category == tagger::inference::kRatingCategory,
          "unexpected EVA02 first category");
  require(vocabulary.at(4).name == "1girl", "unexpected EVA02 output index 4");
  require(vocabulary.at(4).externalTagId == 470575, "unexpected 1girl external tag ID");
  require(vocabulary.at(4).category == tagger::inference::kGeneralCategory,
          "unexpected 1girl category");
}

}  // namespace

int main(int argc, char* argv[]) {
  try {
    testValidCsv();
    testInvalidCsv();
    testRealVocabulary(argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path());
    std::cout << "tag_vocabulary_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "tag_vocabulary_test failed: " << error.what() << '\n';
    return 1;
  }
}
