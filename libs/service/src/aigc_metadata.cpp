#include "tagger/service/aigc_metadata.hpp"

#include <json/json.h>
#include <zlib.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "tagger/core/portable_path.hpp"

namespace tagger::service {
namespace {

constexpr std::size_t kMaxChunkPayloadBytes = 8 * 1024 * 1024;
constexpr std::size_t kMaxInflatedBytes = 8 * 1024 * 1024;
constexpr std::size_t kMaxStoredPromptBytes = 64 * 1024;
constexpr std::size_t kMaxStoredRawJsonBytes = 256 * 1024;
constexpr std::size_t kMaxScanFileBytes = 64 * 1024 * 1024;

std::string trimCopy(std::string_view value) {
  std::size_t start = 0;
  while (start < value.size() &&
         std::isspace(static_cast<unsigned char>(value[start]))) {
    ++start;
  }
  std::size_t end = value.size();
  while (end > start &&
         std::isspace(static_cast<unsigned char>(value[end - 1]))) {
    --end;
  }
  return std::string(value.substr(start, end - start));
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

std::string clampString(std::string value, std::size_t maxBytes) {
  if (value.size() <= maxBytes) return value;
  value.resize(maxBytes);
  // Avoid splitting a multi-byte UTF-8 sequence at the truncation boundary.
  while (!value.empty() &&
         (static_cast<unsigned char>(value.back()) & 0xc0U) == 0x80U) {
    value.pop_back();
  }
  if (!value.empty() &&
      (static_cast<unsigned char>(value.back()) & 0x80U) != 0) {
    value.pop_back();
  }
  return value;
}

std::uint16_t readBe16(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8U) |
                                    static_cast<std::uint16_t>(p[1]));
}

std::uint32_t readBe32(const std::uint8_t* p) noexcept {
  return (static_cast<std::uint32_t>(p[0]) << 24U) |
         (static_cast<std::uint32_t>(p[1]) << 16U) |
         (static_cast<std::uint32_t>(p[2]) << 8U) |
         static_cast<std::uint32_t>(p[3]);
}

std::uint16_t readLe16(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[0]) |
                                    (static_cast<std::uint16_t>(p[1]) << 8U));
}

std::uint32_t readLe32(const std::uint8_t* p) noexcept {
  return static_cast<std::uint32_t>(p[0]) |
         (static_cast<std::uint32_t>(p[1]) << 8U) |
         (static_cast<std::uint32_t>(p[2]) << 16U) |
         (static_cast<std::uint32_t>(p[3]) << 24U);
}

std::optional<std::string> inflateZlib(const std::uint8_t* data,
                                       std::size_t size) {
  if (size == 0 || size > kMaxChunkPayloadBytes) return std::nullopt;
  z_stream stream{};
  stream.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(data));
  stream.avail_in = static_cast<uInt>(size);
  if (inflateInit(&stream) != Z_OK) return std::nullopt;

  std::string out;
  std::array<std::uint8_t, 16384> buffer{};
  int status = Z_OK;
  while (status == Z_OK) {
    stream.next_out = reinterpret_cast<Bytef*>(buffer.data());
    stream.avail_out = static_cast<uInt>(buffer.size());
    status = inflate(&stream, Z_NO_FLUSH);
    if (status != Z_OK && status != Z_STREAM_END) {
      inflateEnd(&stream);
      return std::nullopt;
    }
    const std::size_t produced = buffer.size() - stream.avail_out;
    if (out.size() + produced > kMaxInflatedBytes) {
      inflateEnd(&stream);
      return std::nullopt;
    }
    out.append(reinterpret_cast<const char*>(buffer.data()), produced);
  }
  inflateEnd(&stream);
  return out;
}

std::string utf16ToUtf8(const std::uint8_t* data, std::size_t size,
                        bool bigEndian) {
  std::string out;
  out.reserve(size);
  std::size_t pos = 0;
  while (pos + 1 < size) {
    const std::uint16_t unit =
        bigEndian ? readBe16(data + pos) : readLe16(data + pos);
    pos += 2;
    if (unit == 0) break;
    std::uint32_t cp = unit;
    if (unit >= 0xD800 && unit <= 0xDBFF && pos + 1 < size) {
      const std::uint16_t low =
          bigEndian ? readBe16(data + pos) : readLe16(data + pos);
      if (low >= 0xDC00 && low <= 0xDFFF) {
        pos += 2;
        cp = 0x10000U + ((static_cast<std::uint32_t>(unit - 0xD800) << 10U) |
                         static_cast<std::uint32_t>(low - 0xDC00));
      }
    }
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
  return out;
}

std::string decodeExifUserComment(const std::uint8_t* data, std::size_t size,
                                  bool tiffBigEndian) {
  if (size == 0) return {};
  if (size >= 8) {
    const std::string_view prefix(reinterpret_cast<const char*>(data), 8);
    if (prefix.substr(0, 5) == "ASCII") {
      std::size_t len = size - 8;
      while (len > 0 && data[8 + len - 1] == 0) --len;
      return std::string(reinterpret_cast<const char*>(data + 8), len);
    }
    if (prefix.substr(0, 7) == "UNICODE") {
      const std::uint8_t* payload = data + 8;
      const std::size_t payloadSize = size - 8;
      // Detect BOM or UTF-16BE vs UTF-16LE heuristic (many A1111 writers emit UTF-16BE
      // regardless of TIFF endianness; check zero-byte cadence).
      if (payloadSize >= 2 && payload[0] == 0xFE && payload[1] == 0xFF) {
        return utf16ToUtf8(payload + 2, payloadSize - 2, true);
      }
      if (payloadSize >= 2 && payload[0] == 0xFF && payload[1] == 0xFE) {
        return utf16ToUtf8(payload + 2, payloadSize - 2, false);
      }
      std::size_t evenZeros = 0;
      std::size_t oddZeros = 0;
      const std::size_t sample = std::min<std::size_t>(payloadSize, 64);
      for (std::size_t i = 0; i + 1 < sample; i += 2) {
        if (payload[i] == 0 && payload[i + 1] != 0) ++evenZeros;
        if (payload[i] != 0 && payload[i + 1] == 0) ++oddZeros;
      }
      bool bigEndian = tiffBigEndian;
      if (evenZeros > oddZeros) bigEndian = true;
      else if (oddZeros > evenZeros) bigEndian = false;
      return utf16ToUtf8(payload, payloadSize, bigEndian);
    }
  }
  std::size_t len = size;
  while (len > 0 && data[len - 1] == 0) --len;
  return std::string(reinterpret_cast<const char*>(data), len);
}

std::optional<std::string> extractTiffUserComment(const std::uint8_t* tiff,
                                                  std::size_t size) {
  if (size < 8) return std::nullopt;
  bool bigEndian = false;
  if (tiff[0] == 'M' && tiff[1] == 'M') {
    bigEndian = true;
  } else if (tiff[0] == 'I' && tiff[1] == 'I') {
    bigEndian = false;
  } else {
    return std::nullopt;
  }
  const auto r16 = [bigEndian](const std::uint8_t* p) {
    return bigEndian ? readBe16(p) : readLe16(p);
  };
  const auto r32 = [bigEndian](const std::uint8_t* p) {
    return bigEndian ? readBe32(p) : readLe32(p);
  };
  if (r16(tiff + 2) != 42) return std::nullopt;
  const std::uint32_t ifd0Offset = r32(tiff + 4);

  auto scanIfd = [&](std::uint32_t offset, std::uint16_t wantedTag,
                     std::uint32_t& outCount,
                     std::uint32_t& outValueOrOffset) -> bool {
    if (offset + 2 > size) return false;
    const std::uint16_t count = r16(tiff + offset);
    std::size_t pos = offset + 2;
    for (std::uint16_t i = 0; i < count; ++i) {
      if (pos + 12 > size) return false;
      const std::uint16_t tag = r16(tiff + pos);
      const std::uint32_t valueCount = r32(tiff + pos + 4);
      const std::uint32_t valueOffset = r32(tiff + pos + 8);
      if (tag == wantedTag) {
        outCount = valueCount;
        outValueOrOffset = valueOffset;
        return true;
      }
      pos += 12;
    }
    return false;
  };

  std::uint32_t exifCount = 0;
  std::uint32_t exifOffset = 0;
  if (!scanIfd(ifd0Offset, 0x8769, exifCount, exifOffset)) {
    return std::nullopt;
  }
  std::uint32_t commentCount = 0;
  std::uint32_t commentOffset = 0;
  if (!scanIfd(exifOffset, 0x9286, commentCount, commentOffset)) {
    return std::nullopt;
  }
  if (commentCount == 0 || commentCount > kMaxChunkPayloadBytes) {
    return std::nullopt;
  }
  if (commentCount <= 4) return std::nullopt;
  if (static_cast<std::size_t>(commentOffset) + commentCount > size) {
    return std::nullopt;
  }
  std::string decoded =
      decodeExifUserComment(tiff + commentOffset, commentCount, bigEndian);
  if (decoded.empty()) return std::nullopt;
  return decoded;
}

bool parseJsonLoose(std::string_view text, Json::Value& out) {
  Json::CharReaderBuilder builder;
  builder["collectComments"] = false;
  std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  std::string errors;
  return reader->parse(text.data(), text.data() + text.size(), &out, &errors);
}

std::string serializeJsonCompact(const Json::Value& value) {
  Json::StreamWriterBuilder builder;
  builder["indentation"] = "";
  builder["commentStyle"] = "None";
  return Json::writeString(builder, value);
}

std::optional<int> parseOptionalInt(std::string_view text) {
  const std::string trimmed = trimCopy(text);
  if (trimmed.empty()) return std::nullopt;
  try {
    std::size_t consumed = 0;
    const int value = std::stoi(trimmed, &consumed);
    if (consumed == 0 || value < 0) return std::nullopt;
    return value;
  } catch (const std::exception&) {
    return std::nullopt;
  }
}

std::optional<double> parseOptionalDouble(std::string_view text) {
  const std::string trimmed = trimCopy(text);
  if (trimmed.empty()) return std::nullopt;
  try {
    std::size_t consumed = 0;
    const double value = std::stod(trimmed, &consumed);
    if (consumed == 0 || !std::isfinite(value) || value < 0.0) {
      return std::nullopt;
    }
    return value;
  } catch (const std::exception&) {
    return std::nullopt;
  }
}

void parseA1111KeyValues(std::string_view line,
                         std::unordered_map<std::string, std::string>& kv) {
  std::size_t i = 0;
  const std::size_t n = line.size();
  while (i < n) {
    while (i < n && (line[i] == ' ' || line[i] == ',' || line[i] == '\t' ||
                     line[i] == '\r' || line[i] == '\n')) {
      ++i;
    }
    if (i >= n) break;
    const std::size_t keyStart = i;
    while (i < n && line[i] != ':' && line[i] != ',') ++i;
    if (i >= n || line[i] != ':') break;
    const std::string key = asciiLower(trimCopy(line.substr(keyStart, i - keyStart)));
    ++i;  // skip ':'
    while (i < n && (line[i] == ' ' || line[i] == '\t')) ++i;
    std::string value;
    if (i < n && line[i] == '"') {
      ++i;
      while (i < n) {
        if (line[i] == '\\' && i + 1 < n) {
          value.push_back(line[i + 1]);
          i += 2;
        } else if (line[i] == '"') {
          ++i;
          break;
        } else {
          value.push_back(line[i++]);
        }
      }
      while (i < n && line[i] != ',') ++i;
    } else if (i < n && (line[i] == '{' || line[i] == '[')) {
      const char open = line[i];
      const char close = (open == '{') ? '}' : ']';
      int depth = 0;
      bool inQuote = false;
      const std::size_t valStart = i;
      while (i < n) {
        const char ch = line[i++];
        if (ch == '"' && (i < 2 || line[i - 2] != '\\')) inQuote = !inQuote;
        if (!inQuote) {
          if (ch == open) ++depth;
          else if (ch == close) {
            --depth;
            if (depth == 0) break;
          }
        }
      }
      value = trimCopy(line.substr(valStart, i - valStart));
    } else {
      const std::size_t valStart = i;
      while (i < n && line[i] != ',') ++i;
      value = trimCopy(line.substr(valStart, i - valStart));
    }
    if (!key.empty() && !value.empty()) {
      kv.emplace(key, std::move(value));
    }
  }
}

std::string collectComfyText(const Json::Value& root,
                             const Json::Value& inputValue,
                             std::unordered_set<std::string>& visited) {
  if (inputValue.isString()) {
    return trimCopy(inputValue.asString());
  }
  if (!inputValue.isArray() || inputValue.empty() || !inputValue[0].isString()) {
    return {};
  }
  const std::string nodeId = inputValue[0].asString();
  if (!visited.insert(nodeId).second) return {};
  if (!root.isMember(nodeId) || !root[nodeId].isObject()) return {};
  const Json::Value& node = root[nodeId];
  const std::string classType =
      node.isMember("class_type") && node["class_type"].isString()
          ? node["class_type"].asString()
          : std::string{};
  const Json::Value& inputs = node["inputs"];
  if (!inputs.isObject()) return {};

  for (const char* textKey :
       {"text", "text_g", "text_l", "prompt", "string", "value"}) {
    if (inputs.isMember(textKey)) {
      std::string found = collectComfyText(root, inputs[textKey], visited);
      if (!found.empty()) return found;
    }
  }
  // Follow conditioning / passthrough nodes (ConditioningCombine, FluxGuidance, etc.)
  for (const char* linkKey :
       {"conditioning", "conditioning_1", "conditioning_to", "positive", "negative"}) {
    if (inputs.isMember(linkKey)) {
      std::string found = collectComfyText(root, inputs[linkKey], visited);
      if (!found.empty()) return found;
    }
  }
  (void)classType;
  return {};
}

std::optional<catalog::ImageGenerationMetadata> tryClassifySingleText(
    std::string_view text, std::string_view imageUuid, std::int64_t updatedAt) {
  const std::string trimmed = trimCopy(text);
  if (trimmed.empty()) return std::nullopt;
  if (trimmed.front() == '{') {
    if (auto comfy = parseComfyUiPromptJson(trimmed, imageUuid, updatedAt)) {
      return comfy;
    }
    if (auto nai = parseNovelAiMetadata(trimmed, {}, {}, imageUuid, updatedAt)) {
      return nai;
    }
  }
  return parseA1111Parameters(trimmed, imageUuid, updatedAt);
}

std::unordered_map<std::string, std::string> readPngTextChunks(
    std::ifstream& file) {
  std::unordered_map<std::string, std::string> chunks;
  std::array<std::uint8_t, 8> sig{};
  file.read(reinterpret_cast<char*>(sig.data()), 8);
  constexpr std::array<std::uint8_t, 8> kPngSig = {
      0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
  if (file.gcount() != 8 || sig != kPngSig) return chunks;

  while (file) {
    std::array<std::uint8_t, 8> header{};
    file.read(reinterpret_cast<char*>(header.data()), 8);
    if (file.gcount() != 8) break;
    const std::uint32_t length = readBe32(header.data());
    const std::string type(reinterpret_cast<const char*>(header.data() + 4), 4);
    if (type == "IEND") break;

    if ((type == "tEXt" || type == "zTXt" || type == "iTXt") &&
        length > 0 && length <= kMaxChunkPayloadBytes) {
      std::vector<std::uint8_t> data(length);
      file.read(reinterpret_cast<char*>(data.data()),
                static_cast<std::streamsize>(length));
      if (static_cast<std::size_t>(file.gcount()) != length) break;
      file.seekg(4, std::ios::cur);  // skip CRC

      const auto nulIt = std::find(data.begin(), data.end(), 0);
      if (nulIt == data.end()) continue;
      const std::size_t keyLen = static_cast<std::size_t>(nulIt - data.begin());
      const std::string keyword(reinterpret_cast<const char*>(data.data()), keyLen);

      if (type == "tEXt") {
        const std::size_t valOffset = keyLen + 1;
        if (valOffset <= data.size()) {
          chunks[keyword] = std::string(
              reinterpret_cast<const char*>(data.data() + valOffset),
              data.size() - valOffset);
        }
      } else if (type == "zTXt") {
        if (keyLen + 2 < data.size() && data[keyLen + 1] == 0) {
          if (auto inflated = inflateZlib(data.data() + keyLen + 2,
                                          data.size() - (keyLen + 2))) {
            chunks[keyword] = std::move(*inflated);
          }
        }
      } else if (type == "iTXt") {
        if (keyLen + 3 <= data.size()) {
          const std::uint8_t compFlag = data[keyLen + 1];
          const std::uint8_t compMethod = data[keyLen + 2];
          std::size_t pos = keyLen + 3;
          // skip language tag + NUL
          while (pos < data.size() && data[pos] != 0) ++pos;
          if (pos >= data.size()) continue;
          ++pos;
          // skip translated keyword + NUL
          while (pos < data.size() && data[pos] != 0) ++pos;
          if (pos >= data.size()) continue;
          ++pos;
          if (compFlag == 0) {
            chunks[keyword] = std::string(
                reinterpret_cast<const char*>(data.data() + pos),
                data.size() - pos);
          } else if (compFlag == 1 && compMethod == 0 && pos < data.size()) {
            if (auto inflated =
                    inflateZlib(data.data() + pos, data.size() - pos)) {
              chunks[keyword] = std::move(*inflated);
            }
          }
        }
      }
    } else {
      file.seekg(static_cast<std::streamoff>(length) + 4, std::ios::cur);
      if (!file) break;
    }
  }
  return chunks;
}

std::optional<std::string> readJpegCommentOrExif(std::ifstream& file) {
  std::array<std::uint8_t, 2> soi{};
  file.read(reinterpret_cast<char*>(soi.data()), 2);
  if (file.gcount() != 2 || soi[0] != 0xFF || soi[1] != 0xD8) {
    return std::nullopt;
  }
  std::optional<std::string> fallbackComment;
  while (file) {
    int byte = file.get();
    if (byte != 0xFF) break;
    while (byte == 0xFF) byte = file.get();
    if (byte == EOF || byte == 0xDA || byte == 0xD9) break;  // SOS / EOI
    if ((byte >= 0xD0 && byte <= 0xD7) || byte == 0x01) continue;

    std::array<std::uint8_t, 2> lenBytes{};
    file.read(reinterpret_cast<char*>(lenBytes.data()), 2);
    if (file.gcount() != 2) break;
    const std::uint16_t segLen = readBe16(lenBytes.data());
    if (segLen < 2) break;
    const std::size_t payloadLen = segLen - 2;

    if (byte == 0xE1 && payloadLen > 6 && payloadLen <= kMaxChunkPayloadBytes) {
      std::vector<std::uint8_t> payload(payloadLen);
      file.read(reinterpret_cast<char*>(payload.data()),
                static_cast<std::streamsize>(payloadLen));
      if (static_cast<std::size_t>(file.gcount()) != payloadLen) break;
      if (payloadLen > 6 &&
          std::string_view(reinterpret_cast<const char*>(payload.data()), 6) ==
              std::string_view("Exif\0\0", 6)) {
        if (auto uc =
                extractTiffUserComment(payload.data() + 6, payloadLen - 6)) {
          return uc;
        }
      }
    } else if (byte == 0xFE && payloadLen > 0 &&
               payloadLen <= kMaxChunkPayloadBytes) {
      std::string comment(payloadLen, '\0');
      file.read(comment.data(), static_cast<std::streamsize>(payloadLen));
      if (static_cast<std::size_t>(file.gcount()) == payloadLen &&
          !fallbackComment) {
        fallbackComment = std::move(comment);
      }
    } else {
      file.seekg(static_cast<std::streamoff>(payloadLen), std::ios::cur);
    }
  }
  return fallbackComment;
}

std::optional<std::string> readWebpExifOrXmp(std::ifstream& file) {
  std::array<std::uint8_t, 12> hdr{};
  file.read(reinterpret_cast<char*>(hdr.data()), 12);
  if (file.gcount() != 12 ||
      std::string_view(reinterpret_cast<const char*>(hdr.data()), 4) != "RIFF" ||
      std::string_view(reinterpret_cast<const char*>(hdr.data() + 8), 4) !=
          "WEBP") {
    return std::nullopt;
  }
  while (file) {
    std::array<std::uint8_t, 8> chunkHdr{};
    file.read(reinterpret_cast<char*>(chunkHdr.data()), 8);
    if (file.gcount() != 8) break;
    const std::string fourcc(reinterpret_cast<const char*>(chunkHdr.data()), 4);
    const std::uint32_t size = readLe32(chunkHdr.data() + 4);
    const std::uint32_t padded = size + (size & 1U);
    if (fourcc == "EXIF" && size > 8 && size <= kMaxChunkPayloadBytes) {
      std::vector<std::uint8_t> payload(size);
      file.read(reinterpret_cast<char*>(payload.data()),
                static_cast<std::streamsize>(size));
      if (static_cast<std::size_t>(file.gcount()) != size) break;
      if (size & 1U) file.seekg(1, std::ios::cur);
      const std::uint8_t* tiffPtr = payload.data();
      std::size_t tiffSize = payload.size();
      if (tiffSize > 6 &&
          std::string_view(reinterpret_cast<const char*>(tiffPtr), 6) ==
              std::string_view("Exif\0\0", 6)) {
        tiffPtr += 6;
        tiffSize -= 6;
      }
      if (auto uc = extractTiffUserComment(tiffPtr, tiffSize)) {
        return uc;
      }
    } else {
      file.seekg(static_cast<std::streamoff>(padded), std::ios::cur);
      if (!file) break;
    }
  }
  return std::nullopt;
}

}  // namespace

std::optional<catalog::ImageGenerationMetadata> parseA1111Parameters(
    std::string_view parametersText, std::string_view imageUuid,
    std::int64_t updatedAt) {
  const std::string text = trimCopy(parametersText);
  if (text.empty()) return std::nullopt;

  // Locate the trailing parameter key-value line (typically starts with "Steps: ").
  const std::size_t stepsPos = text.rfind("\nSteps:");
  std::size_t paramsStart = std::string::npos;
  if (stepsPos != std::string::npos) {
    paramsStart = stepsPos + 1;
  } else if (text.rfind("Steps:", 0) == 0) {
    paramsStart = 0;
  } else {
    // Also accept single-line or sampler-led A1111 blocks containing "Sampler:" and "Seed:".
    const std::size_t samplerPos = text.rfind("Sampler:");
    const std::size_t seedPos = text.rfind("Seed:");
    if (samplerPos == std::string::npos || seedPos == std::string::npos) {
      return std::nullopt;
    }
    const std::size_t lineStart = text.rfind('\n', samplerPos);
    paramsStart = (lineStart == std::string::npos) ? 0 : lineStart + 1;
  }

  const std::string_view promptsBlock =
      std::string_view(text).substr(0, paramsStart);
  const std::string_view kvBlock = std::string_view(text).substr(paramsStart);

  std::unordered_map<std::string, std::string> kv;
  parseA1111KeyValues(kvBlock, kv);
  if (!kv.contains("steps") && !kv.contains("sampler") && !kv.contains("seed")) {
    return std::nullopt;
  }

  std::string positive;
  std::string negative;
  const std::string_view negMarker = "Negative prompt:";
  const std::size_t negPos = promptsBlock.find(negMarker);
  if (negPos != std::string_view::npos) {
    positive = trimCopy(promptsBlock.substr(0, negPos));
    negative = trimCopy(promptsBlock.substr(negPos + negMarker.size()));
  } else {
    positive = trimCopy(promptsBlock);
  }

  catalog::ImageGenerationMetadata meta;
  meta.imageUuid = std::string(imageUuid);
  meta.generator = "a1111";
  meta.positivePrompt = clampString(std::move(positive), kMaxStoredPromptBytes);
  meta.negativePrompt = clampString(std::move(negative), kMaxStoredPromptBytes);
  if (auto it = kv.find("model"); it != kv.end()) {
    meta.modelName = clampString(it->second, 512);
  }
  if (auto it = kv.find("sampler"); it != kv.end()) {
    meta.sampler = clampString(it->second, 256);
  }
  if (auto it = kv.find("seed"); it != kv.end()) {
    meta.seed = clampString(it->second, 128);
  }
  if (auto it = kv.find("steps"); it != kv.end()) {
    meta.steps = parseOptionalInt(it->second);
  }
  if (auto it = kv.find("cfg scale"); it != kv.end()) {
    meta.cfgScale = parseOptionalDouble(it->second);
  }

  Json::Value raw(Json::objectValue);
  raw["parameters"] = clampString(text, kMaxStoredRawJsonBytes - 64);
  meta.rawJson = clampString(serializeJsonCompact(raw), kMaxStoredRawJsonBytes);
  meta.updatedAt = updatedAt;
  return meta;
}

std::optional<catalog::ImageGenerationMetadata> parseComfyUiPromptJson(
    std::string_view promptJson, std::string_view imageUuid,
    std::int64_t updatedAt) {
  Json::Value root;
  if (!parseJsonLoose(promptJson, root) || !root.isObject() || root.empty()) {
    return std::nullopt;
  }

  // Verify this looks like a ComfyUI API prompt node graph.
  bool hasNodeObject = false;
  for (const auto& key : root.getMemberNames()) {
    const Json::Value& node = root[key];
    if (node.isObject() && node.isMember("class_type") &&
        node["class_type"].isString() && node.isMember("inputs") &&
        node["inputs"].isObject()) {
      hasNodeObject = true;
      break;
    }
  }
  if (!hasNodeObject) return std::nullopt;

  catalog::ImageGenerationMetadata meta;
  meta.imageUuid = std::string(imageUuid);
  meta.generator = "comfyui";

  std::vector<std::string> fallbackClipTexts;
  for (const auto& key : root.getMemberNames()) {
    const Json::Value& node = root[key];
    if (!node.isObject() || !node["class_type"].isString() ||
        !node["inputs"].isObject()) {
      continue;
    }
    const std::string classType = node["class_type"].asString();
    const Json::Value& inputs = node["inputs"];

    if (classType == "KSampler" || classType == "KSamplerAdvanced" ||
        classType == "SamplerCustom" || classType == "SamplerCustomAdvanced") {
      if (!meta.steps && inputs.isMember("steps") && inputs["steps"].isInt()) {
        const int v = inputs["steps"].asInt();
        if (v >= 0) meta.steps = v;
      }
      if (!meta.cfgScale && inputs.isMember("cfg") && inputs["cfg"].isNumeric()) {
        const double v = inputs["cfg"].asDouble();
        if (std::isfinite(v) && v >= 0.0) meta.cfgScale = v;
      }
      if (meta.sampler.empty() && inputs.isMember("sampler_name") &&
          inputs["sampler_name"].isString()) {
        meta.sampler = clampString(inputs["sampler_name"].asString(), 256);
      }
      if (meta.seed.empty()) {
        for (const char* seedKey : {"seed", "noise_seed"}) {
          if (!inputs.isMember(seedKey)) continue;
          if (inputs[seedKey].isInt64()) {
            meta.seed = std::to_string(inputs[seedKey].asInt64());
          } else if (inputs[seedKey].isUInt64()) {
            meta.seed = std::to_string(inputs[seedKey].asUInt64());
          } else if (inputs[seedKey].isString()) {
            meta.seed = clampString(inputs[seedKey].asString(), 128);
          }
          if (!meta.seed.empty()) break;
        }
      }
      if (meta.positivePrompt.empty() && inputs.isMember("positive")) {
        std::unordered_set<std::string> visited;
        meta.positivePrompt =
            collectComfyText(root, inputs["positive"], visited);
      }
      if (meta.negativePrompt.empty() && inputs.isMember("negative")) {
        std::unordered_set<std::string> visited;
        meta.negativePrompt =
            collectComfyText(root, inputs["negative"], visited);
      }
    } else if (classType == "BasicScheduler" || classType == "KSamplerSelect") {
      if (!meta.steps && inputs.isMember("steps") && inputs["steps"].isInt()) {
        const int v = inputs["steps"].asInt();
        if (v >= 0) meta.steps = v;
      }
      if (meta.sampler.empty() && inputs.isMember("sampler_name") &&
          inputs["sampler_name"].isString()) {
        meta.sampler = clampString(inputs["sampler_name"].asString(), 256);
      }
    } else if (classType == "RandomNoise" && meta.seed.empty()) {
      if (inputs.isMember("noise_seed") && inputs["noise_seed"].isInt64()) {
        meta.seed = std::to_string(inputs["noise_seed"].asInt64());
      } else if (inputs.isMember("noise_seed") &&
                 inputs["noise_seed"].isUInt64()) {
        meta.seed = std::to_string(inputs["noise_seed"].asUInt64());
      }
    } else if (meta.modelName.empty() &&
               (classType == "CheckpointLoaderSimple" ||
                classType == "CheckpointLoader" ||
                classType == "UNETLoader" ||
                classType == "DiffusionModelLoader")) {
      for (const char* modelKey : {"ckpt_name", "unet_name", "model_name"}) {
        if (inputs.isMember(modelKey) && inputs[modelKey].isString()) {
          meta.modelName = clampString(inputs[modelKey].asString(), 512);
          break;
        }
      }
    } else if (classType.find("CLIPTextEncode") != std::string::npos) {
      if (inputs.isMember("text") && inputs["text"].isString()) {
        const std::string t = trimCopy(inputs["text"].asString());
        if (!t.empty()) fallbackClipTexts.push_back(t);
      }
    }
  }

  if (meta.positivePrompt.empty() && !fallbackClipTexts.empty()) {
    meta.positivePrompt = fallbackClipTexts[0];
    if (meta.negativePrompt.empty() && fallbackClipTexts.size() > 1) {
      meta.negativePrompt = fallbackClipTexts[1];
    }
  }

  meta.positivePrompt =
      clampString(std::move(meta.positivePrompt), kMaxStoredPromptBytes);
  meta.negativePrompt =
      clampString(std::move(meta.negativePrompt), kMaxStoredPromptBytes);
  meta.rawJson = clampString(std::string(promptJson), kMaxStoredRawJsonBytes);
  meta.updatedAt = updatedAt;
  return meta;
}

std::optional<catalog::ImageGenerationMetadata> parseNovelAiMetadata(
    std::string_view commentJson, std::string_view description,
    std::string_view source, std::string_view imageUuid,
    std::int64_t updatedAt) {
  Json::Value root;
  if (!parseJsonLoose(commentJson, root) || !root.isObject()) {
    return std::nullopt;
  }
  const bool looksNovelAi =
      root.isMember("uc") ||
      (root.isMember("prompt") &&
       (root.isMember("steps") || root.isMember("scale") ||
        root.isMember("sampler")));
  if (!looksNovelAi) return std::nullopt;

  catalog::ImageGenerationMetadata meta;
  meta.imageUuid = std::string(imageUuid);
  meta.generator = "novelai";
  if (root.isMember("prompt") && root["prompt"].isString()) {
    meta.positivePrompt = trimCopy(root["prompt"].asString());
  }
  if (meta.positivePrompt.empty() && !description.empty()) {
    meta.positivePrompt = trimCopy(description);
  }
  if (root.isMember("uc") && root["uc"].isString()) {
    meta.negativePrompt = trimCopy(root["uc"].asString());
  }
  if (!source.empty()) {
    meta.modelName = clampString(trimCopy(source), 512);
  } else if (root.isMember("model") && root["model"].isString()) {
    meta.modelName = clampString(root["model"].asString(), 512);
  }
  if (root.isMember("sampler") && root["sampler"].isString()) {
    meta.sampler = clampString(root["sampler"].asString(), 256);
  }
  if (root.isMember("seed")) {
    if (root["seed"].isInt64()) {
      meta.seed = std::to_string(root["seed"].asInt64());
    } else if (root["seed"].isUInt64()) {
      meta.seed = std::to_string(root["seed"].asUInt64());
    } else if (root["seed"].isString()) {
      meta.seed = clampString(root["seed"].asString(), 128);
    }
  }
  if (root.isMember("steps") && root["steps"].isInt()) {
    const int v = root["steps"].asInt();
    if (v >= 0) meta.steps = v;
  }
  if (root.isMember("scale") && root["scale"].isNumeric()) {
    const double v = root["scale"].asDouble();
    if (std::isfinite(v) && v >= 0.0) meta.cfgScale = v;
  }
  meta.positivePrompt =
      clampString(std::move(meta.positivePrompt), kMaxStoredPromptBytes);
  meta.negativePrompt =
      clampString(std::move(meta.negativePrompt), kMaxStoredPromptBytes);
  meta.rawJson = clampString(std::string(commentJson), kMaxStoredRawJsonBytes);
  meta.updatedAt = updatedAt;
  return meta;
}

std::optional<catalog::ImageGenerationMetadata> extractAigcMetadataFromFile(
    const std::filesystem::path& filePath, std::string_view imageUuid,
    std::int64_t updatedAt) {
  std::error_code ec;
  const auto ioPath = core::pathForFilesystem(filePath);
  const auto fileSize = std::filesystem::file_size(ioPath, ec);
  if (ec || fileSize < 12 || fileSize > kMaxScanFileBytes) {
    return std::nullopt;
  }

  std::ifstream file(ioPath, std::ios::binary);
  if (!file) return std::nullopt;

  std::array<std::uint8_t, 12> magic{};
  file.read(reinterpret_cast<char*>(magic.data()), 12);
  if (file.gcount() < 12) return std::nullopt;
  file.seekg(0, std::ios::beg);

  // 1. PNG
  if (magic[0] == 0x89 && magic[1] == 'P' && magic[2] == 'N' &&
      magic[3] == 'G') {
    const auto chunks = readPngTextChunks(file);
    if (chunks.empty()) return std::nullopt;

    // NovelAI check
    auto softwareIt = chunks.find("Software");
    auto commentIt = chunks.find("Comment");
    if (commentIt != chunks.end()) {
      const bool isNaiSoftware =
          softwareIt != chunks.end() &&
          asciiLower(softwareIt->second).find("novelai") != std::string::npos;
      const auto descIt = chunks.find("Description");
      const auto srcIt = chunks.find("Source");
      if (isNaiSoftware || commentIt->second.find("\"uc\"") != std::string::npos) {
        if (auto nai = parseNovelAiMetadata(
                commentIt->second,
                descIt != chunks.end() ? std::string_view(descIt->second)
                                       : std::string_view{},
                srcIt != chunks.end() ? std::string_view(srcIt->second)
                                      : std::string_view{},
                imageUuid, updatedAt)) {
          return nai;
        }
      }
    }

    // ComfyUI check
    if (auto promptIt = chunks.find("prompt"); promptIt != chunks.end()) {
      if (auto comfy =
              parseComfyUiPromptJson(promptIt->second, imageUuid, updatedAt)) {
        return comfy;
      }
    }

    // A1111 / Forge check
    if (auto paramsIt = chunks.find("parameters"); paramsIt != chunks.end()) {
      if (auto a1111 =
              parseA1111Parameters(paramsIt->second, imageUuid, updatedAt)) {
        return a1111;
      }
    }
    return std::nullopt;
  }

  // 2. JPEG
  if (magic[0] == 0xFF && magic[1] == 0xD8) {
    if (auto comment = readJpegCommentOrExif(file)) {
      return tryClassifySingleText(*comment, imageUuid, updatedAt);
    }
    return std::nullopt;
  }

  // 3. WebP
  if (magic[0] == 'R' && magic[1] == 'I' && magic[2] == 'F' &&
      magic[3] == 'F' && magic[8] == 'W' && magic[9] == 'E' &&
      magic[10] == 'B' && magic[11] == 'P') {
    if (auto comment = readWebpExifOrXmp(file)) {
      return tryClassifySingleText(*comment, imageUuid, updatedAt);
    }
    return std::nullopt;
  }

  return std::nullopt;
}

}  // namespace tagger::service
