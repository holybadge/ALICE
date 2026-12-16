#pragma once

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace tagger::test_onnx {

inline void appendVarint(std::string& out, std::uint64_t value) {
  while (value >= 0x80) {
    out.push_back(static_cast<char>((value & 0x7FU) | 0x80U));
    value >>= 7;
  }
  out.push_back(static_cast<char>(value));
}

inline void appendTag(std::string& out, std::uint32_t field, std::uint32_t wireType) {
  appendVarint(out, (static_cast<std::uint64_t>(field) << 3) | wireType);
}

inline void appendVarintField(std::string& out, std::uint32_t field, std::uint64_t value) {
  appendTag(out, field, 0);
  appendVarint(out, value);
}

inline void appendBytesField(std::string& out, std::uint32_t field, std::string_view data) {
  appendTag(out, field, 2);
  appendVarint(out, data.size());
  out.append(data.data(), data.size());
}

inline std::string makeDimension(std::int64_t value, std::string_view param = {}) {
  std::string dim;
  if (!param.empty()) {
    appendBytesField(dim, 2, param);
  } else {
    appendVarintField(dim, 1, static_cast<std::uint64_t>(value));
  }
  return dim;
}

inline std::string makeTensorValueInfo(std::string_view name,
                                       std::int32_t elemType,
                                       std::span<const std::string> dims) {
  std::string shape;
  for (const auto& d : dims) appendBytesField(shape, 1, d);
  std::string tensorType;
  appendVarintField(tensorType, 1, static_cast<std::uint64_t>(elemType));
  appendBytesField(tensorType, 2, shape);
  std::string typeProto;
  appendBytesField(typeProto, 1, tensorType);
  std::string info;
  appendBytesField(info, 1, name);
  appendBytesField(info, 2, typeProto);
  return info;
}

inline std::string makeFloatTensor(std::string_view name,
                                   std::span<const std::int64_t> dims,
                                   std::span<const float> values) {
  std::string tensor;
  for (std::int64_t d : dims) {
    appendVarintField(tensor, 1, static_cast<std::uint64_t>(d));
  }
  appendVarintField(tensor, 2, 1);  // TensorProto::FLOAT
  appendBytesField(tensor, 8, name);
  std::string raw(values.size() * sizeof(float), '\0');
  std::memcpy(raw.data(), values.data(), raw.size());
  appendBytesField(tensor, 9, raw);
  return tensor;
}

inline std::string makeAttrInt(std::string_view name, std::int64_t value) {
  std::string attr;
  appendBytesField(attr, 1, name);
  appendVarintField(attr, 3, static_cast<std::uint64_t>(value));
  appendVarintField(attr, 20, 2);  // AttributeProto::INT
  return attr;
}

inline std::string makeAttrInts(std::string_view name, std::span<const std::int64_t> values) {
  std::string attr;
  appendBytesField(attr, 1, name);
  for (std::int64_t v : values) {
    appendVarintField(attr, 8, static_cast<std::uint64_t>(v));
  }
  appendVarintField(attr, 20, 7);  // AttributeProto::INTS
  return attr;
}

inline std::string makeNode(std::string_view opType,
                            std::span<const std::string_view> inputs,
                            std::span<const std::string_view> outputs,
                            std::span<const std::string> attrs = {}) {
  std::string node;
  for (auto in : inputs) appendBytesField(node, 1, in);
  for (auto out : outputs) appendBytesField(node, 2, out);
  appendBytesField(node, 4, opType);
  for (const auto& a : attrs) appendBytesField(node, 5, a);
  return node;
}

inline std::string wrapModel(const std::string& graph, std::int64_t opset = 13) {
  std::string opsetProto;
  appendBytesField(opsetProto, 1, "");
  appendVarintField(opsetProto, 2, static_cast<std::uint64_t>(opset));

  std::string model;
  appendVarintField(model, 1, 7);  // IR version 7
  appendBytesField(model, 7, graph);
  appendBytesField(model, 8, opsetProto);
  return model;
}

inline void writeBinaryFile(const std::filesystem::path& path, std::string_view bytes) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    throw std::runtime_error("failed to create synthetic ONNX file: " + path.string());
  }
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  if (!out) {
    throw std::runtime_error("failed to write synthetic ONNX file: " + path.string());
  }
}

// Writes a real opset-13 vision embedding ONNX model:
//   pixel_values [batch, 3, 4, 4] FP32 -> ReduceMean(axes=[2,3]) -> MatMul([3,4]) -> image_embeds [batch, 4] FP32.
inline void writeSyntheticVisionModel(const std::filesystem::path& path, bool symbolicNchw = false) {
  const std::vector<std::int64_t> axes{2, 3};
  const std::vector<std::string> rmAttrs{
      makeAttrInts("axes", axes),
      makeAttrInt("keepdims", 0),
  };
  const std::vector<std::string_view> rmIn{"pixel_values"};
  const std::vector<std::string_view> rmOut{"channel_means"};
  const std::string rmNode = makeNode("ReduceMean", rmIn, rmOut, rmAttrs);

  const std::vector<std::string_view> mmIn{"channel_means", "proj_weight"};
  const std::vector<std::string_view> mmOut{"image_embeds"};
  const std::string mmNode = makeNode("MatMul", mmIn, mmOut);

  // [3, 4] projection weight: preserves R, G, B channels into dims 0, 1, 2 and brightness into dim 3.
  const std::vector<std::int64_t> wDims{3, 4};
  const std::vector<float> wValues{
      1.0F, 0.0F, 0.0F, 0.25F,
      0.0F, 1.0F, 0.0F, 0.25F,
      0.0F, 0.0F, 1.0F, 0.25F,
  };
  const std::string wInit = makeFloatTensor("proj_weight", wDims, wValues);

  const std::vector<std::string> inDims{
      makeDimension(0, "batch"), makeDimension(3, symbolicNchw ? "num_channels" : ""),
      makeDimension(4, symbolicNchw ? "height" : ""), makeDimension(4, symbolicNchw ? "width" : "")};
  const std::vector<std::string> outDims{
      makeDimension(0, "batch"), makeDimension(4)};

  std::string graph;
  appendBytesField(graph, 1, rmNode);
  appendBytesField(graph, 1, mmNode);
  appendBytesField(graph, 2, "synthetic_vision_embedder");
  appendBytesField(graph, 5, wInit);
  appendBytesField(graph, 11, makeTensorValueInfo("pixel_values", 1, inDims));
  appendBytesField(graph, 12, makeTensorValueInfo("image_embeds", 1, outDims));

  writeBinaryFile(path, wrapModel(graph, 13));
}

// Writes a real opset-13 text embedding ONNX model:
//   input_ids [batch, seq] INT64 -> Gather(table[16, 4]) -> ReduceMean(axes=[1]) -> text_embeds [batch, 4] FP32.
// Token semantics (aligned with synthetic vision model):
//   id 0 (<pad>): [0, 0, 0, 0]
//   id 1 (</s>):  [0, 0, 0, 0]
//   id 2 (<unk>): [0, 0, 0, 0.1]
//   id 3 (red / CJK red):   [ 1, -1, -1, -0.25]
//   id 4 (green / CJK green): [-1,  1, -1, -0.25]
//   id 5 (blue / CJK blue):  [-1, -1,  1, -0.25]
//   id 6 (white / CJK white): [ 1,  1,  1,  0.75]
//   remaining ids: small neutral vectors
inline void writeSyntheticTextModel(const std::filesystem::path& path) {
  const std::vector<std::string> gatherAttrs{makeAttrInt("axis", 0)};
  const std::vector<std::string_view> gIn{"embed_table", "input_ids"};
  const std::vector<std::string_view> gOut{"token_embeds"};
  const std::string gNode = makeNode("Gather", gIn, gOut, gatherAttrs);

  const std::vector<std::int64_t> axes{1};
  const std::vector<std::string> rmAttrs{
      makeAttrInts("axes", axes),
      makeAttrInt("keepdims", 0),
  };
  const std::vector<std::string_view> rmIn{"token_embeds"};
  const std::vector<std::string_view> rmOut{"text_embeds"};
  const std::string rmNode = makeNode("ReduceMean", rmIn, rmOut, rmAttrs);

  const std::vector<std::int64_t> tDims{16, 4};
  std::vector<float> table(16 * 4, 0.0F);
  auto setRow = [&](std::size_t id, float a, float b, float c, float d) {
    table[id * 4 + 0] = a;
    table[id * 4 + 1] = b;
    table[id * 4 + 2] = c;
    table[id * 4 + 3] = d;
  };
  setRow(0, 0.0F, 0.0F, 0.0F, 0.0F);
  setRow(1, 0.0F, 0.0F, 0.0F, 0.0F);
  setRow(2, 0.0F, 0.0F, 0.0F, 0.1F);
  setRow(3, 1.0F, -1.0F, -1.0F, -0.25F);   // red
  setRow(4, -1.0F, 1.0F, -1.0F, -0.25F);   // green
  setRow(5, -1.0F, -1.0F, 1.0F, -0.25F);   // blue
  setRow(6, 1.0F, 1.0F, 1.0F, 0.75F);      // white
  setRow(7, 0.0F, 0.0F, 0.0F, 0.0F);       // metaspace
  setRow(8, 1.0F, -1.0F, -1.0F, -0.25F);   // CJK red (U+7EA2)
  setRow(9, -1.0F, 1.0F, -1.0F, -0.25F);   // CJK green (U+7EFF)
  setRow(10, -1.0F, -1.0F, 1.0F, -0.25F);  // CJK blue (U+84DD)
  setRow(11, 1.0F, 1.0F, 1.0F, 0.75F);     // CJK white (U+767D)
  for (std::size_t i = 12; i < 16; ++i) {
    setRow(i, 0.05F, 0.05F, 0.05F, 0.05F);
  }
  const std::string tableInit = makeFloatTensor("embed_table", tDims, table);

  const std::vector<std::string> inDims{
      makeDimension(0, "batch"), makeDimension(0, "seq")};
  const std::vector<std::string> outDims{
      makeDimension(0, "batch"), makeDimension(4)};

  std::string graph;
  appendBytesField(graph, 1, gNode);
  appendBytesField(graph, 1, rmNode);
  appendBytesField(graph, 2, "synthetic_text_embedder");
  appendBytesField(graph, 5, tableInit);
  appendBytesField(graph, 11, makeTensorValueInfo("input_ids", 7, inDims));  // INT64
  appendBytesField(graph, 12, makeTensorValueInfo("text_embeds", 1, outDims));

  writeBinaryFile(path, wrapModel(graph, 13));
}

// Writes a tiny Unigram tokenizer.json aligned with writeSyntheticTextModel.
inline void writeSyntheticUnigramTokenizer(const std::filesystem::path& path) {
  constexpr std::string_view kJson = R"json({
  "version": "1.0",
  "normalizer": {
    "type": "Sequence",
    "normalizers": [
      { "type": "Lowercase" },
      { "type": "Strip" }
    ]
  },
  "pre_tokenizer": {
    "type": "Metaspace",
    "replacement": "\u2581",
    "prepend_scheme": "always"
  },
  "added_tokens": [
    { "id": 0, "content": "<pad>", "special": true },
    { "id": 1, "content": "</s>", "special": true },
    { "id": 2, "content": "<unk>", "special": true }
  ],
  "model": {
    "type": "Unigram",
    "unk_id": 2,
    "vocab": [
      ["<pad>", 0.0],
      ["</s>", 0.0],
      ["<unk>", 0.0],
      ["\u2581red", -1.0],
      ["\u2581green", -1.0],
      ["\u2581blue", -1.0],
      ["\u2581white", -1.0],
      ["\u2581", -5.0],
      ["\u7EA2", -1.0],
      ["\u7EFF", -1.0],
      ["\u84DD", -1.0],
      ["\u767D", -1.0]
    ]
  }
})json";
  writeBinaryFile(path, kJson);
}

}  // namespace tagger::test_onnx
