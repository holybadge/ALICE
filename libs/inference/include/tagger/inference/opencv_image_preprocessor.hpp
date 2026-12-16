#pragma once

#include "tagger/inference/embedding_model_registry.hpp"
#include "tagger/inference/image_decoder.hpp"
#include "tagger/inference/tensor.hpp"

namespace tagger::inference {

// Exact legacy OpenCV policy. This allocates a max(width,height)^2 square and
// is retained as the migration reference, not as the resource-bounded path.
[[nodiscard]] OwnedTensorInput preprocessEvaLegacyWhiteSquare(
    const DecodedImage& image, const InputTensorSpec& outputSpec);

// Memory-bounded OpenCV implementation of the EVA02 white-square/cubic policy.
// It maps output pixels into the conceptual padded square without allocating
// that source-sized square.
[[nodiscard]] OwnedTensorInput preprocessEvaWhiteSquare(
    const DecodedImage& image, const InputTensorSpec& outputSpec);

// Preprocesses a decoded image for CLIP / SigLIP / SigLIP 2 vision encoders,
// supporting both NCHW and NHWC layouts, RGB/BGR order, stretch/centerCrop/
// letterbox resizing, rescaling, and per-channel (x - mean) / std normalization.
[[nodiscard]] OwnedTensorInput preprocessEmbeddingImage(
    const DecodedImage& image,
    const InputTensorSpec& outputSpec,
    const EmbeddingImagePreprocess& preprocess = {});

}  // namespace tagger::inference
