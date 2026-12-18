#include "tagger/service/aigc_metadata.hpp"

#include <json/json.h>
#include <zlib.h>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "tagger/catalog/catalog_database.hpp"
#include "tagger/core/uuid.hpp"
#include "tagger/service/local_service.hpp"

namespace {

void require(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

void appendBe32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  out.push_back(static_cast<std::uint8_t>((v >> 24U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
}

void appendPngChunk(std::vector<std::uint8_t>& out, const char type[4],
                    const std::vector<std::uint8_t>& data) {
  appendBe32(out, static_cast<std::uint32_t>(data.size()));
  out.insert(out.end(), type, type + 4);
  out.insert(out.end(), data.begin(), data.end());
  appendBe32(out, 0);  // dummy CRC (not needed for chunk walker)
}

void writePngWithTextChunks(
    const std::filesystem::path& path,
    const std::vector<std::pair<std::string, std::string>>& textChunks,
    const std::vector<std::pair<std::string, std::string>>& ztxtChunks = {}) {
  std::vector<std::uint8_t> bytes = {0x89, 0x50, 0x4E, 0x47,
                                     0x0D, 0x0A, 0x1A, 0x0A};
  // Minimal IHDR (1x1 RGB)
  std::vector<std::uint8_t> ihdr = {0, 0, 0, 1, 0, 0, 0, 1, 8, 2, 0, 0, 0};
  appendPngChunk(bytes, "IHDR", ihdr);
  for (const auto& [k, v] : textChunks) {
    std::vector<std::uint8_t> payload(k.begin(), k.end());
    payload.push_back(0);
    payload.insert(payload.end(), v.begin(), v.end());
    appendPngChunk(bytes, "tEXt", payload);
  }
  for (const auto& [k, v] : ztxtChunks) {
    uLongf compBound = compressBound(static_cast<uLong>(v.size()));
    std::vector<std::uint8_t> compressed(compBound);
    require(compress2(compressed.data(), &compBound,
                      reinterpret_cast<const Bytef*>(v.data()),
                      static_cast<uLong>(v.size()),
                      Z_DEFAULT_COMPRESSION) == Z_OK,
            "zlib compress failed");
    compressed.resize(compBound);
    std::vector<std::uint8_t> payload(k.begin(), k.end());
    payload.push_back(0);
    payload.push_back(0);  // deflate compression method
    payload.insert(payload.end(), compressed.begin(), compressed.end());
    appendPngChunk(bytes, "zTXt", payload);
  }
  appendPngChunk(bytes, "IEND", {});
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
}

void writeJpegWithExifAsciiComment(const std::filesystem::path& path,
                                   const std::string& comment) {
  // Build minimal Little-Endian TIFF with IFD0 -> ExifIFD -> UserComment
  std::vector<std::uint8_t> tiff;
  auto pushLe16 = [&](std::uint16_t v) {
    tiff.push_back(static_cast<std::uint8_t>(v & 0xFFU));
    tiff.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
  };
  auto pushLe32 = [&](std::uint32_t v) {
    tiff.push_back(static_cast<std::uint8_t>(v & 0xFFU));
    tiff.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
    tiff.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
    tiff.push_back(static_cast<std::uint8_t>((v >> 24U) & 0xFFU));
  };
  tiff.push_back('I');
  tiff.push_back('I');
  pushLe16(42);
  pushLe32(8);  // IFD0 at offset 8
  // IFD0: 1 entry (0x8769 ExifIFDPointer) -> offset 26
  pushLe16(1);
  pushLe16(0x8769);
  pushLe16(4);
  pushLe32(1);
  pushLe32(26);
  pushLe32(0);  // next IFD
  // ExifIFD at offset 26: 1 entry (0x9286 UserComment) -> offset 44
  pushLe16(1);
  pushLe16(0x9286);
  pushLe16(7);
  const std::string uc = std::string("ASCII\0\0\0", 8) + comment;
  pushLe32(static_cast<std::uint32_t>(uc.size()));
  pushLe32(44);
  pushLe32(0);
  require(tiff.size() == 44, "unexpected TIFF header offset");
  tiff.insert(tiff.end(), uc.begin(), uc.end());

  std::vector<std::uint8_t> jpeg = {0xFF, 0xD8, 0xFF, 0xE1};
  const std::uint16_t segLen =
      static_cast<std::uint16_t>(2 + 6 + tiff.size());
  jpeg.push_back(static_cast<std::uint8_t>((segLen >> 8U) & 0xFFU));
  jpeg.push_back(static_cast<std::uint8_t>(segLen & 0xFFU));
  const char exifHdr[6] = {'E', 'x', 'i', 'f', '\0', '\0'};
  jpeg.insert(jpeg.end(), exifHdr, exifHdr + 6);
  jpeg.insert(jpeg.end(), tiff.begin(), tiff.end());
  jpeg.push_back(0xFF);
  jpeg.push_back(0xD9);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char*>(jpeg.data()),
            static_cast<std::streamsize>(jpeg.size()));
}

Json::Value parseJson(std::string_view text) {
  Json::CharReaderBuilder builder;
  std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  Json::Value value;
  std::string errors;
  require(reader->parse(text.data(), text.data() + text.size(), &value, &errors),
          "JSON parse failed");
  return value;
}

}  // namespace

int main() {
  namespace fs = std::filesystem;
  const fs::path root =
      fs::temp_directory_path() / ("alice-aigc-test-" + tagger::core::generateUuidV7());
  fs::create_directories(root);
  try {
    const std::string imgA = tagger::core::generateUuidV7();
    const std::string imgB = tagger::core::generateUuidV7();
    const std::string imgC = tagger::core::generateUuidV7();
    const std::string imgD = tagger::core::generateUuidV7();

    // 1. A1111 / Forge PNG tEXt
    const fs::path a1111Png = root / "a1111.png";
    const std::string a1111Params =
        "1girl, starlight kimono, masterpiece\n"
        "Negative prompt: lowres, bad anatomy\n"
        "Steps: 28, Sampler: DPM++ 2M Karras, CFG scale: 6.5, Seed: 123456789, "
        "Size: 832x1216, Model: illustriousXL_v01";
    writePngWithTextChunks(a1111Png, {{"parameters", a1111Params}});
    const auto parsedA1111 =
        tagger::service::extractAigcMetadataFromFile(a1111Png, imgA, 100);
    require(parsedA1111.has_value(), "A1111 PNG extraction failed");
    require(parsedA1111->generator == "a1111", "wrong generator for A1111");
    require(parsedA1111->positivePrompt == "1girl, starlight kimono, masterpiece",
            "wrong positive prompt for A1111");
    require(parsedA1111->negativePrompt == "lowres, bad anatomy",
            "wrong negative prompt for A1111");
    require(parsedA1111->modelName == "illustriousXL_v01", "wrong model for A1111");
    require(parsedA1111->sampler == "DPM++ 2M Karras", "wrong sampler for A1111");
    require(parsedA1111->seed == "123456789", "wrong seed for A1111");
    require(parsedA1111->steps == 28, "wrong steps for A1111");
    require(parsedA1111->cfgScale && std::abs(*parsedA1111->cfgScale - 6.5) < 1e-6,
            "wrong cfgScale for A1111");

    // 2. ComfyUI PNG zTXt compressed prompt graph
    const fs::path comfyPng = root / "comfy.png";
    const std::string comfyPrompt = R"({
      "3": {"class_type": "KSampler", "inputs": {"seed": 998877, "steps": 30, "cfg": 7.0, "sampler_name": "euler_ancestral", "positive": ["6", 0], "negative": ["7", 0]}},
      "4": {"class_type": "CheckpointLoaderSimple", "inputs": {"ckpt_name": "animagineXL_v4.safetensors"}},
      "6": {"class_type": "CLIPTextEncode", "inputs": {"text": "cyberpunk shrine, neon rain"}},
      "7": {"class_type": "CLIPTextEncode", "inputs": {"text": "blurry, watermark"}}
    })";
    writePngWithTextChunks(comfyPng, {}, {{"prompt", comfyPrompt}});
    const auto parsedComfy =
        tagger::service::extractAigcMetadataFromFile(comfyPng, imgB, 101);
    require(parsedComfy.has_value(), "ComfyUI zTXt PNG extraction failed");
    require(parsedComfy->generator == "comfyui", "wrong generator for ComfyUI");
    require(parsedComfy->positivePrompt == "cyberpunk shrine, neon rain",
            "wrong positive prompt for ComfyUI");
    require(parsedComfy->negativePrompt == "blurry, watermark",
            "wrong negative prompt for ComfyUI");
    require(parsedComfy->modelName == "animagineXL_v4.safetensors",
            "wrong model for ComfyUI");
    require(parsedComfy->sampler == "euler_ancestral", "wrong sampler for ComfyUI");
    require(parsedComfy->seed == "998877", "wrong seed for ComfyUI");
    require(parsedComfy->steps == 30, "wrong steps for ComfyUI");

    // 3. NovelAI PNG tEXt
    const fs::path naiPng = root / "nai.png";
    writePngWithTextChunks(
        naiPng,
        {{"Software", "NovelAI"},
         {"Source", "NovelAI Diffusion V4"},
         {"Description", "aurora borealis over snowy cathedral"},
         {"Comment",
          R"({"prompt":"aurora borealis over snowy cathedral","uc":"nsfw, ugly","steps":28,"scale":5.5,"sampler":"k_euler_ancestral","seed":424242})"}});
    const auto parsedNai =
        tagger::service::extractAigcMetadataFromFile(naiPng, imgC, 102);
    require(parsedNai.has_value(), "NovelAI PNG extraction failed");
    require(parsedNai->generator == "novelai", "wrong generator for NovelAI");
    require(parsedNai->positivePrompt == "aurora borealis over snowy cathedral",
            "wrong positive prompt for NovelAI");
    require(parsedNai->negativePrompt == "nsfw, ugly",
            "wrong negative prompt for NovelAI");
    require(parsedNai->modelName == "NovelAI Diffusion V4",
            "wrong model for NovelAI");
    require(parsedNai->seed == "424242", "wrong seed for NovelAI");

    // 4. JPEG EXIF UserComment (A1111)
    const fs::path a1111Jpg = root / "a1111.jpg";
    writeJpegWithExifAsciiComment(a1111Jpg, a1111Params);
    const auto parsedJpg =
        tagger::service::extractAigcMetadataFromFile(a1111Jpg, imgD, 103);
    require(parsedJpg.has_value() && parsedJpg->generator == "a1111" &&
                parsedJpg->modelName == "illustriousXL_v01",
            "JPEG EXIF UserComment extraction failed");

    // 5. Catalog schema v10 FTS5 prompt search + generator filter + LoRA .txt sidecar round-trip
    auto db = tagger::catalog::CatalogDatabase::open(root / "catalog.sqlite3");
    require(db.schemaVersion() == 10, "expected schema v10");
    auto addAsset = [&](const std::string& imgId, const fs::path& filePath) {
      tagger::catalog::NewImageAsset a;
      a.imageUuid = imgId;
      a.assetUuid = tagger::core::generateUuidV7();
      a.providerAssetId = filePath.string();
      a.normalizedPath = filePath;
      a.displayName = filePath.filename().string();
      a.normalizedName = filePath.filename().string();
      a.importedAt = 1000;
      static_cast<void>(db.addDesktopImageAsset(a));
    };
    addAsset(imgA, a1111Png);
    addAsset(imgB, comfyPng);
    addAsset(imgC, naiPng);

    db.upsertImageGenerationMetadata(*parsedA1111);
    db.upsertImageGenerationMetadata(*parsedComfy);

    // FTS5 textQuery finds prompt text & model name
    tagger::catalog::CatalogImageQuery qPrompt;
    qPrompt.textQuery = "neon rain";
    const auto promptHits = db.queryImages(qPrompt);
    require(promptHits.items.size() == 1 && promptHits.items[0].uuid == imgB,
            "FTS5 prompt search failed for ComfyUI positive prompt");

    tagger::catalog::CatalogImageQuery qGen;
    qGen.generator = "a1111";
    const auto genHits = db.queryImages(qGen);
    require(genHits.items.size() == 1 && genHits.items[0].uuid == imgA,
            "generator filter failed");

    tagger::catalog::CatalogImageQuery qHasGen;
    qHasGen.hasGenerationMetadata = false;
    const auto noGenHits = db.queryImages(qHasGen);
    require(noGenHits.items.size() == 1 && noGenHits.items[0].uuid == imgC,
            "hasGenerationMetadata=false filter failed");

    // Service RPC: refresh NovelAI metadata on disk + LoRA sidecar import & export
    tagger::service::LocalService service(db);
    const auto refreshed = parseJson(service.getImageGenerationMetadataJson(
        "{\"schemaVersion\":1,\"imageId\":\"" + imgC + "\",\"refresh\":true}"));
    require(refreshed["generationMetadata"]["generator"].asString() == "novelai",
            "images.generationMetadata.get refresh failed");

    // Write a LoRA .txt sidecar next to imgA, import it, then export to verify round-trip
    {
      std::ofstream cap(root / "a1111.txt", std::ios::binary | std::ios::trunc);
      cap << "1girl, (starlight kimono:1.2), watercolor style, \\(custom_trigger\\)";
    }
    const auto importResp = parseJson(service.importTagSidecarsJson(
        "{\"schemaVersion\":1,\"imageIds\":[\"" + imgA +
        "\"],\"createMissingTags\":true,\"updatedAt\":2000}"));
    require(importResp["importedImageCount"].asUInt64() == 1 &&
                importResp["createdTagCount"].asUInt64() == 4 &&
                importResp["tagAssignmentCount"].asUInt64() == 4,
            "tags.sidecar.import failed");

    fs::remove(root / "a1111.txt");
    const auto exportResp = parseJson(service.exportTagSidecarsJson(
        "{\"schemaVersion\":1,\"imageIds\":[\"" + imgA +
        "\"],\"replaceUnderscores\":true,\"prefixTags\":[\"alice_lora\"],\"overwrite\":true}"));
    require(exportResp["exportedCount"].asUInt64() == 1,
            "tags.sidecar.export failed");
    std::ifstream readBack(root / "a1111.txt");
    std::string caption((std::istreambuf_iterator<char>(readBack)),
                        std::istreambuf_iterator<char>());
    require(caption.find("alice lora") != std::string::npos &&
                caption.find("starlight kimono") != std::string::npos &&
                caption.find("watercolor style") != std::string::npos,
            "exported sidecar content mismatch");

    fs::remove_all(root);
    std::cout << "aigc_metadata_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::error_code ignored;
    fs::remove_all(root, ignored);
    std::cerr << "aigc_metadata_test failed: " << error.what() << '\n';
    return 1;
  }
}
