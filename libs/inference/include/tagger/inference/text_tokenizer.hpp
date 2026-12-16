#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tagger::inference {

enum class TokenizerModelType {
  unigram,
  bpe,
  wordPiece,
};

struct TextTokenizerOptions {
  std::optional<std::int64_t> bosTokenId;
  std::optional<std::int64_t> eosTokenId;
  std::optional<std::int64_t> padTokenId;
  std::optional<std::int64_t> unkTokenId;
  std::optional<bool> prependBos;
  std::optional<bool> appendEos;
};

struct TokenizedText {
  std::vector<std::int64_t> inputIds;
  std::vector<std::int64_t> attentionMask;
};

// Pure C++ loader for HuggingFace `tokenizer.json` files supporting:
//   - Unigram (SentencePiece: SigLIP, SigLIP 2, Gemma, T5)
//   - BPE (CLIP, OpenCLIP, GPT-2 byte-level & </w> suffix)
//   - WordPiece (BERT, multilingual CLIP)
class TextTokenizer {
 public:
  static TextTokenizer loadFromFile(const std::filesystem::path& path,
                                    TextTokenizerOptions options = {});
  static TextTokenizer loadFromJson(std::string_view jsonText,
                                    TextTokenizerOptions options = {});

  ~TextTokenizer();
  TextTokenizer(TextTokenizer&&) noexcept;
  TextTokenizer& operator=(TextTokenizer&&) noexcept;
  TextTokenizer(const TextTokenizer&) = delete;
  TextTokenizer& operator=(const TextTokenizer&) = delete;

  [[nodiscard]] TokenizerModelType modelType() const noexcept;
  [[nodiscard]] std::size_t vocabSize() const noexcept;
  [[nodiscard]] std::optional<std::int64_t> bosTokenId() const noexcept;
  [[nodiscard]] std::optional<std::int64_t> eosTokenId() const noexcept;
  [[nodiscard]] std::int64_t padTokenId() const noexcept;
  [[nodiscard]] std::int64_t unkTokenId() const noexcept;

  [[nodiscard]] TokenizedText encode(std::string_view text,
                                     std::size_t maxLength = 64,
                                     bool padToMaxLength = false) const;

 private:
  struct Impl;
  explicit TextTokenizer(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

}  // namespace tagger::inference
