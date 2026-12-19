#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "tagger/service/local_service.hpp"

namespace tagger::backend {

struct DoctorContext {
  std::filesystem::path executablePath;
  std::string cliVersion;
  std::filesystem::path databasePath;
  bool hasModelRepositoryOption = false;
  std::optional<std::filesystem::path> explicitModelRoot;
};

// Help is available before opening a catalog. Top-level help is text; the
// one-shot CLI keeps its versioned JSON help envelope.
void printBackendHelp();
[[nodiscard]] bool tryRunAgentCliHelp(const std::vector<std::string>& args);

// Runs service-account diagnostics ("doctor") before opening or initializing
// any catalog or model root: strictly immutable by default (zero files or
// sidecars created; fails closed on any -journal, -wal, or -shm sidecar),
// SQL-read-only with --allow-live-wal when both -wal and -shm exist (rollback
// journals still fail closed; SQLite's WAL reader maps -shm and may recreate
// -shm in a writable directory if a concurrent writer closes mid-check).
// Returns std::nullopt if args is not a doctor invocation; otherwise emits
// versioned JSON to stdout and returns 0 (ready), 1 (diagnostic check failed),
// or 2 (CLI usage error).
[[nodiscard]] std::optional<int> tryRunAgentCliDoctor(
    const DoctorContext& context,
    const std::vector<std::string>& args);

// Executes a controlled one-shot Agent/Bot CLI command directly against
// LocalService without opening any network port.
// Prints structured versioned JSON (or JSON Lines with --json-lines) to stdout
// and returns 0 on success, 2 on CLI/guard/validation error, or 1 on runtime error.
[[nodiscard]] int runAgentCli(service::LocalService& service,
                              const std::vector<std::string>& args);

}  // namespace tagger::backend
