#pragma once

#include "tagger/catalog/catalog_database.hpp"
#include "tagger/inference/image_decoder.hpp"

namespace tagger::service {

void applyImageColorAnalysis(const inference::DecodedImage& decoded,
                             catalog::NewImageAsset& image);

}  // namespace tagger::service
