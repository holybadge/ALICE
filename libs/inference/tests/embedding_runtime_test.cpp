#include "synthetic_onnx_builder.hpp"

#include "tagger/inference/embedding_engine.hpp"
#include "tagger/inference/embedding_model_registry.hpp"
#include "tagger/inference/onnx_embedding_engine.hpp"
#include "tagger/inference/opencv_image_preprocessor.hpp"
#include "tagger/inference/text_tokenizer.hpp"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void require(bool condition, const char* message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

tagger::inference::DecodedImage makeSolidImage(std::uint8_t b,
                                               std::uint8_t g,
                                               std::uint8_t r,
                                               std::uint32_t w = 8,
                                               std::uint32_t h = 8) {
  tagger::inference::DecodedImage img;
  img.width = w;
  img.height = h;
  img.pixelFormat = tagger::inference::PixelFormat::bgr8;
  img.pixels.resize(static_cast<std::size_t>(w) * h * 3);
  for (std::size_t i = 0; i < static_cast<std::size_t>(w) * h; ++i) {
    img.pixels[i * 3 + 0] = b;
    img.pixels[i * 3 + 1] = g;
    img.pixels[i * 3 + 2] = r;
  }
  return img;
}

void testTokenizers() {
  using namespace tagger::inference;

  // 1. Unigram (SigLIP / SentencePiece) with UTF-8 CJK + lowercase + metaspace + padding
  constexpr std::string_view kUnigramJson = R"json({
    "normalizer": { "type": "Lowercase" },
    "pre_tokenizer": { "type": "Metaspace", "replacement": "\u2581", "prepend_scheme": "always" },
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
        ["\u2581sunset", -1.0],
        ["\u2581beach", -1.0],
        ["\u2581", -4.0],
        ["\u5915\u9633", -1.0],
        ["\u6D77\u8FB9", -1.0],
        ["sun", -3.0],
        ["set", -3.0]
      ]
    }
  })json";

  auto unigram = TextTokenizer::loadFromJson(kUnigramJson);
  require(unigram.modelType() == TokenizerModelType::unigram, "expected Unigram model type");
  require(unigram.padTokenId() == 0, "expected padTokenId == 0");
  require(unigram.eosTokenId() && *unigram.eosTokenId() == 1, "expected eosTokenId == 1");

  const auto en = unigram.encode("Sunset Beach", 8, true);
  require(en.inputIds.size() == 8 && en.attentionMask.size() == 8, "padded Unigram size mismatch");
  require(en.inputIds[0] == 3 && en.inputIds[1] == 4 && en.inputIds[2] == 1,
          "expected [sunset, beach, eos]");
  require(en.inputIds[3] == 0 && en.attentionMask[2] == 1 && en.attentionMask[3] == 0,
          "expected trailing pad and attention mask 0");

  // UTF-8 for U+5915 U+9633 U+6D77 U+8FB9
  const auto zh = unigram.encode("\xE5\xA4\x95\xE9\x98\xB3\xE6\xB5\xB7\xE8\xBE\xB9", 8, false);
  require(zh.inputIds.size() == 4, "expected [metaspace, cjk1, cjk2, eos]");
  require(zh.inputIds[0] == 5 && zh.inputIds[1] == 6 && zh.inputIds[2] == 7 && zh.inputIds[3] == 1,
          "CJK Unigram tokenization mismatch");

  // 2. BPE (CLIP style with </w> end-of-word suffix + TemplateProcessing BOS/EOS)
  constexpr std::string_view kBpeJson = R"json({
    "normalizer": { "type": "Lowercase" },
    "added_tokens": [
      { "id": 0, "content": "<|startoftext|>", "special": true },
      { "id": 1, "content": "<|endoftext|>", "special": true }
    ],
    "post_processor": {
      "type": "TemplateProcessing",
      "single": [
        { "SpecialToken": { "id": "<|startoftext|>", "type_id": 0 } },
        { "Sequence": { "id": "A", "type_id": 0 } },
        { "SpecialToken": { "id": "<|endoftext|>", "type_id": 0 } }
      ],
      "special_tokens": {
        "<|startoftext|>": { "id": "<|startoftext|>", "ids": [0], "tokens": ["<|startoftext|>"] },
        "<|endoftext|>": { "id": "<|endoftext|>", "ids": [1], "tokens": ["<|endoftext|>"] }
      }
    },
    "model": {
      "type": "BPE",
      "end_of_word_suffix": "</w>",
      "vocab": {
        "<|startoftext|>": 0,
        "<|endoftext|>": 1,
        "c": 2, "a": 3, "t</w>": 4, "ca": 5, "cat</w>": 6
      },
      "merges": ["c a", ["ca", "t</w>"]]
    }
  })json";

  auto bpe = TextTokenizer::loadFromJson(kBpeJson);
  require(bpe.modelType() == TokenizerModelType::bpe, "expected BPE model type");
  const auto bpeOut = bpe.encode("CAT", 6, true);
  require(bpeOut.inputIds.size() == 6, "BPE padded length mismatch");
  require(bpeOut.inputIds[0] == 0 && bpeOut.inputIds[1] == 6 && bpeOut.inputIds[2] == 1,
          "BPE merge + BOS/EOS mismatch");

  // SigLIP 2 normalizes literal spaces before BPE and recognizes added tokens
  // in the input. A literal pad token still participates in attention.
  constexpr std::string_view kSiglip2Json = R"json({
    "normalizer": {"type":"Replace", "pattern":{"String":" "}, "content":"\u2581"},
    "pre_tokenizer": {"type":"Split", "pattern":{"String":" "},
                      "behavior":"MergedWithPrevious", "invert":false},
    "added_tokens": [
      {"id":0,"content":"<pad>","single_word":false,"lstrip":false,"rstrip":false,"normalized":false,"special":true},
      {"id":1,"content":"<eos>","single_word":false,"lstrip":false,"rstrip":false,"normalized":false,"special":true},
      {"id":8,"content":"\n","single_word":false,"lstrip":false,"rstrip":false,"normalized":false,"special":false}
    ],
    "post_processor": {"type":"TemplateProcessing", "single":[
      {"Sequence":{"id":"A","type_id":0}}, {"SpecialToken":{"id":"<eos>","type_id":0}}
    ], "pair":[{"Sequence":{"id":"A","type_id":0}}, {"Sequence":{"id":"B","type_id":1}}],
    "special_tokens":{"<eos>":{"id":"<eos>","ids":[1],"tokens":["<eos>"]}}},
    "model": {"type":"BPE", "byte_fallback":true, "unk_token":"<unk>",
      "vocab":{"<pad>":0,"<eos>":1,"<unk>":2,"a":3,"\u2581":4,"\u2581a":5,
               "\t":6,"\u2581\u2581":7,"\n":8,"<0xC3>":9,"<0xA9>":10},
      "merges":[["\u2581","\u2581"],["\u2581","a"]]}
  })json";
  const auto siglip = TextTokenizer::loadFromJson(kSiglip2Json);
  const auto mixed = siglip.encode(" a  a\t\n<pad>\xC3\xA9", 12, true);
  require(mixed.inputIds == std::vector<std::int64_t>{5, 7, 3, 6, 8, 0, 9, 10, 1, 0, 0, 0},
          "SigLIP 2 whitespace, added token or byte fallback mismatch");
  require(mixed.attentionMask == std::vector<std::int64_t>{1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0},
          "SigLIP 2 literal pad and padding attention mismatch");
  require(siglip.encode(" a  a", 3).inputIds == std::vector<std::int64_t>{5, 7, 1},
          "SigLIP 2 truncation must reserve space for EOS");

  // 3. WordPiece
  constexpr std::string_view kWordPieceJson = R"json({
    "normalizer": { "type": "BertNormalizer", "lowercase": true },
    "pre_tokenizer": { "type": "BertPreTokenizer" },
    "post_processor": { "type": "BertProcessing", "cls": ["[CLS]", 1], "sep": ["[SEP]", 2] },
    "model": {
      "type": "WordPiece",
      "unk_token": "[UNK]",
      "continuing_subword_prefix": "##",
      "vocab": { "[PAD]": 0, "[CLS]": 1, "[SEP]": 2, "[UNK]": 3, "play": 4, "##ing": 5, "\u732B": 6 }
    }
  })json";
  auto wp = TextTokenizer::loadFromJson(kWordPieceJson);
  require(wp.modelType() == TokenizerModelType::wordPiece, "expected WordPiece model type");
  const auto wpOut = wp.encode("Playing \xE7\x8C\xAB", 8, false);
  require(wpOut.inputIds.size() == 5 && wpOut.inputIds[0] == 1 &&
              wpOut.inputIds[1] == 4 && wpOut.inputIds[2] == 5 &&
              wpOut.inputIds[3] == 6 && wpOut.inputIds[4] == 2,
          "WordPiece CJK + subword mismatch");
}

void testPreprocessorAndSyntheticOnnxEndToEnd() {
  using namespace tagger::inference;

  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto tempRoot = std::filesystem::temp_directory_path() /
                        ("alice-embedding-runtime-test-" + std::to_string(nonce));
  const auto pkgDir = tempRoot / "embeddings" / "siglip-synth" / "v1";
  std::filesystem::create_directories(pkgDir);

  struct Cleanup {
    std::filesystem::path dir;
    ~Cleanup() {
      std::error_code ec;
      std::filesystem::remove_all(dir, ec);
    }
  } cleanup{tempRoot};

  tagger::test_onnx::writeSyntheticVisionModel(pkgDir / "vision_model.onnx");
  tagger::test_onnx::writeSyntheticTextModel(pkgDir / "text_model.onnx");
  tagger::test_onnx::writeSyntheticUnigramTokenizer(pkgDir / "tokenizer.json");

  {
    std::ofstream manifest(pkgDir / "embedding-manifest.json", std::ios::binary);
    manifest << R"json({
      "schemaVersion": 1,
      "modelId": "siglip-synth",
      "revision": "v1",
      "displayName": "Synthetic SigLIP Test",
      "dimension": 4,
      "files": {
        "visionModel": "vision_model.onnx",
        "textModel": "text_model.onnx",
        "tokenizer": "tokenizer.json"
      },
      "quantization": "fp16",
      "maxTokenLength": 8,
      "padToMaxLength": true,
      "preprocess": {
        "colorOrder": "rgb",
        "resizeMode": "stretch",
        "mean": [0.5, 0.5, 0.5],
        "std": [0.5, 0.5, 0.5],
        "rescale": 0.00392156862745098
      }
    })json";
  }

  EmbeddingRegistryDiagnostics diag;
  const auto registry = EmbeddingModelRegistry::loadIsolated(tempRoot, &diag);
  require(diag.invalidPackageCount == 0, "expected zero invalid embedding packages");
  require(registry.packages().size() == 1, "expected 1 discovered embedding package");
  const auto& pkg = registry.require("siglip-synth", "v1");
  require(pkg.supportsTextSearch(), "expected package to support text search");

  // Run real ONNX vision encoder on red, green, blue images.
  OnnxEmbeddingOptions visionOpts;
  visionOpts.modelId = pkg.manifest.modelId;
  visionOpts.revision = pkg.manifest.revision;
  visionOpts.provider = OnnxExecutionProvider::cpu;
  const auto symbolicModel = tempRoot / "symbolic.onnx";
  tagger::test_onnx::writeSyntheticVisionModel(symbolicModel, true);
  for (const auto& [modelId, size] : {std::pair{"siglip2-base-patch16-256", 256U},
                                      std::pair{"siglip2-so400m-patch14-384", 384U}}) {
    auto options = visionOpts;
    options.modelId = modelId;
    OnnxImageEmbeddingEngine engine(symbolicModel, options);
    const InputTensorSpec expected{TensorLayout::nchw, size, size, 3};
    require(engine.modelInfo().imageInput == expected, "symbolic SigLIP input mismatch");
  }
  OnnxImageEmbeddingEngine visionEngine(pkg.visionModelPath, visionOpts);
  require(visionEngine.modelInfo().dimension == 4, "vision dim mismatch");
  require(visionEngine.modelInfo().imageInput.has_value(), "vision imageInput missing");
  require(visionEngine.modelInfo().imageInput->layout == TensorLayout::nchw,
          "expected NCHW layout");

  const auto redTensor = preprocessEmbeddingImage(
      makeSolidImage(0, 0, 255), *visionEngine.modelInfo().imageInput, pkg.manifest.preprocess);
  const auto greenTensor = preprocessEmbeddingImage(
      makeSolidImage(0, 255, 0), *visionEngine.modelInfo().imageInput, pkg.manifest.preprocess);
  const auto blueTensor = preprocessEmbeddingImage(
      makeSolidImage(255, 0, 0), *visionEngine.modelInfo().imageInput, pkg.manifest.preprocess);

  // Verify RGB normalization: pure red -> R=+1, G=-1, B=-1 in NCHW planes.
  require(std::fabs(redTensor.values()[0] - 1.0F) < 1e-4F, "red plane should be +1");
  require(std::fabs(redTensor.values()[16] + 1.0F) < 1e-4F, "green plane should be -1");
  require(std::fabs(redTensor.values()[32] + 1.0F) < 1e-4F, "blue plane should be -1");

  const std::vector<TensorInput> batch{redTensor.view(), greenTensor.view(), blueTensor.view()};
  const auto imgEmbeds = visionEngine.embedImages(batch);
  require(imgEmbeds.size() == 3, "expected 3 vision embeddings");

  // Run real ONNX text encoder via TextTokenizer.
  const auto tokenizer =
      TextTokenizer::loadFromFile(*pkg.tokenizerPath, pkg.manifest.tokenizerOptions);
  OnnxEmbeddingOptions textOpts;
  textOpts.modelId = pkg.manifest.modelId;
  textOpts.revision = pkg.manifest.revision;
  textOpts.provider = OnnxExecutionProvider::cpu;
  OnnxTextEmbeddingEngine textEngine(*pkg.textModelPath, textOpts);
  require(textEngine.modelInfo().dimension == 4, "text dim mismatch");

  const auto redTok = tokenizer.encode("red", pkg.manifest.maxTokenLength, pkg.manifest.padToMaxLength);
  const auto blueTok = tokenizer.encode("blue", pkg.manifest.maxTokenLength, pkg.manifest.padToMaxLength);
  const auto cjkRedTok = tokenizer.encode("\xE7\xBA\xA2", pkg.manifest.maxTokenLength, pkg.manifest.padToMaxLength);
  const std::vector<TokenSequenceInput> textInputs{
      {redTok.inputIds, redTok.attentionMask},
      {blueTok.inputIds, blueTok.attentionMask},
      {cjkRedTok.inputIds, cjkRedTok.attentionMask},
  };
  const auto textEmbeds = textEngine.embedTexts(textInputs);
  require(textEmbeds.size() == 3, "expected 3 text embeddings");

  const float simRedToRed = dotProductFp32(textEmbeds[0], imgEmbeds[0]);
  const float simRedToBlue = dotProductFp32(textEmbeds[0], imgEmbeds[2]);
  const float simBlueToBlue = dotProductFp32(textEmbeds[1], imgEmbeds[2]);
  const float simCjkRedToRed = dotProductFp32(textEmbeds[2], imgEmbeds[0]);
  require(simRedToRed > 0.99F, "text 'red' should strongly match red image");
  require(simRedToBlue < 0.0F, "text 'red' should not match blue image");
  require(simBlueToBlue > 0.99F, "text 'blue' should strongly match blue image");
  require(simCjkRedToRed > 0.99F, "CJK text for 'red' should strongly match red image");
}

}  // namespace

int main() {
  try {
    testTokenizers();
    testPreprocessorAndSyntheticOnnxEndToEnd();
    std::cout << "embedding_runtime_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "embedding_runtime_test failed: " << error.what() << '\n';
    return 1;
  }
}
