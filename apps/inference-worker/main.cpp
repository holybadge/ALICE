#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <poll.h>
#include <unistd.h>
#endif

#include "tagger/core/portable_path.hpp"
#include "tagger/inference/image_decoder.hpp"
#include "tagger/inference/model_registry.hpp"
#include "tagger/service/inference_worker.hpp"
#include "tagger/transport/ndjson_rpc.hpp"

namespace {

struct WorkerOptions {
  std::filesystem::path databasePath;
  std::optional<std::filesystem::path> modelRoot;
  std::chrono::milliseconds idleTimeout{30000};
  bool stdinControl = false;
};

template <typename Character>
std::string toUtf8Option(std::basic_string_view<Character> value) {
  return std::filesystem::path(value).string();
}

template <typename Character>
WorkerOptions parseOptions(int argc, Character** argv) {
  WorkerOptions options;
  for (int index = 1; index < argc; ++index) {
    const std::string option = toUtf8Option(std::basic_string_view<Character>(argv[index]));
    if (option == "--once") {
      options.idleTimeout = std::chrono::milliseconds(0);
      continue;
    }
    if (option == "--stdin-control") {
      options.stdinControl = true;
      continue;
    }
    if (index + 1 >= argc) {
      throw std::invalid_argument("worker option requires a value: " + option);
    }
    ++index;
    if (option == "--database" && options.databasePath.empty()) {
      std::filesystem::path path(argv[index]);
      if (!path.is_absolute()) {
        throw std::invalid_argument("--database path must be absolute");
      }
      options.databasePath = path.lexically_normal();
    } else if (option == "--model-root" && !options.modelRoot) {
      std::filesystem::path path(argv[index]);
      if (!path.is_absolute()) {
        throw std::invalid_argument("--model-root path must be absolute");
      }
      options.modelRoot = path.lexically_normal();
    } else if (option == "--idle-timeout-ms") {
      const std::string raw = toUtf8Option(std::basic_string_view<Character>(argv[index]));
      std::size_t consumed = 0;
      const long long parsed = std::stoll(raw, &consumed, 10);
      if (consumed != raw.size() || parsed < 0) {
        throw std::invalid_argument("--idle-timeout-ms must be a non-negative integer");
      }
      options.idleTimeout = std::chrono::milliseconds(parsed);
    } else {
      throw std::invalid_argument("unknown or duplicated worker option: " + option);
    }
  }
  if (options.databasePath.empty()) {
    throw std::invalid_argument(
        "usage: tagger_inference_worker --database /absolute/path/catalog.sqlite3 "
        "[--model-root /absolute/path/models] [--idle-timeout-ms MS] [--once] [--stdin-control]");
  }
  return options;
}

template <typename Character>
int run(int argc, Character** argv) {
#ifndef _WIN32
  std::signal(SIGPIPE, SIG_IGN);
#endif
  try {
    const WorkerOptions options = parseOptions(argc, argv);
    const std::filesystem::path modelRoot =
        options.modelRoot.value_or(tagger::inference::currentPlatformModelRoot());
    std::filesystem::create_directories(tagger::core::pathForFilesystem(modelRoot));

    const std::vector<tagger::inference::InferenceBackend> supportedBackends{
        tagger::inference::InferenceBackend::tensorRt,
        tagger::inference::InferenceBackend::windowsMl,
        tagger::inference::InferenceBackend::onnxCuda,
        tagger::inference::InferenceBackend::onnxCpu};

    std::mutex modelRegistryMutex;
    tagger::inference::ModelRegistryDiagnostics modelDiagnostics;
    auto sharedModelRegistry =
        std::make_shared<const tagger::inference::ModelRegistry>(
            tagger::inference::ModelRegistry::loadIsolated(
                modelRoot, supportedBackends, modelDiagnostics));

    const auto getModelRegistry = [&modelRegistryMutex, &sharedModelRegistry]() {
      std::lock_guard lock(modelRegistryMutex);
      return sharedModelRegistry;
    };
    const auto reloadModelRegistry = [&]() {
      tagger::inference::ModelRegistryDiagnostics reloadedDiagnostics;
      auto reloaded = std::make_shared<const tagger::inference::ModelRegistry>(
          tagger::inference::ModelRegistry::loadIsolated(
              modelRoot, supportedBackends, reloadedDiagnostics));
      std::lock_guard lock(modelRegistryMutex);
      sharedModelRegistry = std::move(reloaded);
    };

    std::mutex outputMutex;
    const auto eventSink = [&outputMutex](std::string_view event, std::string_view data) {
      const std::string frame = tagger::transport::serializeEventFrame(event, data);
      std::lock_guard lock(outputMutex);
      std::cout << frame << '\n' << std::flush;
    };

    tagger::service::InferenceWorker worker(
        options.databasePath, *sharedModelRegistry, tagger::inference::opencvImageDecoder(),
        options.databasePath.parent_path() / "inference" / "tensorrt-v1", eventSink, {},
        getModelRegistry, modelRoot);

    std::atomic<bool> workerDone{false};
    std::thread controlThread;
    if (options.stdinControl) {
      controlThread = std::thread([&]() {
        auto handleCommand = [&](std::string_view line) {
          if (line == "notify") {
            worker.notify();
          } else if (line == "reload-models") {
            try {
              reloadModelRegistry();
            } catch (const std::exception& error) {
              std::cerr << "inference worker model reload failed: " << error.what() << '\n';
            }
            worker.notify();
          } else if (line == "shutdown") {
            worker.stop();
          }
        };

        std::string pending;
        char buffer[256];
#ifdef _WIN32
        const HANDLE stdinHandle = ::GetStdHandle(STD_INPUT_HANDLE);
        while (!workerDone.load()) {
          DWORD available = 0;
          if (::PeekNamedPipe(stdinHandle, nullptr, 0, nullptr, &available, nullptr) == 0) {
            worker.stop();
            break;
          }
          if (available == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            continue;
          }
          DWORD readBytes = 0;
          if (::ReadFile(stdinHandle, buffer,
                         static_cast<DWORD>(std::min<std::size_t>(sizeof(buffer), available)),
                         &readBytes, nullptr) == 0 ||
              readBytes == 0) {
            worker.stop();
            break;
          }
          pending.append(buffer, readBytes);
          std::size_t newline = std::string::npos;
          while ((newline = pending.find('\n')) != std::string::npos) {
            std::string line = pending.substr(0, newline);
            pending.erase(0, newline + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            handleCommand(line);
          }
        }
#else
        while (!workerDone.load()) {
          pollfd pfd{};
          pfd.fd = STDIN_FILENO;
          pfd.events = POLLIN;
          const int ready = ::poll(&pfd, 1, 50);
          if (ready < 0) {
            if (errno == EINTR) continue;
            worker.stop();
            break;
          }
          if (ready == 0) continue;
          if ((pfd.revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
            const ssize_t readBytes = ::read(STDIN_FILENO, buffer, sizeof(buffer));
            if (readBytes <= 0) {
              if (readBytes < 0 && errno == EINTR) continue;
              worker.stop();
              break;
            }
            pending.append(buffer, static_cast<std::size_t>(readBytes));
            std::size_t newline = std::string::npos;
            while ((newline = pending.find('\n')) != std::string::npos) {
              std::string line = pending.substr(0, newline);
              pending.erase(0, newline + 1);
              if (!line.empty() && line.back() == '\r') line.pop_back();
              handleCommand(line);
            }
          }
        }
#endif
      });
    }

    worker.runUntilIdle(options.idleTimeout);
    workerDone.store(true);
    if (controlThread.joinable()) {
      controlThread.join();
    }
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "tagger inference worker failed: " << error.what() << '\n';
    return 2;
  }
}

}  // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) { return run(argc, argv); }
#else
int main(int argc, char** argv) { return run(argc, argv); }
#endif
