#include "tagger/inference/inference_engine.hpp"

#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace tagger::inference;

void require(bool condition, std::string_view message) {
  if (!condition) {
    throw std::runtime_error(std::string(message));
  }
}

template <typename Exception, typename Function>
void requireThrows(Function&& function, std::string_view expectedMessage) {
  try {
    function();
  } catch (const Exception& error) {
    require(std::string_view(error.what()).find(expectedMessage) != std::string_view::npos,
            "exception did not contain the expected message");
    return;
  }
  throw std::runtime_error("expected exception was not thrown");
}

void testOwnedTensorAndValidation() {
  const InputTensorSpec spec{TensorLayout::nhwc, 2, 3, 3};
  OwnedTensorInput owned(spec, std::vector<float>(18, 0.5F));
  require(owned.values().size() == 18, "owned tensor has the wrong element count");
  validateTensorInput(owned.view(), spec);

  TensorInput wrongLayout = owned.view();
  wrongLayout.layout = TensorLayout::nchw;
  requireThrows<std::invalid_argument>(
      [&] { validateTensorInput(wrongLayout, spec); }, "layout");

  TensorInput wrongSize = owned.view();
  wrongSize.values = wrongSize.values.first(17);
  requireThrows<std::invalid_argument>(
      [&] { validateTensorInput(wrongSize, spec); }, "value count");
}

void testDimensionValidation() {
  requireThrows<std::invalid_argument>(
      [] { static_cast<void>(tensorElementCount({TensorLayout::nhwc, 0, 1, 3})); },
      "greater than zero");
  requireThrows<std::invalid_argument>(
      [] {
        static_cast<void>(tensorElementCount(
            {TensorLayout::nhwc, std::numeric_limits<std::size_t>::max(), 2, 3}));
      },
      "overflows");
}

void testModelInfoValidation() {
  ModelInfo info{"wd-eva02-large-tagger-v3", "v3", "input_1", "predictions_sigmoid",
                 {TensorLayout::nhwc, 448, 448, 3}, 10861, 8};
  validateModelInfo(info);
  info.outputCount = 0;
  requireThrows<std::invalid_argument>([&] { validateModelInfo(info); }, "output count");
}

void testInferenceInputValidation() {
  const ModelInfo info{"test-model", "v1", "input", "output",
                       {TensorLayout::nhwc, 1, 1, 3}, 2, 2};
  const OwnedTensorInput first(info.input, {0.1F, 0.2F, 0.3F});
  const OwnedTensorInput second(info.input, {0.4F, 0.5F, 0.6F});
  const std::vector<TensorInput> valid{first.view(), second.view()};
  validateInferenceInputs(valid, info);

  requireThrows<std::invalid_argument>(
      [&] { validateInferenceInputs({}, info); }, "must not be empty");
  const std::vector<TensorInput> tooMany{first.view(), second.view(), first.view()};
  requireThrows<std::invalid_argument>(
      [&] { validateInferenceInputs(tooMany, info); }, "maximum batch size");
}

void testBatchOutputValidation() {
  validateBatchConfidences({{0.1F, 0.9F}, {0.2F, 0.8F}}, 2, 2);
  requireThrows<std::runtime_error>(
      [] { validateBatchConfidences({{0.1F}}, 2, 1); }, "batch size");
  requireThrows<std::runtime_error>(
      [] { validateBatchConfidences({{0.1F}}, 1, 2); }, "output count");
  requireThrows<std::runtime_error>(
      [] { validateBatchConfidences({{std::numeric_limits<float>::quiet_NaN()}}, 1, 1); },
      "finite");
}

}  // namespace

int main() {
  try {
    testOwnedTensorAndValidation();
    testDimensionValidation();
    testModelInfoValidation();
    testInferenceInputValidation();
    testBatchOutputValidation();
    std::cout << "inference_contract_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "inference_contract_test failed: " << error.what() << '\n';
    return 1;
  }
}
