#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "cli_runner.hpp"
#include "tagger/catalog/catalog_database.hpp"
#include "tagger/core/portable_path.hpp"
#include "tagger/inference/embedding_engine.hpp"
#include "tagger/inference/embedding_model_registry.hpp"
#include "tagger/inference/image_decoder.hpp"
#include "tagger/inference/model_registry.hpp"
#include "tagger/inference/onnx_embedding_engine.hpp"
#include "tagger/inference/onnx_engine.hpp"
#include "tagger/inference/opencv_image_preprocessor.hpp"
#include "tagger/inference/text_tokenizer.hpp"
#include "tagger/inference/windows_ml.hpp"
#include "tagger/service/directory_scan_worker.hpp"
#include "tagger/service/duplicate_detection_worker.hpp"
#include "tagger/service/inference_worker.hpp"
#include "tagger/service/inference_worker_supervisor.hpp"
#include "tagger/service/local_service.hpp"
#include "tagger/service/model_catalog_bootstrap.hpp"
#include "tagger/service/thumbnail_worker.hpp"
#include "tagger/service/thumbnail_cache.hpp"
#include "tagger/service/model_install_worker.hpp"
#include "tagger/transport/ndjson_rpc.hpp"

namespace {

struct StartupOptions {
  std::filesystem::path databasePath;
  std::filesystem::path rawDatabasePath;
  std::filesystem::path modelRepository;
  bool showHelp = false;
  bool showVersion = false;
  bool stdioMode = false;
  std::vector<std::string> cliArgs;
};

template <typename Character>
std::string toUtf8Option(std::basic_string_view<Character> value) {
  const auto bytes = std::filesystem::path(value).u8string();
  return std::string(bytes.begin(), bytes.end());
}

template <typename Character>
StartupOptions parseOptions(int argc, Character** argv) {
  StartupOptions options;
  options.showHelp = argc == 1;
  if (argc == 2) {
    const std::filesystem::path flag(argv[1]);
    if (flag == "--version" || flag == "-V") {
      options.showVersion = true;
      return options;
    }
  }
  for (int index = 1; index < argc; ++index) {
    const auto option = std::basic_string_view<Character>(argv[index]);
    const auto is = [&](const char* name) {
      return option == std::filesystem::path(name).native();
    };
    if (is("--help") || is("-h")) {
      if (index + 1 != argc) {
        throw std::invalid_argument("--help does not accept extra arguments");
      }
      options.showHelp = true;
      break;
    }
    if (is("--stdio")) {
      if (options.stdioMode) {
        throw std::invalid_argument("--stdio must not be repeated");
      }
      options.stdioMode = true;
      continue;
    }
    if (is("--version") || is("-V")) {
      throw std::invalid_argument("--version must be used on its own");
    }
    const auto databasePrefix = std::filesystem::path("--database=").native();
    const auto modelPrefix = std::filesystem::path("--model-repository=").native();
    const bool isDatabase = is("--database") || option.starts_with(databasePrefix);
    const bool isRepository = is("--model-repository") || option.starts_with(modelPrefix);
    if (isDatabase || isRepository) {
      auto& destination = isDatabase ? options.databasePath : options.modelRepository;
      if (!destination.empty()) {
        throw std::invalid_argument("startup option must not be repeated");
      }
      const auto& prefix = isDatabase ? databasePrefix : modelPrefix;
      std::filesystem::path path;
      if (option.starts_with(prefix)) {
        path = std::filesystem::path(option.substr(prefix.size()));
      } else {
        if (++index >= argc) {
          throw std::invalid_argument("startup option requires an absolute path");
        }
        path = std::filesystem::path(argv[index]);
      }
      if (!path.is_absolute()) {
        throw std::invalid_argument("startup paths must be absolute");
      }
      if (isDatabase) {
        options.rawDatabasePath = path;
      }
      destination = path.lexically_normal();
      continue;
    }
    if (options.stdioMode) {
      throw std::invalid_argument("--stdio does not accept CLI commands or unknown options");
    }
    // Temporarily accept the old CLI delimiter on the renamed executable.
    const bool legacyCli = is("--cli");
    const bool endOfOptions = is("--");
    if (!legacyCli && !endOfOptions &&
        option.starts_with(std::filesystem::path("-").native())) {
      throw std::invalid_argument("unknown startup option; see --help");
    }
    if (endOfOptions && index + 1 == argc) {
      throw std::invalid_argument("a CLI command is required after --");
    }
    for (int rest = index + ((legacyCli || endOfOptions) ? 1 : 0); rest < argc; ++rest) {
      options.cliArgs.push_back(
          toUtf8Option(std::basic_string_view<Character>(argv[rest])));
    }
    if (options.cliArgs.empty()) options.cliArgs.push_back("help");
    break;
  }
  return options;
}

std::int64_t unixMillisecondsNow() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::unique_ptr<tagger::service::ThumbnailCache> createThumbnailCache(
    const std::filesystem::path& databasePath) {
  const char* configured = std::getenv("TAGGER_THUMBNAIL_ENGINE");
  const std::string_view engine = configured ? configured : "opencv";
  if (engine.empty() || engine == "opencv") {
    return tagger::service::createOpenCvThumbnailCache(
        databasePath.parent_path() / "thumbnails" /
            ("v" + std::to_string(tagger::service::kThumbnailAlgorithmVersion)),
        tagger::inference::opencvImageDecoder());
  }
#if defined(TAGGER_ENABLE_VIPS_THUMBNAILS)
  if (engine == "vips") {
    return tagger::service::createVipsThumbnailCache(
        databasePath.parent_path() / "thumbnails" / "vips-v1");
  }
#else
  if (engine == "vips") {
    throw std::invalid_argument(
        "libvips thumbnail support is not enabled in this build");
  }
#endif
  throw std::invalid_argument("TAGGER_THUMBNAIL_ENGINE must be opencv or vips");
}

std::chrono::milliseconds configuredInferenceIdleTimeout() {
  const char* raw = std::getenv("TAGGER_INFERENCE_WORKER_IDLE_MS");
  if (raw == nullptr || *raw == '\0') {
    return std::chrono::milliseconds(30000);
  }
  try {
    std::size_t consumed = 0;
    const std::string text(raw);
    const long long parsed = std::stoll(text, &consumed, 10);
    if (consumed == text.size() && parsed >= 0) {
      return std::chrono::milliseconds(parsed);
    }
  } catch (const std::exception&) {
  }
  return std::chrono::milliseconds(30000);
}

bool preferInProcessInferenceWorker() {
  const char* raw = std::getenv("TAGGER_INPROCESS_INFERENCE_WORKER");
  if (raw == nullptr) return false;
  const std::string_view value(raw);
  return value == "1" || value == "true" || value == "TRUE" || value == "yes";
}

class LocalEmbeddingRuntime {
 public:
  explicit LocalEmbeddingRuntime(std::filesystem::path modelRoot)
      : modelRoot_(std::move(modelRoot)) {}

  std::vector<tagger::service::InstalledEmbeddingModelInfo> listInstalledModels() const {
    std::vector<tagger::service::InstalledEmbeddingModelInfo> result;
    try {
      const auto registry =
          tagger::inference::EmbeddingModelRegistry::loadIsolated(modelRoot_);
      result.reserve(registry.packages().size());
      for (const auto& pkg : registry.packages()) {
        tagger::service::InstalledEmbeddingModelInfo info;
        info.modelId = pkg.manifest.modelId;
        info.modelRevision = pkg.manifest.revision;
        info.displayName = pkg.manifest.displayName;
        info.dimension = pkg.manifest.dimension.value_or(0);
        info.quantization = pkg.manifest.defaultQuantization;
        info.supportsTextSearch = pkg.supportsTextSearch();
        info.supportsImageSearch = true;
        result.push_back(std::move(info));
      }
    } catch (const std::exception&) {
    }
    return result;
  }

  tagger::inference::EmbeddingVector encodeText(std::string_view modelId,
                                                std::string_view modelRevision,
                                                std::string_view text) {
    std::lock_guard lock(mutex_);
    if (!cachedText_ || cachedText_->modelId != modelId ||
        cachedText_->modelRevision != modelRevision) {
      const auto registry =
          tagger::inference::EmbeddingModelRegistry::loadIsolated(modelRoot_);
      const auto& pkg = registry.require(modelId, modelRevision);
      if (!pkg.supportsTextSearch()) {
        throw std::runtime_error(
            "selected embedding model does not include a text encoder and tokenizer");
      }
      auto tokenizer = tagger::inference::TextTokenizer::loadFromFile(
          *pkg.tokenizerPath, pkg.manifest.tokenizerOptions);
      tagger::inference::OnnxEmbeddingOptions opts;
      opts.modelId = pkg.manifest.modelId;
      opts.revision = pkg.manifest.revision;
      opts.provider = tagger::inference::OnnxExecutionProvider::cpu;
      opts.maximumBatchSize = 1;
      opts.inputName = pkg.manifest.textInputName;
      opts.attentionMaskName = pkg.manifest.textAttentionMaskName;
      opts.outputName = pkg.manifest.textOutputName;
      opts.normalizeOutput = pkg.manifest.normalizeOutput;
      auto engine = std::make_unique<tagger::inference::OnnxTextEmbeddingEngine>(
          *pkg.textModelPath, std::move(opts));
      cachedText_ = CachedTextEncoder{
          std::string(modelId),
          std::string(modelRevision),
          pkg.manifest.maxTokenLength,
          pkg.manifest.padToMaxLength,
          std::move(tokenizer),
          std::move(engine),
      };
    }

    const auto tokens = cachedText_->tokenizer.encode(
        text, cachedText_->maxTokenLength, cachedText_->padToMaxLength);
    const std::array<tagger::inference::TokenSequenceInput, 1> batch{
        tagger::inference::TokenSequenceInput{tokens.inputIds, tokens.attentionMask}};
    auto outputs = cachedText_->engine->embedTexts(batch);
    if (outputs.empty()) {
      throw std::runtime_error("text encoder returned no embedding vectors");
    }
    return std::move(outputs.front());
  }

  tagger::inference::EmbeddingVector encodeImageFile(
      std::string_view modelId,
      std::string_view modelRevision,
      const std::filesystem::path& imagePath) {
    const auto registry =
        tagger::inference::EmbeddingModelRegistry::loadIsolated(modelRoot_);
    const auto& pkg = registry.require(modelId, modelRevision);
    const auto decoded = tagger::inference::opencvImageDecoder().decodeFirstFrame(imagePath);

    tagger::inference::OnnxEmbeddingOptions opts;
    opts.modelId = pkg.manifest.modelId;
    opts.revision = pkg.manifest.revision;
    opts.provider = tagger::inference::OnnxExecutionProvider::cpu;
    opts.maximumBatchSize = 1;
    opts.inputName = pkg.manifest.visionInputName;
    opts.outputName = pkg.manifest.visionOutputName;
    opts.normalizeOutput = pkg.manifest.normalizeOutput;
    opts.fallbackImageWidth = pkg.manifest.preprocess.width;
    opts.fallbackImageHeight = pkg.manifest.preprocess.height;
    tagger::inference::OnnxImageEmbeddingEngine engine(pkg.visionModelPath, std::move(opts));
    const auto& info = engine.modelInfo();
    if (!info.imageInput) {
      throw std::runtime_error("embedding vision encoder did not expose an image input spec");
    }
    const auto tensor = tagger::inference::preprocessEmbeddingImage(
        decoded, *info.imageInput, pkg.manifest.preprocess);
    const std::array<tagger::inference::TensorInput, 1> batch{tensor.view()};
    auto outputs = engine.embedImages(batch);
    if (outputs.empty()) {
      throw std::runtime_error("image encoder returned no embedding vectors");
    }
    return std::move(outputs.front());
  }

 private:
  struct CachedTextEncoder {
    std::string modelId;
    std::string modelRevision;
    std::size_t maxTokenLength = 64;
    bool padToMaxLength = true;
    tagger::inference::TextTokenizer tokenizer;
    std::unique_ptr<tagger::inference::OnnxTextEmbeddingEngine> engine;
  };

  std::filesystem::path modelRoot_;
  std::mutex mutex_;
  std::optional<CachedTextEncoder> cachedText_;
};

std::filesystem::path resolveCurrentExecutablePath(
    const std::filesystem::path& argv0) {
#ifdef _WIN32
  std::wstring buffer(32768, L'\0');
  const DWORD length = ::GetModuleFileNameW(
      nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
  if (length > 0 && length < buffer.size()) {
    buffer.resize(length);
    return std::filesystem::path(buffer).lexically_normal();
  }
#elif defined(__linux__)
  std::error_code ec;
  const auto selfPath = std::filesystem::read_symlink("/proc/self/exe", ec);
  if (!ec && !selfPath.empty()) {
    return selfPath.lexically_normal();
  }
#endif
  if (!argv0.empty()) {
    std::error_code ec;
    const auto abs = std::filesystem::weakly_canonical(argv0, ec);
    if (!ec && !abs.empty()) {
      return abs.lexically_normal();
    }
    return argv0;
  }
  return {};
}

template <typename Character>
int run(int argc, Character** argv) {
#ifndef _WIN32
  std::signal(SIGPIPE, SIG_IGN);
#endif
  try {
    const StartupOptions options = parseOptions(argc, argv);
    if (options.showVersion) {
      std::cout << "alice-gallery " << ALICE_CLI_VERSION << '\n';
      return 0;
    }
    if (options.showHelp) {
      tagger::backend::printBackendHelp();
      return 0;
    }
    if (!options.stdioMode) {
      if (options.cliArgs.empty()) {
        throw std::invalid_argument("a CLI command is required; see --help (use --stdio for NDJSON)");
      }
      if (tagger::backend::tryRunAgentCliHelp(options.cliArgs)) return 0;
      tagger::backend::DoctorContext doctorContext;
      doctorContext.executablePath = resolveCurrentExecutablePath(
          argc > 0 && argv != nullptr ? std::filesystem::path(argv[0])
                                      : std::filesystem::path{});
      doctorContext.cliVersion = ALICE_CLI_VERSION;
      doctorContext.databasePath = options.rawDatabasePath;
      doctorContext.hasModelRepositoryOption = !options.modelRepository.empty();
      if (const auto doctorExit = tagger::backend::tryRunAgentCliDoctor(
              doctorContext, options.cliArgs)) {
        return *doctorExit;
      }
    }
    if (options.databasePath.empty()) {
      throw std::invalid_argument("--database requires an absolute catalog path; see --help");
    }
    const std::filesystem::path& databasePath = options.databasePath;
    auto database = tagger::catalog::CatalogDatabase::open(databasePath);
    const std::filesystem::path modelRoot =
        tagger::inference::currentPlatformModelRoot();
    std::filesystem::create_directories(tagger::core::pathForFilesystem(modelRoot));
    if (!options.modelRepository.empty()) {
      const auto imported = tagger::inference::installModelRepository(
          modelRoot, options.modelRepository,
          tagger::inference::kEva02V3RepositoryProfile,
          {tagger::inference::InferenceBackend::tensorRt,
           tagger::inference::InferenceBackend::windowsMl,
           tagger::inference::InferenceBackend::onnxCuda,
           tagger::inference::InferenceBackend::onnxCpu});
      std::cerr << (imported.reused ? "reused" : "imported")
                << " model repository " << imported.package.manifest.modelId
                << " revision "
                << imported.package.manifest.semanticModelRevision << '\n';
    }
    const std::vector<tagger::inference::InferenceBackend> supportedBackends{
        tagger::inference::InferenceBackend::tensorRt,
        tagger::inference::InferenceBackend::windowsMl,
        tagger::inference::InferenceBackend::onnxCuda,
        tagger::inference::InferenceBackend::onnxCpu};
    tagger::inference::ModelRegistryDiagnostics modelDiagnostics;
    auto sharedModelRegistry =
        std::make_shared<const tagger::inference::ModelRegistry>(
            tagger::inference::ModelRegistry::loadIsolated(
                modelRoot, supportedBackends, modelDiagnostics));
    if (modelDiagnostics.invalidPackageCount != 0) {
      std::cerr << "isolated " << modelDiagnostics.invalidPackageCount
                << " invalid model package(s)\n";
    }
    const auto bootstrapped = tagger::service::bootstrapModelCatalog(
        database, *sharedModelRegistry, unixMillisecondsNow());
    if (bootstrapped.imported != 0) {
      std::cerr << "registered " << bootstrapped.imported
                << " installed model package(s) in the catalog\n";
    }
    tagger::service::WindowsMlRuntimeHost windowsMlHost;
    if (tagger::inference::isWindowsMlSupported()) {
      windowsMlHost.inspectStatus = tagger::inference::inspectWindowsMlStatus;
      windowsMlHost.installProviders = tagger::inference::installWindowsMlProviders;
      windowsMlHost.reprobeBackends = tagger::inference::probeOnnxInferenceBackends;
    }
    auto embeddingRuntime = std::make_shared<LocalEmbeddingRuntime>(modelRoot);
    tagger::service::EmbeddingRuntimeHost embeddingHost;
    embeddingHost.listInstalledModels = [embeddingRuntime]() {
      return embeddingRuntime->listInstalledModels();
    };
    embeddingHost.encodeText = [embeddingRuntime](std::string_view modelId,
                                                  std::string_view modelRevision,
                                                  std::string_view text) {
      return embeddingRuntime->encodeText(modelId, modelRevision, text);
    };
    embeddingHost.encodeImageFile = [embeddingRuntime](
                                        std::string_view modelId,
                                        std::string_view modelRevision,
                                        const std::filesystem::path& imagePath) {
      return embeddingRuntime->encodeImageFile(modelId, modelRevision, imagePath);
    };

    auto thumbnailCache = createThumbnailCache(databasePath);
    tagger::service::LocalService service(
        database, &tagger::inference::opencvImageDecoder(), thumbnailCache.get(),
        sharedModelRegistry.get(), modelRoot, modelDiagnostics,
        tagger::inference::probeOnnxInferenceBackends(), std::move(windowsMlHost),
        std::move(embeddingHost));
    service.reloadModelRegistry(sharedModelRegistry, modelDiagnostics);
    if (!options.stdioMode) {
      return tagger::backend::runAgentCli(service, options.cliArgs);
    }
    // Only the process starting workers owns restart recovery. A one-shot CLI
    // can query this same catalog while the desktop worker is still running.
    const std::size_t recovered = database.recoverRunningJobs(unixMillisecondsNow());
    if (recovered != 0) {
      std::cerr << "requeued " << recovered << " interrupted job(s)\n";
    }
    std::mutex modelRegistryMutex;
    const auto getModelRegistry = [&modelRegistryMutex, &sharedModelRegistry]() {
      std::lock_guard lock(modelRegistryMutex);
      return sharedModelRegistry;
    };
    std::mutex outputMutex;
    const auto eventSink = [&outputMutex](std::string_view event,
                                          std::string_view data) {
      const std::string frame =
          tagger::transport::serializeEventFrame(event, data);
      std::lock_guard lock(outputMutex);
      std::cout << frame << '\n' << std::flush;
    };

    std::unique_ptr<tagger::service::InferenceWorkerSupervisor> inferenceSupervisor;
    std::unique_ptr<tagger::service::InferenceWorker> inProcessInferenceWorker;
    if (!preferInProcessInferenceWorker()) {
      if (const auto workerPath = tagger::service::discoverInferenceWorkerExecutable()) {
        tagger::service::InferenceWorkerSupervisorOptions supervisorOptions;
        supervisorOptions.databasePath = database.path();
        supervisorOptions.modelRoot = modelRoot;
        supervisorOptions.workerExecutablePath = *workerPath;
        supervisorOptions.idleTimeout = configuredInferenceIdleTimeout();
        inferenceSupervisor = std::make_unique<tagger::service::InferenceWorkerSupervisor>(
            std::move(supervisorOptions), eventSink);
      }
    }
    if (!inferenceSupervisor) {
      const char* requireIsolated = std::getenv("TAGGER_REQUIRE_ISOLATED_INFERENCE_WORKER");
      if (requireIsolated && std::string_view(requireIsolated) == "1") {
        throw std::runtime_error("isolated inference worker is required but unavailable");
      }
      inProcessInferenceWorker = std::make_unique<tagger::service::InferenceWorker>(
          database.path(), *sharedModelRegistry,
          tagger::inference::opencvImageDecoder(),
          databasePath.parent_path() / "inference" / "tensorrt-v1", eventSink,
          tagger::service::InferenceWorker::RuntimeFactory{},
          getModelRegistry, modelRoot);
    }

    const auto reloadModelRegistry = [&]() {
      tagger::inference::ModelRegistryDiagnostics reloadedDiagnostics;
      auto reloaded = std::make_shared<const tagger::inference::ModelRegistry>(
          tagger::inference::ModelRegistry::loadIsolated(
              modelRoot, supportedBackends, reloadedDiagnostics));
      {
        std::lock_guard lock(modelRegistryMutex);
        sharedModelRegistry = reloaded;
      }
      service.reloadModelRegistry(std::move(reloaded), std::move(reloadedDiagnostics));
      if (inferenceSupervisor) {
        inferenceSupervisor->reloadModels();
      }
    };
    tagger::transport::NdjsonRpcDispatcher dispatcher(service);
    tagger::service::DirectoryScanWorker scanWorker(
        database.path(), tagger::inference::opencvImageDecoder(), eventSink);
    tagger::service::DuplicateDetectionWorker duplicateWorker(
        database.path(), tagger::inference::opencvImageDecoder(), eventSink);
    tagger::service::ThumbnailWorker thumbnailWorker(
        database.path(), *thumbnailCache, eventSink);
    tagger::service::ModelInstallWorker modelInstallWorker(
        databasePath, modelRoot, eventSink, reloadModelRegistry);
    scanWorker.start();
    duplicateWorker.start();
    thumbnailWorker.start();
    if (inferenceSupervisor) {
      inferenceSupervisor->start();
    } else {
      inProcessInferenceWorker->start();
    }
    modelInstallWorker.start();
    const auto respond = [&](std::string_view response) {
      std::lock_guard lock(outputMutex);
      std::cout << response << '\n' << std::flush;
    };
    const auto notifyWorkers = [&] {
      scanWorker.notify();
      duplicateWorker.notify();
      thumbnailWorker.notify();
      if (inferenceSupervisor) {
        inferenceSupervisor->notify();
      } else {
        inProcessInferenceWorker->notify();
      }
      modelInstallWorker.notify();
    };
    std::cin.tie(nullptr);
    dispatcher.dispatchStream(std::cin, respond, notifyWorkers);
    scanWorker.stop();
    duplicateWorker.stop();
    thumbnailWorker.stop();
    if (inferenceSupervisor) {
      inferenceSupervisor->stop();
    } else {
      inProcessInferenceWorker->stop();
    }
    modelInstallWorker.stop();
    if (!std::cin.eof()) {
      std::cerr << "failed while reading protocol input\n";
      return 1;
    }
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "alice-gallery: " << error.what() << '\n';
    return 2;
  }
}

}  // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) { return run(argc, argv); }
#else
int main(int argc, char** argv) { return run(argc, argv); }
#endif
