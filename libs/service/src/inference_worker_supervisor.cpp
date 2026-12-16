#include "tagger/service/inference_worker_supervisor.hpp"

#include <json/json.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "tagger/catalog/catalog_database.hpp"
#include "tagger/core/portable_path.hpp"
#include "tagger/service/catalog_inference_execution.hpp"
#include "tagger/service/inference_worker.hpp"

namespace tagger::service {
namespace {

std::int64_t nowMilliseconds() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::string writeCompactJson(const Json::Value& value) {
  Json::StreamWriterBuilder builder;
  builder["indentation"] = "";
  builder["commentStyle"] = "None";
  return Json::writeString(builder, value);
}

std::string statusName(catalog::JobStatus status) {
  switch (status) {
    case catalog::JobStatus::queued:
      return "queued";
    case catalog::JobStatus::running:
      return "running";
    case catalog::JobStatus::paused:
      return "paused";
    case catalog::JobStatus::succeeded:
      return "succeeded";
    case catalog::JobStatus::failed:
      return "failed";
    case catalog::JobStatus::cancelled:
      return "cancelled";
  }
  return "failed";
}

std::optional<std::filesystem::path> currentExecutablePathDefault() {
#ifdef _WIN32
  std::wstring buffer(32768, L'\0');
  const DWORD length = ::GetModuleFileNameW(nullptr, buffer.data(),
                                            static_cast<DWORD>(buffer.size()));
  if (length == 0 || length >= buffer.size()) return std::nullopt;
  buffer.resize(length);
  return std::filesystem::path(buffer);
#elif defined(__linux__)
  std::error_code error;
  auto path = std::filesystem::read_symlink("/proc/self/exe", error);
  if (error || path.empty()) return std::nullopt;
  return path;
#else
  return std::nullopt;
#endif
}

bool isExecutableFile(const std::filesystem::path& path) {
  std::error_code error;
  return !path.empty() && std::filesystem::is_regular_file(core::pathForFilesystem(path), error);
}

#ifdef _WIN32
std::wstring quoteWindowsArg(const std::wstring& arg) {
  if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
    return arg;
  }
  std::wstring quoted = L"\"";
  std::size_t backslashes = 0;
  for (const wchar_t ch : arg) {
    if (ch == L'\\') {
      ++backslashes;
    } else if (ch == L'"') {
      quoted.append(backslashes * 2 + 1, L'\\');
      quoted.push_back(L'"');
      backslashes = 0;
    } else {
      quoted.append(backslashes, L'\\');
      backslashes = 0;
      quoted.push_back(ch);
    }
  }
  quoted.append(backslashes * 2, L'\\');
  quoted.push_back(L'"');
  return quoted;
}
#endif

}  // namespace

std::optional<std::filesystem::path> discoverInferenceWorkerExecutable(
    const std::filesystem::path& currentExecutablePath) {
#ifdef _WIN32
  if (const wchar_t* overridePath = _wgetenv(L"TAGGER_INFERENCE_WORKER_PATH");
      overridePath != nullptr && *overridePath != L'\0') {
    std::filesystem::path candidate(overridePath);
    if (isExecutableFile(candidate)) return candidate;
    return std::nullopt;
  }
#else
  if (const char* overridePath = std::getenv("TAGGER_INFERENCE_WORKER_PATH");
      overridePath != nullptr && *overridePath != '\0') {
    std::filesystem::path candidate(overridePath);
    if (isExecutableFile(candidate)) return candidate;
    return std::nullopt;
  }
#endif

  std::optional<std::filesystem::path> selfPath =
      currentExecutablePath.empty() ? currentExecutablePathDefault()
                                    : std::optional<std::filesystem::path>(currentExecutablePath);
  if (!selfPath || !selfPath->has_parent_path()) return std::nullopt;

  const std::filesystem::path directory = selfPath->parent_path();
  const std::string stem = selfPath->stem().string();
  const std::string extension = selfPath->extension().string();

  std::vector<std::filesystem::path> candidates;
  constexpr std::string_view kBackendPrefix = "tagger_local_backend-";
  if (stem.starts_with(kBackendPrefix)) {
    const std::string suffix = stem.substr(kBackendPrefix.size());
    candidates.push_back(directory / ("tagger_inference_worker-" + suffix + extension));
  }
#ifdef _WIN32
  candidates.push_back(directory / "tagger_inference_worker.exe");
#else
  candidates.push_back(directory / "tagger_inference_worker");
#endif

  for (const auto& candidate : candidates) {
    if (isExecutableFile(candidate)) return candidate;
  }
  return std::nullopt;
}

InferenceWorkerSupervisor::InferenceWorkerSupervisor(
    InferenceWorkerSupervisorOptions options, EventSink eventSink)
    : options_(std::move(options)), eventSink_(std::move(eventSink)) {
  if (options_.databasePath.empty()) {
    throw std::invalid_argument("inference worker supervisor database path must not be empty");
  }
  if (options_.workerExecutablePath.empty()) {
    throw std::invalid_argument("inference worker supervisor executable path must not be empty");
  }
}

InferenceWorkerSupervisor::~InferenceWorkerSupervisor() { stop(); }

void InferenceWorkerSupervisor::start() {
  if (supervisorThread_.joinable()) return;
  stopping_ = false;
  {
    std::lock_guard lock(mutex_);
    wakeRequested_ = true;
  }
  supervisorThread_ = std::thread([this] { runSupervisor(); });
}

void InferenceWorkerSupervisor::notify() {
  std::lock_guard lock(mutex_);
  if (stopping_) return;
  if (childRunning_) {
    if (sendControlLineLocked("notify\n")) return;
  }
  wakeRequested_ = true;
  wakeCv_.notify_one();
}

void InferenceWorkerSupervisor::reloadModels() {
  std::lock_guard lock(mutex_);
  if (stopping_) return;
  if (childRunning_) {
    static_cast<void>(sendControlLineLocked("reload-models\n"));
  }
}

void InferenceWorkerSupervisor::stop() {
  stopping_ = true;
  {
    std::unique_lock lock(mutex_);
    wakeRequested_ = true;
    if (childRunning_) {
      static_cast<void>(sendControlLineLocked("shutdown\n"));
      closeChildStdinLocked();
    }
    wakeCv_.notify_all();
    if (childRunning_) {
      exitCv_.wait_for(lock, options_.shutdownTimeout, [this] { return !childRunning_; });
    }
    if (childRunning_) {
#ifdef _WIN32
      if (childProcess_ != nullptr) {
        ::TerminateProcess(static_cast<HANDLE>(childProcess_), 1);
      }
#else
      if (childPid_ > 0) {
        ::kill(childPid_, SIGTERM);
        if (!exitCv_.wait_for(lock, std::chrono::milliseconds(500),
                              [this] { return !childRunning_; })) {
          ::kill(childPid_, SIGKILL);
        }
      }
#endif
    }
  }
  if (supervisorThread_.joinable()) {
    supervisorThread_.join();
  }
}

bool InferenceWorkerSupervisor::isWorkerRunning() const noexcept {
  std::lock_guard lock(mutex_);
  return childRunning_;
}

std::uint64_t InferenceWorkerSupervisor::spawnCount() const noexcept {
  return spawnCount_.load();
}

bool InferenceWorkerSupervisor::hasQueuedInferenceJob() const {
  try {
    auto database = catalog::CatalogDatabase::open(options_.databasePath);
    const auto queued = database.listJobs(catalog::JobStatus::queued, 64);
    return std::ranges::any_of(queued, [](const catalog::Job& job) {
      return job.type == kInferenceJobType || job.type == kEmbeddingIndexJobType;
    });
  } catch (const std::exception& error) {
    std::cerr << "inference supervisor failed to inspect job queue: " << error.what() << '\n';
    return false;
  }
}

bool InferenceWorkerSupervisor::sendControlLineLocked(std::string_view line) {
#ifdef _WIN32
  if (childStdin_ == nullptr) return false;
  DWORD written = 0;
  const BOOL ok = ::WriteFile(static_cast<HANDLE>(childStdin_), line.data(),
                              static_cast<DWORD>(line.size()), &written, nullptr);
  return ok != 0 && written == line.size();
#else
  if (childStdinFd_ < 0) return false;
  const char* cursor = line.data();
  std::size_t remaining = line.size();
  while (remaining > 0) {
    const ssize_t written = ::write(childStdinFd_, cursor, remaining);
    if (written < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    cursor += written;
    remaining -= static_cast<std::size_t>(written);
  }
  return true;
#endif
}

void InferenceWorkerSupervisor::closeChildStdinLocked() {
#ifdef _WIN32
  if (childStdin_ != nullptr) {
    ::CloseHandle(static_cast<HANDLE>(childStdin_));
    childStdin_ = nullptr;
  }
#else
  if (childStdinFd_ >= 0) {
    ::close(childStdinFd_);
    childStdinFd_ = -1;
  }
#endif
}

void InferenceWorkerSupervisor::emitJob(const catalog::Job& job) const {
  if (!eventSink_) return;
  Json::Value value(Json::objectValue);
  value["id"] = job.uuid;
  value["type"] = job.type;
  value["status"] = statusName(job.status);
  value["completed"] = Json::UInt64(job.completed);
  value["total"] = Json::UInt64(job.total);
  value["updatedAt"] = Json::Int64(job.updatedAt);
  value["errorCode"] = job.errorCode ? Json::Value(*job.errorCode) : Json::Value();
  value["errorMessage"] = job.errorMessage ? Json::Value(*job.errorMessage) : Json::Value();
  if (!job.payloadJson.empty()) {
    Json::CharReaderBuilder builder;
    builder["collectComments"] = false;
    std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
    Json::Value payload;
    std::string errors;
    if (reader->parse(job.payloadJson.data(), job.payloadJson.data() + job.payloadJson.size(),
                      &payload, &errors) &&
        payload.isObject()) {
      Json::Value publicPayload(Json::objectValue);
      if (job.type == kEmbeddingIndexJobType) {
        publicPayload["modelId"] = payload["modelId"];
        publicPayload["modelRevision"] = payload["modelRevision"];
        publicPayload["displayName"] = payload["displayName"];
        publicPayload["quantization"] = payload["quantization"];
        publicPayload["selectedBackend"] = payload["selectedBackend"];
        publicPayload["batchSize"] = payload["batchSize"];
        publicPayload["failedCount"] = payload["failedCount"];
        publicPayload["timing"] = payload["timing"];
      } else {
        publicPayload["imageCount"] = payload["imageIds"].isArray()
            ? Json::Value(payload["imageIds"].size())
            : Json::Value(0U);
        publicPayload["modelId"] = payload["modelId"];
        publicPayload["revision"] = payload["revision"];
        publicPayload["selectedBackend"] = payload["selectedBackend"];
        publicPayload["unavailableBackends"] = payload["unavailableBackends"];
        publicPayload["batchSize"] = payload["batchSize"];
        publicPayload["timing"] = payload["timing"];
      }
      value["payload"] = std::move(publicPayload);
    }
  }
  eventSink_("job.updated", writeCompactJson(value));
}

void InferenceWorkerSupervisor::forwardStdoutLine(std::string_view line) const {
  if (!eventSink_ || line.empty()) return;
  Json::CharReaderBuilder builder;
  builder["collectComments"] = false;
  std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  Json::Value frame;
  std::string errors;
  if (!reader->parse(line.data(), line.data() + line.size(), &frame, &errors) ||
      !frame.isObject()) {
    return;
  }
  if (!frame["v"].isInt() || frame["v"].asInt() != 1 || !frame["event"].isString() ||
      !frame.isMember("data")) {
    return;
  }
  eventSink_(frame["event"].asString(), writeCompactJson(frame["data"]));
}

void InferenceWorkerSupervisor::failInterruptedJobsOnCrash() const {
  try {
    auto database = catalog::CatalogDatabase::open(options_.databasePath);
    CatalogInferenceExecutionRepository executionRepository(database);
    CatalogInferenceExecutionResultSink resultSink(database);

    auto failSingle = [&](const catalog::Job& job) {
      if (executionRepository.find(job.uuid)) {
        resultSink.fail(job.uuid, InferenceExecutionErrorCode::inferenceFailed, true,
                        nowMilliseconds());
      } else {
        database.failJob(
            job.uuid, "inference_worker_crashed",
            "Local inference worker exited unexpectedly; retry the job or switch to CPU.",
            nowMilliseconds());
      }
      if (const auto failed = database.findJob(job.uuid)) {
        emitJob(*failed);
      }
    };

    bool failedAnyRunning = false;
    for (const auto& job : database.listJobs(catalog::JobStatus::running, 64)) {
      if (job.type == kInferenceJobType || job.type == kEmbeddingIndexJobType) {
        failSingle(job);
        failedAnyRunning = true;
      }
    }
    if (!failedAnyRunning) {
      auto claimed = database.claimNextJobOfType(kInferenceJobType, nowMilliseconds());
      if (!claimed) {
        claimed = database.claimNextJobOfType(kEmbeddingIndexJobType, nowMilliseconds());
      }
      if (claimed) {
        failSingle(*claimed);
      }
    }
  } catch (const std::exception& error) {
    std::cerr << "inference supervisor failed to recover crashed job: " << error.what() << '\n';
  }
}

void InferenceWorkerSupervisor::runSupervisor() {
#ifndef _WIN32
  static std::once_flag ignoreSigpipe;
  std::call_once(ignoreSigpipe, [] { std::signal(SIGPIPE, SIG_IGN); });
#endif
  while (!stopping_) {
    {
      std::unique_lock lock(mutex_);
      wakeCv_.wait(lock, [this] { return stopping_.load() || wakeRequested_; });
      wakeRequested_ = false;
    }
    if (stopping_) break;
    if (!hasQueuedInferenceJob()) continue;

#ifdef _WIN32
    SECURITY_ATTRIBUTES security{};
    security.nLength = sizeof(security);
    security.bInheritHandle = TRUE;

    HANDLE stdinRead = nullptr;
    HANDLE stdinWrite = nullptr;
    HANDLE stdoutRead = nullptr;
    HANDLE stdoutWrite = nullptr;
    if (!::CreatePipe(&stdinRead, &stdinWrite, &security, 0) ||
        !::CreatePipe(&stdoutRead, &stdoutWrite, &security, 0)) {
      if (stdinRead) ::CloseHandle(stdinRead);
      if (stdinWrite) ::CloseHandle(stdinWrite);
      if (stdoutRead) ::CloseHandle(stdoutRead);
      if (stdoutWrite) ::CloseHandle(stdoutWrite);
      std::cerr << "inference supervisor failed to create pipes\n";
      failInterruptedJobsOnCrash();
      continue;
    }
    ::SetHandleInformation(stdinWrite, HANDLE_FLAG_INHERIT, 0);
    ::SetHandleInformation(stdoutRead, HANDLE_FLAG_INHERIT, 0);

    std::vector<std::wstring> args;
    args.push_back(options_.workerExecutablePath.wstring());
    args.push_back(L"--database");
    args.push_back(options_.databasePath.wstring());
    if (options_.modelRoot) {
      args.push_back(L"--model-root");
      args.push_back(options_.modelRoot->wstring());
    }
    args.push_back(L"--idle-timeout-ms");
    args.push_back(std::to_wstring(std::max<std::int64_t>(0, options_.idleTimeout.count())));
    args.push_back(L"--stdin-control");

    std::wstring commandLine;
    for (std::size_t i = 0; i < args.size(); ++i) {
      if (i > 0) commandLine.push_back(L' ');
      commandLine += quoteWindowsArg(args[i]);
    }
    commandLine.push_back(L'\0');

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = stdinRead;
    startup.hStdOutput = stdoutWrite;
    startup.hStdError = ::GetStdHandle(STD_ERROR_HANDLE);

    PROCESS_INFORMATION procInfo{};
    const BOOL created = ::CreateProcessW(
        options_.workerExecutablePath.c_str(), commandLine.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &procInfo);
    ::CloseHandle(stdinRead);
    ::CloseHandle(stdoutWrite);
    if (!created) {
      ::CloseHandle(stdinWrite);
      ::CloseHandle(stdoutRead);
      std::cerr << "inference supervisor failed to start worker process\n";
      failInterruptedJobsOnCrash();
      continue;
    }
    ::CloseHandle(procInfo.hThread);

    {
      std::lock_guard lock(mutex_);
      childProcess_ = procInfo.hProcess;
      childStdin_ = stdinWrite;
      childRunning_ = true;
      spawnCount_.fetch_add(1);
      if (stopping_.load()) {
        static_cast<void>(sendControlLineLocked("shutdown\n"));
        closeChildStdinLocked();
      }
    }

    std::string pending;
    std::array<char, 4096> buffer{};
    DWORD bytesRead = 0;
    while (::ReadFile(stdoutRead, buffer.data(), static_cast<DWORD>(buffer.size()), &bytesRead,
                      nullptr) != 0 &&
           bytesRead > 0) {
      pending.append(buffer.data(), bytesRead);
      std::size_t newline = std::string::npos;
      while ((newline = pending.find('\n')) != std::string::npos) {
        std::string line = pending.substr(0, newline);
        pending.erase(0, newline + 1);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        forwardStdoutLine(line);
      }
    }
    if (!pending.empty()) {
      if (pending.back() == '\r') pending.pop_back();
      forwardStdoutLine(pending);
    }
    ::CloseHandle(stdoutRead);

    ::WaitForSingleObject(procInfo.hProcess, INFINITE);
    DWORD exitCode = 1;
    const bool gotExitCode = ::GetExitCodeProcess(procInfo.hProcess, &exitCode) != 0;
    const bool cleanExit = gotExitCode && exitCode == 0;

    {
      std::lock_guard lock(mutex_);
      closeChildStdinLocked();
      ::CloseHandle(procInfo.hProcess);
      childProcess_ = nullptr;
      childRunning_ = false;
      exitCv_.notify_all();
    }

    if (!stopping_) {
      if (!cleanExit) {
        failInterruptedJobsOnCrash();
      } else if (hasQueuedInferenceJob()) {
        std::lock_guard lock(mutex_);
        wakeRequested_ = true;
      }
    }
#else
    int stdinPipe[2] = {-1, -1};
    int stdoutPipe[2] = {-1, -1};
    if (::pipe(stdinPipe) != 0) {
      std::cerr << "inference supervisor failed to create stdin pipe: " << std::strerror(errno)
                << '\n';
      failInterruptedJobsOnCrash();
      continue;
    }
    if (::pipe(stdoutPipe) != 0) {
      ::close(stdinPipe[0]);
      ::close(stdinPipe[1]);
      std::cerr << "inference supervisor failed to create stdout pipe: " << std::strerror(errno)
                << '\n';
      failInterruptedJobsOnCrash();
      continue;
    }
    ::fcntl(stdinPipe[1], F_SETFD, FD_CLOEXEC);
    ::fcntl(stdoutPipe[0], F_SETFD, FD_CLOEXEC);

    std::vector<std::string> ownedArgs;
    ownedArgs.push_back(options_.workerExecutablePath.string());
    ownedArgs.push_back("--database");
    ownedArgs.push_back(options_.databasePath.string());
    if (options_.modelRoot) {
      ownedArgs.push_back("--model-root");
      ownedArgs.push_back(options_.modelRoot->string());
    }
    ownedArgs.push_back("--idle-timeout-ms");
    ownedArgs.push_back(std::to_string(std::max<std::int64_t>(0, options_.idleTimeout.count())));
    ownedArgs.push_back("--stdin-control");

    std::vector<char*> argv;
    argv.reserve(ownedArgs.size() + 1);
    for (auto& arg : ownedArgs) {
      argv.push_back(arg.data());
    }
    argv.push_back(nullptr);

    const pid_t pid = ::fork();
    if (pid < 0) {
      ::close(stdinPipe[0]);
      ::close(stdinPipe[1]);
      ::close(stdoutPipe[0]);
      ::close(stdoutPipe[1]);
      std::cerr << "inference supervisor failed to fork worker: " << std::strerror(errno) << '\n';
      failInterruptedJobsOnCrash();
      continue;
    }
    if (pid == 0) {
      ::dup2(stdinPipe[0], STDIN_FILENO);
      ::dup2(stdoutPipe[1], STDOUT_FILENO);
      ::close(stdinPipe[0]);
      ::close(stdinPipe[1]);
      ::close(stdoutPipe[0]);
      ::close(stdoutPipe[1]);
      ::execv(ownedArgs[0].c_str(), argv.data());
      _exit(127);
    }

    ::close(stdinPipe[0]);
    ::close(stdoutPipe[1]);

    {
      std::lock_guard lock(mutex_);
      childPid_ = pid;
      childStdinFd_ = stdinPipe[1];
      childRunning_ = true;
      spawnCount_.fetch_add(1);
      if (stopping_.load()) {
        static_cast<void>(sendControlLineLocked("shutdown\n"));
        closeChildStdinLocked();
      }
    }

    std::string pending;
    std::array<char, 4096> buffer{};
    for (;;) {
      const ssize_t bytesRead = ::read(stdoutPipe[0], buffer.data(), buffer.size());
      if (bytesRead < 0) {
        if (errno == EINTR) continue;
        break;
      }
      if (bytesRead == 0) break;
      pending.append(buffer.data(), static_cast<std::size_t>(bytesRead));
      std::size_t newline = std::string::npos;
      while ((newline = pending.find('\n')) != std::string::npos) {
        std::string line = pending.substr(0, newline);
        pending.erase(0, newline + 1);
        forwardStdoutLine(line);
      }
    }
    if (!pending.empty()) {
      forwardStdoutLine(pending);
    }
    ::close(stdoutPipe[0]);

    int waitStatus = 0;
    while (::waitpid(pid, &waitStatus, 0) < 0 && errno == EINTR) {
    }
    const bool cleanExit = WIFEXITED(waitStatus) && WEXITSTATUS(waitStatus) == 0;

    {
      std::lock_guard lock(mutex_);
      closeChildStdinLocked();
      childPid_ = -1;
      childRunning_ = false;
      exitCv_.notify_all();
    }

    if (!stopping_) {
      if (!cleanExit) {
        failInterruptedJobsOnCrash();
      } else if (hasQueuedInferenceJob()) {
        std::lock_guard lock(mutex_);
        wakeRequested_ = true;
      }
    }
#endif
  }
}

}  // namespace tagger::service
