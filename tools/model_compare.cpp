#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include "tagger/inference/image_decoder.hpp"
#include "tagger/inference/image_pipeline.hpp"
#include "tagger/inference/onnx_engine.hpp"
#include "tagger/inference/tag_vocabulary.hpp"
#ifdef TAGGER_MODEL_COMPARE_TENSORRT
#include "tagger/inference/tensorrt_engine.hpp"
#endif

namespace {

namespace fs = std::filesystem;
using StrList = std::vector<std::string>;

struct ComparedPrediction {
  tagger::inference::TagIndex tagIndex;
  std::uint8_t category;
  float confidence;
};
using ComparedImage = std::vector<ComparedPrediction>;
using ComparedBatch = std::vector<ComparedImage>;

struct RunResult {
  ComparedBatch predictions;
  double loadMs = 0.0;
  double inferenceMs = 0.0;
};

struct BatchConsistencyMetrics {
  double mae = 0.0;
  double maxError = 0.0;
  size_t thresholdDisagreements = 0;
};

struct SelectionMetrics {
  size_t truePositive = 0;
  size_t falsePositive = 0;
  size_t falseNegative = 0;

  double precision() const {
    const size_t denominator = truePositive + falsePositive;
    return denominator == 0 ? 1.0 : static_cast<double>(truePositive) / denominator;
  }

  double recall() const {
    const size_t denominator = truePositive + falseNegative;
    return denominator == 0 ? 1.0 : static_cast<double>(truePositive) / denominator;
  }

  double f1() const {
    const double p = precision();
    const double r = recall();
    return p + r == 0.0 ? 0.0 : 2.0 * p * r / (p + r);
  }

  double jaccard() const {
    const size_t denominator = truePositive + falsePositive + falseNegative;
    return denominator == 0 ? 1.0 : static_cast<double>(truePositive) / denominator;
  }
};

double milliseconds(std::chrono::steady_clock::duration duration) {
  return std::chrono::duration<double, std::milli>(duration).count();
}

std::string fileIdentity(const std::string& path) {
  const fs::path filePath(path);
  const uintmax_t size = fs::file_size(filePath);
  const auto modified = fs::last_write_time(filePath).time_since_epoch().count();
  return std::to_string(size) + ":" + std::to_string(modified);
}

std::string jsonEscape(const std::string& value) {
  std::string escaped;
  escaped.reserve(value.size() + 8);
  constexpr char hex[] = "0123456789abcdef";
  for (const unsigned char character : value) {
    switch (character) {
      case '\"':
        escaped += "\\\"";
        break;
      case '\\':
        escaped += "\\\\";
        break;
      case '\b':
        escaped += "\\b";
        break;
      case '\f':
        escaped += "\\f";
        break;
      case '\n':
        escaped += "\\n";
        break;
      case '\r':
        escaped += "\\r";
        break;
      case '\t':
        escaped += "\\t";
        break;
      default:
        if (character < 0x20) {
          escaped += "\\u00";
          escaped += hex[character >> 4];
          escaped += hex[character & 0x0f];
        } else {
          escaped += static_cast<char>(character);
        }
    }
  }
  return escaped;
}

ComparedBatch buildComparedBatch(const tagger::inference::BatchConfidences& confidences,
                                 const tagger::inference::TagVocabulary& vocabulary) {
  ComparedBatch predictions(confidences.size());
  for (size_t image = 0; image < confidences.size(); ++image) {
    predictions[image].reserve(vocabulary.size());
    for (size_t tagIndex = 0; tagIndex < confidences[image].size(); ++tagIndex) {
      const auto& tag = vocabulary.at(static_cast<tagger::inference::TagIndex>(tagIndex));
      predictions[image].push_back(
          {static_cast<tagger::inference::TagIndex>(tagIndex), tag.category,
           confidences[image][tagIndex]});
    }
  }
  return predictions;
}

RunResult runOnnxModel(const std::string& modelPath, const std::string& tagsPath,
                       const StrList& images, tagger::inference::OnnxExecutionProvider provider,
                       int threads, int warmup, int repeat, bool oneImageAtATime) {
  using namespace tagger::inference;
  const auto loadStart = std::chrono::steady_clock::now();
  OnnxEngineOptions options;
  options.modelId = fs::path(modelPath).stem().string();
  options.revision = "compare-direct-v1";
  options.maximumBatchSize = std::max<size_t>(1, images.size());
  options.intraOpThreads = threads;
  options.provider = provider;
  OnnxEngine engine(modelPath, options);
  const TagVocabulary vocabulary = TagVocabulary::loadSelectedTagsCsv(tagsPath);
  if (engine.modelInfo().outputCount != vocabulary.size()) {
    throw std::runtime_error("Model output dimension does not match the tags file");
  }
  const auto loadEnd = std::chrono::steady_clock::now();

  std::vector<fs::path> imagePaths;
  imagePaths.reserve(images.size());
  for (const std::string& path : images) imagePaths.emplace_back(path);
  const PreparedImageBatch prepared = prepareOpenCvImages(
      imagePaths, opencvImageDecoder(), engine.modelInfo().input,
      ImagePreprocessMode::legacyExact);
  const InferenceRunResult inference = runPreparedInference(
      engine, prepared, {oneImageAtATime ? 1U : images.size(), warmup, repeat});

  return {buildComparedBatch(inference.confidences, vocabulary),
          milliseconds(loadEnd - loadStart), inference.inferenceMillisecondsPerRun};
}

#ifdef TAGGER_MODEL_COMPARE_TENSORRT
RunResult runTensorRtPlan(const std::string& planPath, const std::string& tagsPath,
                          const StrList& images, int warmup, int repeat,
                          bool oneImageAtATime) {
  using namespace tagger::inference;
  const auto loadStart = std::chrono::steady_clock::now();
  TensorRtEngineOptions options;
  options.modelId = "wd-eva02-large-tagger-v3";
  options.revision = fs::path(planPath).stem().string();
  TensorRtEngine engine(planPath, std::move(options));
  const TagVocabulary vocabulary = TagVocabulary::loadSelectedTagsCsv(tagsPath);
  if (engine.modelInfo().outputCount != vocabulary.size()) {
    throw std::runtime_error("TensorRT output dimension does not match the tags file");
  }
  const auto loadEnd = std::chrono::steady_clock::now();

  std::vector<fs::path> imagePaths;
  imagePaths.reserve(images.size());
  for (const std::string& path : images) imagePaths.emplace_back(path);
  const PreparedImageBatch prepared = prepareOpenCvImages(
      imagePaths, opencvImageDecoder(), engine.modelInfo().input,
      ImagePreprocessMode::legacyExact);
  const InferenceRunResult inference = runPreparedInference(
      engine, prepared,
      {oneImageAtATime ? 1U : engine.modelInfo().maximumBatchSize, warmup, repeat});

  return {buildComparedBatch(inference.confidences, vocabulary),
          milliseconds(loadEnd - loadStart), inference.inferenceMillisecondsPerRun};
}
#endif

tagger::inference::OnnxExecutionProvider parseBackend(const std::string& value) {
  if (value == "cpu" || value == "onnxCpu") {
    return tagger::inference::OnnxExecutionProvider::cpu;
  }
  if (value == "cuda" || value == "onnxCuda") {
    return tagger::inference::OnnxExecutionProvider::cuda;
  }
  if (value == "winml" || value == "windowsMl") {
    return tagger::inference::OnnxExecutionProvider::windowsMl;
  }
  throw std::invalid_argument(
      "Unsupported backend (expected cpu, cuda, or windowsMl): " + value);
}

}  // namespace

int main(int argc, char* argv[]) {
  try {
    std::string referenceModel;
    std::string candidateModel;
    std::string candidatePlan;
    std::string tagsPath;
    std::string backendName = "cpu";
    float generalThreshold = 0.35f;
    float characterThreshold = 0.85f;
    int threads = 0;
    int warmup = 1;
    int repeat = 3;
    bool checkBatch = false;
    std::string jsonReportPath;
    StrList images;

    for (int i = 1; i < argc; ++i) {
      const std::string arg = argv[i];
      auto value = [&](const std::string& flag) -> std::string {
        if (i + 1 >= argc) {
          throw std::invalid_argument("Missing value for " + flag);
        }
        return argv[++i];
      };
      if (arg == "--reference-model") {
        referenceModel = value(arg);
      } else if (arg == "--candidate-model") {
        candidateModel = value(arg);
      } else if (arg == "--candidate-plan") {
        candidatePlan = value(arg);
      } else if (arg == "--tags") {
        tagsPath = value(arg);
      } else if (arg == "--backend") {
        backendName = value(arg);
      } else if (arg == "--general-threshold") {
        generalThreshold = std::stof(value(arg));
      } else if (arg == "--character-threshold") {
        characterThreshold = std::stof(value(arg));
      } else if (arg == "--threads") {
        threads = std::stoi(value(arg));
      } else if (arg == "--warmup") {
        warmup = std::stoi(value(arg));
      } else if (arg == "--repeat") {
        repeat = std::stoi(value(arg));
      } else if (arg == "--check-batch") {
        checkBatch = true;
      } else if (arg == "--json-report") {
        jsonReportPath = value(arg);
      } else if (arg == "--help" || arg == "-h") {
        std::cout << "Usage: " << argv[0]
                  << " --reference-model PATH (--candidate-model PATH"
#ifdef TAGGER_MODEL_COMPARE_TENSORRT
                     " | --candidate-plan PATH"
#endif
                     ") --tags PATH [--backend cpu|cuda]"
                     " [--general-threshold N] [--character-threshold N] [--threads N]"
                     " [--warmup N] [--repeat N] [--check-batch] [--json-report PATH]"
                     " IMAGE...\n";
        return 0;
      } else if (!arg.empty() && arg[0] == '-') {
        throw std::invalid_argument("Unknown option: " + arg);
      } else {
        images.push_back(arg);
      }
    }

    if (referenceModel.empty() || tagsPath.empty() || images.empty() || threads < 0 ||
        warmup < 0 || repeat < 1) {
      throw std::invalid_argument(
          "Invalid arguments; --reference-model, --tags, and at least one image are required");
    }
    if (candidateModel.empty() == candidatePlan.empty()) {
      throw std::invalid_argument(
          "Specify exactly one of --candidate-model or --candidate-plan");
    }
    const auto provider = parseBackend(backendName);

    RunResult reference =
        runOnnxModel(referenceModel, tagsPath, images, provider, threads, warmup, repeat, false);
    RunResult candidate;
    if (!candidatePlan.empty()) {
#ifdef TAGGER_MODEL_COMPARE_TENSORRT
      candidate = runTensorRtPlan(candidatePlan, tagsPath, images, warmup, repeat, false);
#else
      throw std::invalid_argument(
          "--candidate-plan requires a build with TAGGER_ENABLE_STANDALONE_TENSORRT=ON");
#endif
    } else {
      candidate =
          runOnnxModel(candidateModel, tagsPath, images, provider, threads, warmup, repeat, false);
    }

    RunResult referenceSingles;
    RunResult candidateSingles;
    if (checkBatch && images.size() > 1) {
      referenceSingles =
          runOnnxModel(referenceModel, tagsPath, images, provider, threads, warmup, repeat, true);
      if (!candidatePlan.empty()) {
#ifdef TAGGER_MODEL_COMPARE_TENSORRT
        candidateSingles = runTensorRtPlan(candidatePlan, tagsPath, images, warmup, repeat, true);
#endif
      } else {
        candidateSingles =
            runOnnxModel(candidateModel, tagsPath, images, provider, threads, warmup, repeat, true);
      }
    }

    if (reference.predictions.size() != candidate.predictions.size()) {
      throw std::runtime_error("Prediction batch sizes differ");
    }

    double absoluteError = 0.0;
    double squaredError = 0.0;
    double maxError = 0.0;
    size_t valueCount = 0;
    size_t decisionDisagreements = 0;
    size_t decisionCount = 0;
    double jaccardSum = 0.0;
    double generalAbsoluteError = 0.0;
    double characterAbsoluteError = 0.0;
    size_t generalValueCount = 0;
    size_t characterValueCount = 0;
    SelectionMetrics generalMetrics;
    SelectionMetrics characterMetrics;
    size_t ratingMatches = 0;
    double top20OverlapSum = 0.0;

    for (size_t i = 0; i < reference.predictions.size(); ++i) {
      const auto& lhs = reference.predictions[i];
      const auto& rhs = candidate.predictions[i];
      if (lhs.size() != rhs.size()) {
        throw std::runtime_error("Model output sizes differ");
      }

      size_t intersection = 0;
      size_t unionCount = 0;
      size_t referenceRating = 0;
      size_t candidateRating = 0;
      float referenceRatingScore = -1.0f;
      float candidateRatingScore = -1.0f;
      std::vector<size_t> referenceGeneralIndexes;
      std::vector<size_t> candidateGeneralIndexes;
      for (size_t j = 0; j < lhs.size(); ++j) {
        if (lhs[j].tagIndex != rhs[j].tagIndex || lhs[j].category != rhs[j].category) {
          throw std::runtime_error("Tag index or category differs between models");
        }
        const double error = std::abs(lhs[j].confidence - rhs[j].confidence);
        absoluteError += error;
        squaredError += error * error;
        maxError = std::max(maxError, error);
        ++valueCount;

        if (lhs[j].category == 9) {
          if (lhs[j].confidence > referenceRatingScore) {
            referenceRatingScore = lhs[j].confidence;
            referenceRating = j;
          }
          if (rhs[j].confidence > candidateRatingScore) {
            candidateRatingScore = rhs[j].confidence;
            candidateRating = j;
          }
          continue;
        }

        const float categoryThreshold =
            lhs[j].category == 4 ? characterThreshold : generalThreshold;
        const bool lhsSelected = lhs[j].confidence > categoryThreshold;
        const bool rhsSelected = rhs[j].confidence > categoryThreshold;
        decisionDisagreements += lhsSelected != rhsSelected;
        ++decisionCount;
        intersection += lhsSelected && rhsSelected;
        unionCount += lhsSelected || rhsSelected;

        SelectionMetrics* categoryMetrics = nullptr;
        if (lhs[j].category == 0) {
          generalAbsoluteError += error;
          ++generalValueCount;
          categoryMetrics = &generalMetrics;
          referenceGeneralIndexes.push_back(j);
          candidateGeneralIndexes.push_back(j);
        } else if (lhs[j].category == 4) {
          characterAbsoluteError += error;
          ++characterValueCount;
          categoryMetrics = &characterMetrics;
        }
        if (categoryMetrics != nullptr) {
          categoryMetrics->truePositive += lhsSelected && rhsSelected;
          categoryMetrics->falsePositive += !lhsSelected && rhsSelected;
          categoryMetrics->falseNegative += lhsSelected && !rhsSelected;
        }
      }

      jaccardSum += unionCount == 0 ? 1.0 : static_cast<double>(intersection) / unionCount;
      ratingMatches += referenceRating == candidateRating;

      const auto topByConfidence = [](std::vector<size_t>& indexes, const auto& predictions) {
        std::partial_sort(indexes.begin(), indexes.begin() + std::min<size_t>(20, indexes.size()),
                          indexes.end(), [&](size_t a, size_t b) {
                            return predictions[a].confidence > predictions[b].confidence;
                          });
        indexes.resize(std::min<size_t>(20, indexes.size()));
        std::sort(indexes.begin(), indexes.end());
      };
      topByConfidence(referenceGeneralIndexes, lhs);
      topByConfidence(candidateGeneralIndexes, rhs);
      std::vector<size_t> commonTop20;
      std::set_intersection(referenceGeneralIndexes.begin(), referenceGeneralIndexes.end(),
                            candidateGeneralIndexes.begin(), candidateGeneralIndexes.end(),
                            std::back_inserter(commonTop20));
      top20OverlapSum += static_cast<double>(commonTop20.size()) / 20.0;
    }

    const double confidenceMae = absoluteError / valueCount;
    const double confidenceRmse = std::sqrt(squaredError / valueCount);
    const double thresholdDisagreementRate =
        static_cast<double>(decisionDisagreements) / decisionCount;
    const double meanSelectedTagJaccard = jaccardSum / reference.predictions.size();
    const double generalConfidenceMae = generalAbsoluteError / generalValueCount;
    const double characterConfidenceMae = characterAbsoluteError / characterValueCount;
    const double ratingArgmaxAgreement =
        static_cast<double>(ratingMatches) / reference.predictions.size();
    const double meanGeneralTop20Overlap = top20OverlapSum / reference.predictions.size();

    const auto batchConsistency = [&](const RunResult& batchedRun, const RunResult& singleRun) {
      double batchAbsoluteError = 0.0;
      double batchMaxError = 0.0;
      size_t batchValueCount = 0;
      size_t batchDecisionDisagreements = 0;
      for (size_t i = 0; i < batchedRun.predictions.size(); ++i) {
        for (size_t j = 0; j < batchedRun.predictions[i].size(); ++j) {
          const auto& batched = batchedRun.predictions[i][j];
          const auto& single = singleRun.predictions[i][j];
          const double error = std::abs(batched.confidence - single.confidence);
          batchAbsoluteError += error;
          batchMaxError = std::max(batchMaxError, error);
          batchValueCount++;
          if (batched.category != 9) {
            const float categoryThreshold =
                batched.category == 4 ? characterThreshold : generalThreshold;
            batchDecisionDisagreements += (batched.confidence > categoryThreshold) !=
                                          (single.confidence > categoryThreshold);
          }
        }
      }
      return BatchConsistencyMetrics{batchAbsoluteError / batchValueCount, batchMaxError,
                                     batchDecisionDisagreements};
    };

    BatchConsistencyMetrics referenceBatchConsistency;
    BatchConsistencyMetrics candidateBatchConsistency;
    if (checkBatch && images.size() > 1) {
      referenceBatchConsistency = batchConsistency(reference, referenceSingles);
      candidateBatchConsistency = batchConsistency(candidate, candidateSingles);
    }

    std::cout << "Reference load: " << reference.loadMs << " ms\n"
              << "Candidate load: " << candidate.loadMs << " ms\n"
              << "Reference inference: " << reference.inferenceMs << " ms/batch, "
              << reference.inferenceMs / images.size() << " ms/image\n"
              << "Candidate inference: " << candidate.inferenceMs << " ms/batch, "
              << candidate.inferenceMs / images.size() << " ms/image\n"
              << "Speedup: " << reference.inferenceMs / candidate.inferenceMs << "x\n"
              << "Confidence MAE: " << confidenceMae << "\n"
              << "Confidence RMSE: " << confidenceRmse << "\n"
              << "Confidence max error: " << maxError << "\n"
              << "Threshold disagreements: " << decisionDisagreements << "/" << decisionCount
              << " (" << 100.0 * thresholdDisagreementRate << "%)\n"
              << "Mean selected-tag Jaccard: " << meanSelectedTagJaccard << "\n"
              << "General confidence MAE: " << generalConfidenceMae << "\n"
              << "General precision/recall/F1/Jaccard: " << generalMetrics.precision() << "/"
              << generalMetrics.recall() << "/" << generalMetrics.f1() << "/"
              << generalMetrics.jaccard() << "\n"
              << "Character confidence MAE: " << characterConfidenceMae << "\n"
              << "Character precision/recall/F1/Jaccard: " << characterMetrics.precision() << "/"
              << characterMetrics.recall() << "/" << characterMetrics.f1() << "/"
              << characterMetrics.jaccard() << "\n"
              << "Rating argmax agreement: " << ratingMatches << "/"
              << reference.predictions.size() << "\n"
              << "Mean general top-20 overlap: " << meanGeneralTop20Overlap << "\n";

    if (!jsonReportPath.empty()) {
      std::ofstream report(jsonReportPath);
      if (!report) {
        throw std::runtime_error("Cannot create JSON report: " + jsonReportPath);
      }
      const std::string& candidateArtifact =
          candidatePlan.empty() ? candidateModel : candidatePlan;
      report.precision(std::numeric_limits<double>::max_digits10);
      report << "{\n"
             << "  \"schemaVersion\": 1,\n"
             << "  \"referenceModel\": {\"path\": \"" << jsonEscape(referenceModel)
             << "\", \"identity\": \"" << fileIdentity(referenceModel) << "\"},\n"
             << "  \"candidateModel\": {\"path\": \"" << jsonEscape(candidateArtifact)
             << "\", \"identity\": \"" << fileIdentity(candidateArtifact) << "\"},\n"
             << "  \"tags\": {\"path\": \"" << jsonEscape(tagsPath)
             << "\", \"identity\": \"" << fileIdentity(tagsPath) << "\"},\n"
             << "  \"imageCount\": " << images.size() << ",\n"
             << "  \"configuration\": {\n"
             << "    \"backend\": \"" << jsonEscape(backendName) << "\",\n"
             << "    \"generalThreshold\": " << generalThreshold << ",\n"
             << "    \"characterThreshold\": " << characterThreshold << ",\n"
             << "    \"threads\": " << threads << ",\n"
             << "    \"warmup\": " << warmup << ",\n"
             << "    \"repeat\": " << repeat << ",\n"
             << "    \"checkBatch\": " << (checkBatch ? "true" : "false") << "\n"
             << "  },\n"
             << "  \"timingsMs\": {\n"
             << "    \"referenceLoad\": " << reference.loadMs << ",\n"
             << "    \"candidateLoad\": " << candidate.loadMs << ",\n"
             << "    \"referenceInferencePerBatch\": " << reference.inferenceMs << ",\n"
             << "    \"candidateInferencePerBatch\": " << candidate.inferenceMs << "\n"
             << "  },\n"
             << "  \"metrics\": {\n"
             << "    \"confidenceMae\": " << confidenceMae << ",\n"
             << "    \"confidenceRmse\": " << confidenceRmse << ",\n"
             << "    \"confidenceMaxError\": " << maxError << ",\n"
             << "    \"thresholdDisagreements\": " << decisionDisagreements << ",\n"
             << "    \"thresholdDecisionCount\": " << decisionCount << ",\n"
             << "    \"thresholdDisagreementRate\": " << thresholdDisagreementRate << ",\n"
             << "    \"meanSelectedTagJaccard\": " << meanSelectedTagJaccard << ",\n"
             << "    \"generalConfidenceMae\": " << generalConfidenceMae << ",\n"
             << "    \"generalPrecision\": " << generalMetrics.precision() << ",\n"
             << "    \"generalRecall\": " << generalMetrics.recall() << ",\n"
             << "    \"generalF1\": " << generalMetrics.f1() << ",\n"
             << "    \"generalJaccard\": " << generalMetrics.jaccard() << ",\n"
             << "    \"characterConfidenceMae\": " << characterConfidenceMae << ",\n"
             << "    \"characterPrecision\": " << characterMetrics.precision() << ",\n"
             << "    \"characterRecall\": " << characterMetrics.recall() << ",\n"
             << "    \"characterF1\": " << characterMetrics.f1() << ",\n"
             << "    \"characterJaccard\": " << characterMetrics.jaccard() << ",\n"
             << "    \"ratingArgmaxMatches\": " << ratingMatches << ",\n"
             << "    \"ratingArgmaxAgreement\": " << ratingArgmaxAgreement << ",\n"
             << "    \"meanGeneralTop20Overlap\": " << meanGeneralTop20Overlap;
      if (checkBatch && images.size() > 1) {
        report << ",\n"
               << "    \"referenceBatchMae\": " << referenceBatchConsistency.mae << ",\n"
               << "    \"referenceBatchMaxError\": " << referenceBatchConsistency.maxError
               << ",\n"
               << "    \"referenceBatchThresholdDisagreements\": "
               << referenceBatchConsistency.thresholdDisagreements << ",\n"
               << "    \"candidateBatchMae\": " << candidateBatchConsistency.mae << ",\n"
               << "    \"candidateBatchMaxError\": " << candidateBatchConsistency.maxError
               << ",\n"
               << "    \"candidateBatchThresholdDisagreements\": "
               << candidateBatchConsistency.thresholdDisagreements << "\n";
      } else {
        report << "\n";
      }
      report << "  }\n"
             << "}\n";
      if (!report) {
        throw std::runtime_error("Failed to write JSON report: " + jsonReportPath);
      }
    }

    if (checkBatch && images.size() > 1) {
      const auto printBatchConsistency = [&](const std::string& label, const RunResult& singleRun,
                                             const BatchConsistencyMetrics& metrics) {
        std::cout << label << " one-by-one inference: " << singleRun.inferenceMs << " ms, "
                  << singleRun.inferenceMs / images.size() << " ms/image\n"
                  << label << " batch-vs-single MAE: " << metrics.mae << "\n"
                  << label << " batch-vs-single max error: " << metrics.maxError << "\n"
                  << label << " batch-vs-single threshold disagreements: "
                  << metrics.thresholdDisagreements << "\n";
      };
      printBatchConsistency("Reference", referenceSingles, referenceBatchConsistency);
      printBatchConsistency("Candidate", candidateSingles, candidateBatchConsistency);
    }
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "Error: " << error.what() << '\n';
    return 1;
  }
}
