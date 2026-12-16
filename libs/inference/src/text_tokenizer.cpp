#include "tagger/inference/text_tokenizer.hpp"

#include "tagger/core/portable_path.hpp"

#include <json/json.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace tagger::inference {
namespace {

constexpr std::string_view kDefaultMetaspace = "\xE2\x96\x81";  // U+2581 metaspace

bool isAsciiWhitespace(unsigned char ch) {
  return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f' || ch == '\v';
}

bool isAsciiPunctuation(unsigned char ch) {
  return (ch >= 33 && ch <= 47) || (ch >= 58 && ch <= 64) ||
         (ch >= 91 && ch <= 96) || (ch >= 123 && ch <= 126);
}

// Decode one UTF-8 codepoint starting at `index`, advancing `index`.
std::uint32_t nextUtf8Codepoint(std::string_view text, std::size_t& index) {
  const unsigned char b0 = static_cast<unsigned char>(text[index]);
  if (b0 < 0x80) {
    ++index;
    return b0;
  }
  if ((b0 & 0xE0) == 0xC0 && index + 1 < text.size()) {
    const unsigned char b1 = static_cast<unsigned char>(text[index + 1]);
    if ((b1 & 0xC0) == 0x80) {
      index += 2;
      return ((b0 & 0x1FU) << 6) | (b1 & 0x3FU);
    }
  }
  if ((b0 & 0xF0) == 0xE0 && index + 2 < text.size()) {
    const unsigned char b1 = static_cast<unsigned char>(text[index + 1]);
    const unsigned char b2 = static_cast<unsigned char>(text[index + 2]);
    if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80) {
      index += 3;
      return ((b0 & 0x0FU) << 12) | ((b1 & 0x3FU) << 6) | (b2 & 0x3FU);
    }
  }
  if ((b0 & 0xF8) == 0xF0 && index + 3 < text.size()) {
    const unsigned char b1 = static_cast<unsigned char>(text[index + 1]);
    const unsigned char b2 = static_cast<unsigned char>(text[index + 2]);
    const unsigned char b3 = static_cast<unsigned char>(text[index + 3]);
    if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80 && (b3 & 0xC0) == 0x80) {
      index += 4;
      return ((b0 & 0x07U) << 18) | ((b1 & 0x3FU) << 12) |
             ((b2 & 0x3FU) << 6) | (b3 & 0x3FU);
    }
  }
  ++index;
  return 0xFFFD;
}

void appendUtf8(std::string& out, std::uint32_t cp) {
  if (cp < 0x80) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

bool isCjkCodepoint(std::uint32_t cp) {
  return (cp >= 0x4E00 && cp <= 0x9FFF) || (cp >= 0x3400 && cp <= 0x4DBF) ||
         (cp >= 0x20000 && cp <= 0x2A6DF) || (cp >= 0x2A700 && cp <= 0x2B73F) ||
         (cp >= 0x2B740 && cp <= 0x2B81F) || (cp >= 0x2B820 && cp <= 0x2CEAF) ||
         (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0x2F800 && cp <= 0x2FA1F) ||
         (cp >= 0x3040 && cp <= 0x30FF) || (cp >= 0xAC00 && cp <= 0xD7AF);
}

// GPT-2 / OpenCLIP byte-to-unicode mapping table.
const std::array<std::string, 256>& gpt2ByteToUnicode() {
  static const std::array<std::string, 256> table = [] {
    std::array<std::string, 256> map;
    std::array<bool, 256> direct{};
    for (int b = '!'; b <= '~'; ++b) direct[static_cast<std::size_t>(b)] = true;
    for (int b = 0xA1; b <= 0xAC; ++b) direct[static_cast<std::size_t>(b)] = true;
    for (int b = 0xAE; b <= 0xFF; ++b) direct[static_cast<std::size_t>(b)] = true;
    std::uint32_t extra = 0;
    for (int b = 0; b < 256; ++b) {
      std::string encoded;
      if (direct[static_cast<std::size_t>(b)]) {
        appendUtf8(encoded, static_cast<std::uint32_t>(b));
      } else {
        appendUtf8(encoded, 256U + extra);
        ++extra;
      }
      map[static_cast<std::size_t>(b)] = std::move(encoded);
    }
    return map;
  }();
  return table;
}

std::string byteFallbackPiece(unsigned char byte) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string piece = "<0x00>";
  piece[3] = kHex[(byte >> 4) & 0x0F];
  piece[4] = kHex[byte & 0x0F];
  return piece;
}

std::string toAsciiLower(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (char ch : input) {
    const unsigned char uch = static_cast<unsigned char>(ch);
    if (uch >= 'A' && uch <= 'Z') {
      out.push_back(static_cast<char>(uch + ('a' - 'A')));
    } else {
      out.push_back(ch);
    }
  }
  return out;
}

std::string collapseAndTrimWhitespace(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  bool inSpace = true;
  for (char ch : input) {
    if (isAsciiWhitespace(static_cast<unsigned char>(ch))) {
      if (!inSpace) {
        out.push_back(' ');
        inSpace = true;
      }
    } else {
      out.push_back(ch);
      inSpace = false;
    }
  }
  if (!out.empty() && out.back() == ' ') {
    out.pop_back();
  }
  return out;
}

std::vector<std::string> splitWhitespace(std::string_view text) {
  std::vector<std::string> tokens;
  std::size_t i = 0;
  while (i < text.size()) {
    while (i < text.size() && isAsciiWhitespace(static_cast<unsigned char>(text[i]))) {
      ++i;
    }
    if (i >= text.size()) break;
    const std::size_t start = i;
    while (i < text.size() && !isAsciiWhitespace(static_cast<unsigned char>(text[i]))) {
      ++i;
    }
    tokens.emplace_back(text.substr(start, i - start));
  }
  return tokens;
}

std::vector<std::string> splitWordPiecePreTokens(std::string_view text) {
  std::vector<std::string> tokens;
  std::string current;
  auto flush = [&]() {
    if (!current.empty()) {
      tokens.push_back(std::move(current));
      current.clear();
    }
  };
  std::size_t i = 0;
  while (i < text.size()) {
    const std::size_t start = i;
    const std::uint32_t cp = nextUtf8Codepoint(text, i);
    const std::string_view slice = text.substr(start, i - start);
    if (cp < 0x80 && isAsciiWhitespace(static_cast<unsigned char>(cp))) {
      flush();
    } else if (cp < 0x80 && isAsciiPunctuation(static_cast<unsigned char>(cp))) {
      flush();
      tokens.emplace_back(slice);
    } else if (isCjkCodepoint(cp)) {
      flush();
      tokens.emplace_back(slice);
    } else {
      current.append(slice);
    }
  }
  flush();
  return tokens;
}

struct NormalizerConfig {
  bool lowercase = false;
  bool stripWhitespace = false;
  bool collapseWhitespace = false;
  std::string prepend;
};

void inspectNormalizer(const Json::Value& node, NormalizerConfig& cfg) {
  if (!node.isObject()) return;
  const std::string type = node["type"].isString() ? node["type"].asString() : "";
  if (type == "Sequence" && node["normalizers"].isArray()) {
    for (const auto& child : node["normalizers"]) {
      inspectNormalizer(child, cfg);
    }
  } else if (type == "Lowercase") {
    cfg.lowercase = true;
  } else if (type == "BertNormalizer") {
    if (!node.isMember("lowercase") || node["lowercase"].asBool()) {
      cfg.lowercase = true;
    }
    cfg.stripWhitespace = true;
  } else if (type == "Strip") {
    cfg.stripWhitespace = true;
  } else if (type == "Replace") {
    const auto& pattern = node["pattern"];
    const std::string content =
        node["content"].isString() ? node["content"].asString() : "";
    if (pattern.isObject() && pattern["Regex"].isString() && content == " ") {
      const std::string regex = pattern["Regex"].asString();
      if (regex.find("\\s") != std::string::npos || regex == " {2,}") {
        cfg.collapseWhitespace = true;
      }
    }
  } else if (type == "Prepend" && node["prepend"].isString()) {
    cfg.prepend = node["prepend"].asString();
  }
}

struct PreTokenizerConfig {
  bool useMetaspace = false;
  std::string metaspaceReplacement = std::string(kDefaultMetaspace);
  bool metaspacePrependAlways = true;
  bool useByteLevel = false;
  bool byteLevelAddPrefixSpace = false;
  bool splitWhitespace = false;
  bool bertSplit = false;
};

void inspectPreTokenizer(const Json::Value& node, PreTokenizerConfig& cfg) {
  if (!node.isObject()) return;
  const std::string type = node["type"].isString() ? node["type"].asString() : "";
  if (type == "Sequence" && node["pretokenizers"].isArray()) {
    for (const auto& child : node["pretokenizers"]) {
      inspectPreTokenizer(child, cfg);
    }
  } else if (type == "Metaspace") {
    cfg.useMetaspace = true;
    if (node["replacement"].isString() && !node["replacement"].asString().empty()) {
      cfg.metaspaceReplacement = node["replacement"].asString();
    }
    if (node["prepend_scheme"].isString()) {
      cfg.metaspacePrependAlways = node["prepend_scheme"].asString() != "never";
    } else if (node["add_prefix_space"].isBool()) {
      cfg.metaspacePrependAlways = node["add_prefix_space"].asBool();
    }
  } else if (type == "ByteLevel") {
    cfg.useByteLevel = true;
    if (node["add_prefix_space"].isBool()) {
      cfg.byteLevelAddPrefixSpace = node["add_prefix_space"].asBool();
    }
  } else if (type == "BertPreTokenizer") {
    cfg.bertSplit = true;
  } else if (type == "Whitespace" || type == "WhitespaceSplit" || type == "Split") {
    cfg.splitWhitespace = true;
  }
}

struct PostProcessorConfig {
  bool prependBos = false;
  bool appendEos = false;
  std::optional<std::int64_t> bosId;
  std::optional<std::int64_t> eosId;
};

void inspectPostProcessor(const Json::Value& node,
                          const std::unordered_map<std::string, std::int64_t>& specialTokens,
                          PostProcessorConfig& cfg) {
  if (!node.isObject()) return;
  const std::string type = node["type"].isString() ? node["type"].asString() : "";
  if (type == "Sequence" && node["processors"].isArray()) {
    for (const auto& child : node["processors"]) {
      inspectPostProcessor(child, specialTokens, cfg);
    }
    return;
  }
  if (type == "TemplateProcessing" && node["single"].isArray()) {
    const auto& single = node["single"];
    bool seenSequence = false;
    for (const auto& entry : single) {
      if (entry.isObject() && entry.isMember("Sequence")) {
        seenSequence = true;
      } else if (entry.isObject() && entry.isMember("SpecialToken")) {
        const auto& st = entry["SpecialToken"];
        const std::string idStr = st["id"].isString() ? st["id"].asString() : "";
        std::optional<std::int64_t> tokenId;
        if (node["special_tokens"].isObject() &&
            node["special_tokens"].isMember(idStr) &&
            node["special_tokens"][idStr]["ids"].isArray() &&
            !node["special_tokens"][idStr]["ids"].empty()) {
          tokenId = node["special_tokens"][idStr]["ids"][0].asInt64();
        } else if (const auto it = specialTokens.find(idStr); it != specialTokens.end()) {
          tokenId = it->second;
        }
        if (tokenId) {
          if (!seenSequence) {
            cfg.prependBos = true;
            cfg.bosId = *tokenId;
          } else {
            cfg.appendEos = true;
            cfg.eosId = *tokenId;
          }
        }
      }
    }
  } else if (type == "BertProcessing") {
    if (node["cls"].isArray() && node["cls"].size() >= 2 && node["cls"][1].isIntegral()) {
      cfg.prependBos = true;
      cfg.bosId = node["cls"][1].asInt64();
    }
    if (node["sep"].isArray() && node["sep"].size() >= 2 && node["sep"][1].isIntegral()) {
      cfg.appendEos = true;
      cfg.eosId = node["sep"][1].asInt64();
    }
  } else if (type == "RobertaProcessing") {
    if (node["cls"].isArray() && node["cls"].size() >= 2 && node["cls"][1].isIntegral()) {
      cfg.prependBos = true;
      cfg.bosId = node["cls"][1].asInt64();
    }
    if (node["sep"].isArray() && node["sep"].size() >= 2 && node["sep"][1].isIntegral()) {
      cfg.appendEos = true;
      cfg.eosId = node["sep"][1].asInt64();
    }
  }
}

std::optional<std::int64_t> lookupAny(
    const std::unordered_map<std::string, std::int64_t>& vocab,
    std::initializer_list<std::string_view> candidates) {
  for (const auto name : candidates) {
    if (const auto it = vocab.find(std::string(name)); it != vocab.end()) {
      return it->second;
    }
  }
  return std::nullopt;
}

}  // namespace

struct TextTokenizer::Impl {
  TokenizerModelType modelType = TokenizerModelType::unigram;
  std::size_t vocabSize = 0;
  std::unordered_map<std::string, std::int64_t> tokenToId;
  std::unordered_map<std::string, double> unigramScores;
  std::size_t maxPieceBytes = 1;

  // BPE state
  std::unordered_map<std::string, std::size_t> bpeMergeRanks;
  // With literal spaces replaced before the literal-space Split, the whole
  // normalized span reaches BPE, including tabs and other whitespace.
  std::string literalSpaceReplacement;
  std::unordered_map<char, std::vector<std::pair<std::string, std::int64_t>>> rawAddedTokens;
  std::string endOfWordSuffix;

  // WordPiece state
  std::string continuingSubwordPrefix = "##";

  NormalizerConfig normalizer;
  PreTokenizerConfig preTokenizer;
  bool hasByteFallback = false;
  std::array<std::optional<std::int64_t>, 256> byteFallbackIds{};

  std::optional<std::int64_t> bosId;
  std::optional<std::int64_t> eosId;
  std::int64_t padId = 0;
  std::int64_t unkId = 0;
  bool prependBos = false;
  bool appendEos = false;

  [[nodiscard]] std::string normalizeText(std::string_view raw) const {
    std::string text(raw);
    if (normalizer.lowercase) {
      text = toAsciiLower(text);
    }
    if (normalizer.stripWhitespace || normalizer.collapseWhitespace) {
      text = collapseAndTrimWhitespace(text);
    }
    if (!normalizer.prepend.empty() && !text.empty()) {
      if (!text.starts_with(normalizer.prepend)) {
        text = normalizer.prepend + text;
      }
    }
    return text;
  }

  void encodeUnigramPiece(std::string_view piece,
                          std::vector<std::int64_t>& out) const {
    if (piece.empty()) return;
    // Collect UTF-8 codepoint byte offsets so Viterbi splits only on valid UTF-8 boundaries.
    std::vector<std::size_t> offsets;
    offsets.reserve(piece.size() + 1);
    std::size_t cursor = 0;
    while (cursor < piece.size()) {
      offsets.push_back(cursor);
      (void)nextUtf8Codepoint(piece, cursor);
    }
    offsets.push_back(piece.size());

    const std::size_t n = offsets.size() - 1;
    constexpr double kNegInf = -1e30;
    constexpr double kUnkPenalty = -100.0;
    std::vector<double> bestScore(n + 1, kNegInf);
    std::vector<std::size_t> prevNode(n + 1, 0);
    std::vector<std::int64_t> chosenId(n + 1, unkId);
    std::vector<bool> isFallbackByte(n + 1, false);
    bestScore[0] = 0.0;

    for (std::size_t i = 0; i < n; ++i) {
      if (bestScore[i] <= kNegInf * 0.5) continue;
      const std::size_t startByte = offsets[i];
      bool matchedAny = false;
      for (std::size_t j = i + 1; j <= n; ++j) {
        const std::size_t endByte = offsets[j];
        if (endByte - startByte > maxPieceBytes) break;
        const std::string sub(piece.substr(startByte, endByte - startByte));
        const auto scoreIt = unigramScores.find(sub);
        if (scoreIt != unigramScores.end()) {
          matchedAny = true;
          const double candidate = bestScore[i] + scoreIt->second;
          if (candidate > bestScore[j]) {
            bestScore[j] = candidate;
            prevNode[j] = i;
            chosenId[j] = tokenToId.at(sub);
            isFallbackByte[j] = false;
          }
        }
      }
      if (!matchedAny) {
        const double candidate = bestScore[i] + kUnkPenalty;
        if (candidate > bestScore[i + 1]) {
          bestScore[i + 1] = candidate;
          prevNode[i + 1] = i;
          chosenId[i + 1] = unkId;
          isFallbackByte[i + 1] = true;
        }
      }
    }

    // Backtrack path.
    struct Step {
      std::size_t from;
      std::size_t to;
      std::int64_t id;
      bool fallback;
    };
    std::vector<Step> steps;
    for (std::size_t cur = n; cur > 0;) {
      const std::size_t prev = prevNode[cur];
      steps.push_back({prev, cur, chosenId[cur], isFallbackByte[cur]});
      cur = prev;
    }
    std::reverse(steps.begin(), steps.end());

    for (const auto& step : steps) {
      if (!step.fallback) {
        out.push_back(step.id);
      } else if (hasByteFallback) {
        const std::size_t startByte = offsets[step.from];
        const std::size_t endByte = offsets[step.to];
        for (std::size_t b = startByte; b < endByte; ++b) {
          const unsigned char byte = static_cast<unsigned char>(piece[b]);
          if (byteFallbackIds[byte]) {
            out.push_back(*byteFallbackIds[byte]);
          } else {
            out.push_back(unkId);
          }
        }
      } else {
        out.push_back(unkId);
      }
    }
  }

  void encodeBpeWord(std::string_view word,
                     std::vector<std::int64_t>& out) const {
    if (word.empty()) return;
    std::vector<std::string> symbols;
    if (preTokenizer.useByteLevel) {
      const auto& byteMap = gpt2ByteToUnicode();
      symbols.reserve(word.size());
      for (char ch : word) {
        symbols.push_back(byteMap[static_cast<unsigned char>(ch)]);
      }
    } else {
      std::size_t cursor = 0;
      while (cursor < word.size()) {
        const std::size_t start = cursor;
        (void)nextUtf8Codepoint(word, cursor);
        symbols.emplace_back(word.substr(start, cursor - start));
      }
      if (!endOfWordSuffix.empty() && !symbols.empty()) {
        symbols.back().append(endOfWordSuffix);
      }
    }

    while (symbols.size() > 1) {
      std::size_t bestRank = std::numeric_limits<std::size_t>::max();
      std::size_t bestIndex = std::numeric_limits<std::size_t>::max();
      for (std::size_t i = 0; i + 1 < symbols.size(); ++i) {
        std::string key;
        key.reserve(symbols[i].size() + 1 + symbols[i + 1].size());
        key.append(symbols[i]);
        key.push_back('\x1F');
        key.append(symbols[i + 1]);
        const auto it = bpeMergeRanks.find(key);
        if (it != bpeMergeRanks.end() && it->second < bestRank) {
          bestRank = it->second;
          bestIndex = i;
        }
      }
      if (bestIndex == std::numeric_limits<std::size_t>::max()) break;
      const std::string merged = symbols[bestIndex] + symbols[bestIndex + 1];
      symbols[bestIndex] = merged;
      symbols.erase(symbols.begin() + static_cast<std::ptrdiff_t>(bestIndex + 1));
    }

    for (const auto& sym : symbols) {
      if (const auto it = tokenToId.find(sym); it != tokenToId.end()) {
        out.push_back(it->second);
      } else if (hasByteFallback) {
        for (char ch : sym) {
          const unsigned char byte = static_cast<unsigned char>(ch);
          out.push_back(byteFallbackIds[byte].value_or(unkId));
        }
      } else {
        out.push_back(unkId);
      }
    }
  }

  void encodeLiteralSpaceBpe(std::string_view raw, std::vector<std::int64_t>& out) const {
    std::string span;
    for (std::size_t i = 0; i < raw.size();) {
      const auto candidates = rawAddedTokens.find(raw[i]);
      if (candidates != rawAddedTokens.end()) {
        const auto& tokens = candidates->second;
        const auto match = std::find_if(tokens.begin(), tokens.end(), [&](const auto& token) {
          return raw.substr(i).starts_with(token.first);
        });
        if (match != tokens.end()) {
          encodeBpeWord(span, out);
          span.clear();
          out.push_back(match->second);
          i += match->first.size();
          continue;
        }
      }
      if (raw[i] == ' ') span.append(literalSpaceReplacement);
      else span.push_back(raw[i]);
      ++i;
    }
    encodeBpeWord(span, out);
  }

  void encodeWordPieceWord(std::string_view word,
                           std::vector<std::int64_t>& out) const {
    if (word.empty()) return;
    std::vector<std::size_t> offsets;
    std::size_t cursor = 0;
    while (cursor < word.size()) {
      offsets.push_back(cursor);
      (void)nextUtf8Codepoint(word, cursor);
    }
    offsets.push_back(word.size());

    const std::size_t n = offsets.size() - 1;
    std::vector<std::int64_t> subTokens;
    std::size_t start = 0;
    while (start < n) {
      std::size_t end = n;
      std::optional<std::int64_t> matched;
      while (end > start) {
        std::string candidate;
        if (start > 0) candidate.append(continuingSubwordPrefix);
        candidate.append(word.substr(offsets[start], offsets[end] - offsets[start]));
        if (const auto it = tokenToId.find(candidate); it != tokenToId.end()) {
          matched = it->second;
          break;
        }
        --end;
      }
      if (!matched) {
        out.push_back(unkId);
        return;
      }
      subTokens.push_back(*matched);
      start = end;
    }
    out.insert(out.end(), subTokens.begin(), subTokens.end());
  }

  [[nodiscard]] TokenizedText encode(std::string_view rawText,
                                     std::size_t maxLength,
                                     bool padToMaxLength) const {
    if (maxLength == 0) {
      throw std::invalid_argument("tokenizer maxLength must be positive");
    }

    const std::string normalized = normalizeText(rawText);
    std::vector<std::int64_t> body;

    if (!normalized.empty()) {
      if (modelType == TokenizerModelType::unigram) {
        std::string prepared;
        if (preTokenizer.useMetaspace) {
          if (preTokenizer.metaspacePrependAlways &&
              !normalized.starts_with(preTokenizer.metaspaceReplacement)) {
            prepared.append(preTokenizer.metaspaceReplacement);
          }
          for (char ch : normalized) {
            if (isAsciiWhitespace(static_cast<unsigned char>(ch))) {
              prepared.append(preTokenizer.metaspaceReplacement);
            } else {
              prepared.push_back(ch);
            }
          }
        } else {
          prepared = normalized;
        }
        encodeUnigramPiece(prepared, body);
      } else if (modelType == TokenizerModelType::bpe) {
        if (!literalSpaceReplacement.empty()) {
          encodeLiteralSpaceBpe(rawText, body);
        } else if (preTokenizer.useByteLevel) {
          std::string input = normalized;
          if (preTokenizer.byteLevelAddPrefixSpace && !input.starts_with(' ')) {
            input.insert(input.begin(), ' ');
          }
          // Split on whitespace while keeping leading space attached to each word (GPT-2 style).
          std::size_t i = 0;
          while (i < input.size()) {
            const std::size_t start = i;
            if (isAsciiWhitespace(static_cast<unsigned char>(input[i]))) {
              ++i;
            }
            while (i < input.size() && !isAsciiWhitespace(static_cast<unsigned char>(input[i]))) {
              ++i;
            }
            encodeBpeWord(std::string_view(input).substr(start, i - start), body);
          }
        } else if (preTokenizer.useMetaspace) {
          std::string prepared;
          if (preTokenizer.metaspacePrependAlways &&
              !normalized.starts_with(preTokenizer.metaspaceReplacement)) {
            prepared.append(preTokenizer.metaspaceReplacement);
          }
          for (char ch : normalized) {
            if (isAsciiWhitespace(static_cast<unsigned char>(ch))) {
              prepared.append(preTokenizer.metaspaceReplacement);
            } else {
              prepared.push_back(ch);
            }
          }
          encodeBpeWord(prepared, body);
        } else {
          for (const auto& word : splitWhitespace(normalized)) {
            encodeBpeWord(word, body);
          }
        }
      } else {
        const auto words = preTokenizer.bertSplit
                               ? splitWordPiecePreTokens(normalized)
                               : splitWhitespace(normalized);
        for (const auto& word : words) {
          encodeWordPieceWord(word, body);
        }
      }
    }

    const std::size_t reserved =
        (prependBos && bosId ? 1U : 0U) + (appendEos && eosId ? 1U : 0U);
    const std::size_t maxBody = maxLength > reserved ? maxLength - reserved : 0U;
    if (body.size() > maxBody) {
      body.resize(maxBody);
    }

    TokenizedText result;
    result.inputIds.reserve(padToMaxLength ? maxLength : body.size() + reserved);
    result.attentionMask.reserve(padToMaxLength ? maxLength : body.size() + reserved);

    if (prependBos && bosId && result.inputIds.size() < maxLength) {
      result.inputIds.push_back(*bosId);
      result.attentionMask.push_back(1);
    }
    for (std::int64_t id : body) {
      if (result.inputIds.size() >= maxLength) break;
      result.inputIds.push_back(id);
      result.attentionMask.push_back(1);
    }
    if (appendEos && eosId && result.inputIds.size() < maxLength) {
      result.inputIds.push_back(*eosId);
      result.attentionMask.push_back(1);
    }
    if (result.inputIds.empty()) {
      // Never return an empty sequence to ONNX Runtime.
      result.inputIds.push_back(eosId.value_or(padId));
      result.attentionMask.push_back(1);
    }
    if (padToMaxLength) {
      while (result.inputIds.size() < maxLength) {
        result.inputIds.push_back(padId);
        result.attentionMask.push_back(0);
      }
    }
    return result;
  }
};

TextTokenizer::TextTokenizer(std::unique_ptr<Impl> impl)
    : impl_(std::move(impl)) {}

TextTokenizer::~TextTokenizer() = default;
TextTokenizer::TextTokenizer(TextTokenizer&&) noexcept = default;
TextTokenizer& TextTokenizer::operator=(TextTokenizer&&) noexcept = default;

TextTokenizer TextTokenizer::loadFromFile(const std::filesystem::path& path,
                                          TextTokenizerOptions options) {
  std::ifstream stream(core::pathForFilesystem(path), std::ios::binary);
  if (!stream) {
    throw std::runtime_error("failed to open tokenizer file: " + path.string());
  }
  std::ostringstream buffer;
  buffer << stream.rdbuf();
  return loadFromJson(buffer.str(), std::move(options));
}

TextTokenizer TextTokenizer::loadFromJson(std::string_view jsonText,
                                          TextTokenizerOptions options) {
  Json::CharReaderBuilder builder;
  builder["collectComments"] = false;
  std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  Json::Value root;
  std::string errors;
  if (!reader->parse(jsonText.data(), jsonText.data() + jsonText.size(), &root, &errors) ||
      !root.isObject()) {
    throw std::invalid_argument("invalid tokenizer.json: " + errors);
  }
  if (!root["model"].isObject()) {
    throw std::invalid_argument("tokenizer.json is missing model object");
  }

  auto impl = std::make_unique<Impl>();
  const auto& model = root["model"];
  const std::string type = model["type"].isString() ? model["type"].asString() : "";

  const auto& norm = root["normalizer"];
  const auto& split = root["pre_tokenizer"];
  if (type == "BPE" && norm["type"] == "Replace" && norm["pattern"]["String"] == " " &&
      norm["content"].isString() && norm["content"].asString().find(' ') == std::string::npos &&
      split["type"] == "Split" && split["pattern"]["String"] == " " &&
      split["behavior"] == "MergedWithPrevious" && !split["invert"].asBool()) {
    impl->literalSpaceReplacement = norm["content"].asString();
  }
  std::unordered_map<std::string, std::int64_t> specialTokens;
  if (root["added_tokens"].isArray()) {
    for (const auto& entry : root["added_tokens"]) {
      if (!entry.isObject() || !entry["content"].isString() || !entry["id"].isIntegral()) {
        continue;
      }
      const std::string content = entry["content"].asString();
      const std::int64_t id = entry["id"].asInt64();
      impl->tokenToId[content] = id;
      if (!impl->literalSpaceReplacement.empty() && !content.empty() &&
          !entry["normalized"].asBool() && !entry["single_word"].asBool() &&
          !entry["lstrip"].asBool() && !entry["rstrip"].asBool()) {
        impl->rawAddedTokens[content.front()].emplace_back(content, id);
      }
      if (entry["special"].isBool() && entry["special"].asBool()) {
        specialTokens[content] = id;
      }
    }
  }

  for (auto& bucket : impl->rawAddedTokens) {
    std::stable_sort(bucket.second.begin(), bucket.second.end(), [](const auto& a, const auto& b) {
      return a.first.size() > b.first.size();
    });
  }

  if (type == "Unigram") {
    impl->modelType = TokenizerModelType::unigram;
    const auto& vocab = model["vocab"];
    if (!vocab.isArray() || vocab.empty()) {
      throw std::invalid_argument("Unigram tokenizer.json must provide non-empty vocab array");
    }
    impl->vocabSize = vocab.size();
    impl->unigramScores.reserve(vocab.size());
    for (Json::ArrayIndex i = 0; i < vocab.size(); ++i) {
      const auto& item = vocab[i];
      if (!item.isArray() || item.size() < 2 || !item[0].isString() || !item[1].isNumeric()) {
        throw std::invalid_argument("Unigram vocab entry must be [piece, score]");
      }
      const std::string piece = item[0].asString();
      const double score = item[1].asDouble();
      impl->tokenToId[piece] = static_cast<std::int64_t>(i);
      impl->unigramScores[piece] = score;
      impl->maxPieceBytes = std::max(impl->maxPieceBytes, piece.size());
    }
    if (model["unk_id"].isIntegral()) {
      impl->unkId = model["unk_id"].asInt64();
    }
  } else if (type == "BPE") {
    impl->modelType = TokenizerModelType::bpe;
    const auto& vocab = model["vocab"];
    if (!vocab.isObject() || vocab.empty()) {
      throw std::invalid_argument("BPE tokenizer.json must provide non-empty vocab object");
    }
    for (const auto& name : vocab.getMemberNames()) {
      if (!vocab[name].isIntegral()) continue;
      impl->tokenToId[name] = vocab[name].asInt64();
      impl->maxPieceBytes = std::max(impl->maxPieceBytes, name.size());
    }
    impl->vocabSize = impl->tokenToId.size();
    if (model["end_of_word_suffix"].isString()) {
      impl->endOfWordSuffix = model["end_of_word_suffix"].asString();
    }
    if (model["unk_token"].isString()) {
      if (const auto it = impl->tokenToId.find(model["unk_token"].asString());
          it != impl->tokenToId.end()) {
        impl->unkId = it->second;
      }
    }
    if (model["merges"].isArray()) {
      const auto& merges = model["merges"];
      impl->bpeMergeRanks.reserve(merges.size());
      for (Json::ArrayIndex i = 0; i < merges.size(); ++i) {
        const auto& m = merges[i];
        std::string a;
        std::string b;
        if (m.isString()) {
          const std::string line = m.asString();
          const std::size_t space = line.find(' ');
          if (space == std::string::npos) continue;
          a = line.substr(0, space);
          b = line.substr(space + 1);
        } else if (m.isArray() && m.size() == 2 && m[0].isString() && m[1].isString()) {
          a = m[0].asString();
          b = m[1].asString();
        } else {
          continue;
        }
        impl->bpeMergeRanks[a + "\x1F" + b] = static_cast<std::size_t>(i);
      }
    }
  } else if (type == "WordPiece") {
    impl->modelType = TokenizerModelType::wordPiece;
    const auto& vocab = model["vocab"];
    if (!vocab.isObject() || vocab.empty()) {
      throw std::invalid_argument("WordPiece tokenizer.json must provide non-empty vocab object");
    }
    for (const auto& name : vocab.getMemberNames()) {
      if (!vocab[name].isIntegral()) continue;
      impl->tokenToId[name] = vocab[name].asInt64();
      impl->maxPieceBytes = std::max(impl->maxPieceBytes, name.size());
    }
    impl->vocabSize = impl->tokenToId.size();
    if (model["continuing_subword_prefix"].isString()) {
      impl->continuingSubwordPrefix = model["continuing_subword_prefix"].asString();
    }
    if (model["unk_token"].isString()) {
      if (const auto it = impl->tokenToId.find(model["unk_token"].asString());
          it != impl->tokenToId.end()) {
        impl->unkId = it->second;
      }
    }
  } else {
    throw std::invalid_argument("unsupported tokenizer model type: " + type);
  }

  // Detect byte fallback pieces `<0x00>` .. `<0xFF>` automatically.
  std::size_t bytePiecesFound = 0;
  for (int b = 0; b < 256; ++b) {
    const std::string piece = byteFallbackPiece(static_cast<unsigned char>(b));
    if (const auto it = impl->tokenToId.find(piece); it != impl->tokenToId.end()) {
      impl->byteFallbackIds[static_cast<std::size_t>(b)] = it->second;
      ++bytePiecesFound;
    }
  }
  impl->hasByteFallback = model["byte_fallback"].isBool()
                              ? model["byte_fallback"].asBool()
                              : bytePiecesFound >= 128;

  if (root.isMember("normalizer")) {
    inspectNormalizer(root["normalizer"], impl->normalizer);
  }
  if (root.isMember("pre_tokenizer")) {
    inspectPreTokenizer(root["pre_tokenizer"], impl->preTokenizer);
  } else if (impl->modelType == TokenizerModelType::unigram) {
    // SentencePiece Unigram models default to Metaspace when pre_tokenizer is omitted.
    impl->preTokenizer.useMetaspace = true;
  }

  PostProcessorConfig postCfg;
  if (root.isMember("post_processor")) {
    inspectPostProcessor(root["post_processor"], specialTokens, postCfg);
  }

  impl->bosId = postCfg.bosId
                    ? postCfg.bosId
                    : lookupAny(impl->tokenToId, {"<s>", "<bos>", "[CLS]", "<|startoftext|>"});
  impl->eosId = postCfg.eosId
                    ? postCfg.eosId
                    : lookupAny(impl->tokenToId, {"</s>", "<eos>", "[SEP]", "<|endoftext|>"});
  if (auto pad = lookupAny(impl->tokenToId, {"<pad>", "[PAD]", "<|pad|>"})) {
    impl->padId = *pad;
  } else if (root["padding"].isObject() && root["padding"]["pad_id"].isIntegral()) {
    impl->padId = root["padding"]["pad_id"].asInt64();
  } else if (impl->eosId) {
    impl->padId = *impl->eosId;
  }
  if (auto unk = lookupAny(impl->tokenToId, {"<unk>", "[UNK]"})) {
    impl->unkId = *unk;
  }

  impl->prependBos = postCfg.prependBos;
  impl->appendEos = postCfg.appendEos;
  if (!postCfg.prependBos && !postCfg.appendEos &&
      impl->modelType == TokenizerModelType::unigram && impl->eosId) {
    // SigLIP / T5 Unigram tokenizers typically terminate with EOS (`</s>`).
    impl->appendEos = true;
  }

  // Apply explicit caller overrides.
  if (options.bosTokenId) impl->bosId = *options.bosTokenId;
  if (options.eosTokenId) impl->eosId = *options.eosTokenId;
  if (options.padTokenId) impl->padId = *options.padTokenId;
  if (options.unkTokenId) impl->unkId = *options.unkTokenId;
  if (options.prependBos) impl->prependBos = *options.prependBos;
  if (options.appendEos) impl->appendEos = *options.appendEos;

  return TextTokenizer(std::move(impl));
}

TokenizerModelType TextTokenizer::modelType() const noexcept {
  return impl_->modelType;
}

std::size_t TextTokenizer::vocabSize() const noexcept {
  return impl_->vocabSize;
}

std::optional<std::int64_t> TextTokenizer::bosTokenId() const noexcept {
  return impl_->bosId;
}

std::optional<std::int64_t> TextTokenizer::eosTokenId() const noexcept {
  return impl_->eosId;
}

std::int64_t TextTokenizer::padTokenId() const noexcept {
  return impl_->padId;
}

std::int64_t TextTokenizer::unkTokenId() const noexcept {
  return impl_->unkId;
}

TokenizedText TextTokenizer::encode(std::string_view text,
                                    std::size_t maxLength,
                                    bool padToMaxLength) const {
  return impl_->encode(text, maxLength, padToMaxLength);
}

}  // namespace tagger::inference
