#pragma once

#include <cstddef>
#include <span>
#include <vector>

namespace tagger::inference {

enum class TensorLayout {
  nhwc,
  nchw,
};

struct InputTensorSpec {
  TensorLayout layout = TensorLayout::nhwc;
  std::size_t height = 0;
  std::size_t width = 0;
  std::size_t channels = 0;

  friend bool operator==(const InputTensorSpec&, const InputTensorSpec&) = default;
};

struct TensorInput {
  std::span<const float> values;
  TensorLayout layout = TensorLayout::nhwc;
  std::size_t height = 0;
  std::size_t width = 0;
  std::size_t channels = 0;
};

class OwnedTensorInput {
 public:
  OwnedTensorInput(InputTensorSpec spec, std::vector<float> values);

  [[nodiscard]] const InputTensorSpec& spec() const noexcept;
  [[nodiscard]] std::span<const float> values() const noexcept;
  [[nodiscard]] TensorInput view() const noexcept;

 private:
  InputTensorSpec spec_;
  std::vector<float> values_;
};

[[nodiscard]] std::size_t tensorElementCount(const InputTensorSpec& spec);
void validateTensorInput(const TensorInput& input, const InputTensorSpec& expected);

}  // namespace tagger::inference
