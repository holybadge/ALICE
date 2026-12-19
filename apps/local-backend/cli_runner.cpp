#include "cli_runner.hpp"

#include "tagger/catalog/catalog_database.hpp"
#include "tagger/core/portable_path.hpp"
#include "tagger/core/uuid.hpp"
#include "tagger/inference/embedding_model_registry.hpp"
#include "tagger/inference/model_registry.hpp"
#include "tagger/transport/ndjson_rpc.hpp"

#include <json/json.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

namespace tagger::backend {
namespace {

constexpr int kCliEnvelopeSchemaVersion = 1;

class CliUsageError : public std::runtime_error {
 public:
  CliUsageError(std::string code, std::string message)
      : std::runtime_error(std::move(message)), code_(std::move(code)) {}
  [[nodiscard]] const std::string& code() const noexcept { return code_; }

 private:
  std::string code_;
};

std::string writeCompactJson(const Json::Value& value) {
  Json::StreamWriterBuilder builder;
  builder["indentation"] = "";
  builder["commentStyle"] = "None";
  return Json::writeString(builder, value);
}

Json::Value parseJsonStrict(std::string_view text, std::string_view role) {
  Json::CharReaderBuilder builder;
  builder["collectComments"] = false;
  builder["allowComments"] = false;
  builder["allowTrailingCommas"] = false;
  builder["rejectDupKeys"] = true;
  builder["failIfExtra"] = true;
  std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  Json::Value root;
  std::string errors;
  if (!reader->parse(text.data(), text.data() + text.size(), &root, &errors)) {
    throw CliUsageError("invalid_json",
                        std::string(role) + " is not valid JSON: " + errors);
  }
  return root;
}

std::uint64_t parseUnsignedFlag(std::string_view value, std::string_view flag) {
  std::uint64_t parsed = 0;
  const auto end = value.data() + value.size();
  const auto [ptr, error] = std::from_chars(value.data(), end, parsed);
  if (error != std::errc{} || ptr != end) {
    throw CliUsageError("invalid_argument",
                        std::string(flag) + " must be a non-negative integer");
  }
  return parsed;
}

double parseDoubleFlag(std::string_view value, std::string_view flag) {
  std::size_t consumed = 0;
  const std::string raw(value);
  double parsed = 0.0;
  try {
    parsed = std::stod(raw, &consumed);
  } catch (const std::exception&) {
    throw CliUsageError("invalid_argument",
                        std::string(flag) + " must be a finite number");
  }
  if (consumed != raw.size() || !std::isfinite(parsed)) {
    throw CliUsageError("invalid_argument",
                        std::string(flag) + " must be a finite number");
  }
  return parsed;
}

bool parseBoolFlag(std::string_view value, std::string_view flag) {
  if (value == "true" || value == "1") return true;
  if (value == "false" || value == "0") return false;
  throw CliUsageError("invalid_argument",
                      std::string(flag) + " must be true or false");
}

bool isTerminalJobStatus(std::string_view status) noexcept {
  return status == "succeeded" || status == "failed" || status == "cancelled";
}

const std::string& requireNextArg(const std::vector<std::string>& args,
                                  std::size_t& index,
                                  std::string_view flag) {
  if (index + 1 >= args.size()) {
    throw CliUsageError("missing_argument",
                        std::string("option requires a value: ") + std::string(flag));
  }
  return args[++index];
}

constexpr std::string_view kDestructiveRpcMethods[] = {
    "images.deleteOriginals",
    "images.removeFromIndex",
    "collections.delete",
    "embeddings.deleteModel",
    "savedQueries.delete",
};
constexpr std::string_view kCliUsage =
    "alice-gallery --database /absolute/path/catalog.sqlite3 "
    "[--model-repository /absolute/path/repository] <command> [options]";
constexpr std::string_view kDoctorUsage =
    "alice-gallery [--database /absolute/path/catalog.sqlite3] doctor [options]";
constexpr std::string_view kCliCommands[] = {
    "help (versioned JSON, no database required)",
    "doctor [--require-catalog] [--allow-live-wal] [--min-images N] "
      "[--min-available-images N] [--require-tag-model ID]... "
      "[--require-embedding-model ID]... [--require-text-search] "
      "[--min-tag-coverage RATIO] [--min-embedding-coverage RATIO] "
      "(read-only; --database optional; rejects --model-repository)",
    "health",
    "collections list [--json-lines]",
    "models list [--json-lines]",
    "tags search <query> [--limit N] [--json-lines]",
    "images query [--collection ID] [--filename TEXT [--match substring|prefix|exact]] "
      "[--text QUERY] [--favorite true|false] [--min-rating N] [--max-rating N] "
      "[--has-note true|false] [--has-generation-metadata true|false] [--generator NAME] "
      "[--tag-all ID]... [--tag-any ID]... [--tag-none ID]... "
      "[--orientation landscape|portrait|square] [--sort FIELD] [--direction asc|desc] "
      "[--cursor TOKEN] [--limit N] [--compact] [--json-lines]",
    "images tags <image-id>",
    "images tags-batch <image-id>... [--json-lines]",
    "images previews <image-id>... [--profile economy|balanced|quality] [--json-lines]",
    "embeddings models [--json-lines]",
    "embeddings missing --model ID --revision REV [--collection ID] [--limit N] [--json-lines]",
    "embeddings search --model ID --revision REV [--text QUERY] [--reference-image PATH] "
      "[--like IMAGE_ID]... [--dislike IMAGE_ID]... "
      "[--negative-weight W] [--vector JSON_ARRAY] [--collection ID] [--tag-all ID]... "
      "[--orientation landscape|portrait|square] [--min-score S] [--include-seeds] "
      "[--limit N] [--compact] [--json-lines]",
    "embeddings clusters --model ID --revision REV [--collection ID] "
      "[--min-similarity S] [--max-group-size N] [--limit N] [--json-lines]",
    "embeddings index --model ID --revision REV [--collection ID] "
      "[--batch-size N] [--backend auto|windowsMl|onnxCuda|onnxCpu] "
      "[--wait [--poll-ms N] [--timeout-sec N]]",
    "jobs list [--status STATUS] [--limit N] [--json-lines]",
    "jobs wait <job-id> [--poll-ms N] [--timeout-sec N]",
    "catalog relink --from OLD_PREFIX --to NEW_PREFIX [--apply] [--no-verify] [--sample-limit N]",
    "rpc <method> [--params JSON | --params-file PATH] [--confirm-destructive]",
};
constexpr std::string_view kCliNotes[] = {
    "Startup paths must be absolute. --model-repository imports a model repository.",
    "doctor does not require --database and rejects --model-repository. It is "
    "strictly immutable by default (opens quiescent, cleanly closed catalogs with "
    "SQLite immutable=1 without creating files/sidecars, migrating schemas, or "
    "cleaning model staging; fails closed on any -journal, -wal, or -shm sidecar). "
    "Pass --allow-live-wal for SQL-read-only inspection of a live WAL catalog "
    "when both -wal and -shm exist (rollback journals still fail closed; SQLite's "
    "WAL reader maps -shm and may recreate -shm in a writable directory if a "
    "concurrent writer closes mid-check).",
    "--json-lines writes one array entry per line without envelope or pagination metadata; "
    "errors still use a JSON envelope.",
    "Use the JSON envelope's nextCursor with images query --cursor to continue a page.",
    "--compact gives both searches the same item fields; semantic scores are preserved.",
    "images tags-batch accepts up to 100 unique IDs; images previews accepts up to 24 "
    "and returns local cache paths, generating missing thumbnails without a worker.",
    "Image sort fields: importedAt (default, desc), modifiedAt, filename, width, height, "
    "fileSize, hue, lightness, random.",
    "catalog relink previews by default. --apply writes changes; --no-verify skips disk checks.",
    "embeddings index queues work but does not wake the desktop worker. Start or wake "
    "a backend on the same catalog to process the queue; --wait only polls job status.",
    "Waiting defaults: --poll-ms 200 (1-60000), --timeout-sec 600 (0-86400).",
    "rpc catalog.relinkPrefix also needs --confirm-destructive when dryRun is false.",
    "Exit codes: 0 success, 1 runtime/job failure or not found, 2 usage/validation error. "
    "Startup failures are written to stderr and exit 2.",
};

bool isDestructiveRpcMethod(std::string_view method) {
  return std::find(std::begin(kDestructiveRpcMethods),
                   std::end(kDestructiveRpcMethods), method) !=
         std::end(kDestructiveRpcMethods);
}

void requireDestructiveConfirmation(std::string_view method, bool confirmed) {
  if (!confirmed) {
    throw CliUsageError(
        "destructive_confirmation_required",
        "method '" + std::string(method) +
            "' is destructive and requires explicit --confirm-destructive");
  }
}

Json::Value helpResultJson() {
  Json::Value root(Json::objectValue);
  root["usage"] = std::string(kCliUsage);
  root["doctorUsage"] = std::string(kDoctorUsage);
  Json::Value commands(Json::arrayValue);
  for (const auto command : kCliCommands) commands.append(std::string(command));
  root["commands"] = std::move(commands);
  Json::Value notes(Json::arrayValue);
  for (const auto note : kCliNotes) notes.append(std::string(note));
  root["notes"] = std::move(notes);
  Json::Value destructive(Json::arrayValue);
  for (const auto method : kDestructiveRpcMethods) destructive.append(std::string(method));
  root["destructiveMethodsRequiringConfirmation"] = std::move(destructive);
  return root;
}

Json::Value compactSearchResult(Json::Value result, bool semantic) {
  const auto& source = std::as_const(result)[semantic ? "hits" : "items"];
  Json::Value items(Json::arrayValue);
  for (const auto& entry : source) {
    const auto& image = semantic ? entry["image"] : entry;
    Json::Value item(Json::objectValue);
    for (const auto* field : {"imageId", "displayName", "path", "width", "height",
                              "availability"}) {
      item[field] = image[field];
    }
    item["score"] = semantic ? entry["score"] : Json::Value();
    items.append(std::move(item));
  }
  if (semantic) result.removeMember("hits");
  result["items"] = std::move(items);
  return result;
}

void emitSuccess(std::string_view command, const Json::Value& result,
                 bool jsonLines, const char* streamArrayField) {
  if (jsonLines && streamArrayField != nullptr &&
      result.isObject() && result.isMember(streamArrayField) &&
      result[streamArrayField].isArray()) {
    for (const auto& entry : result[streamArrayField]) {
      std::cout << writeCompactJson(entry) << '\n';
    }
    std::cout << std::flush;
    return;
  }
  Json::Value envelope(Json::objectValue);
  envelope["schemaVersion"] = kCliEnvelopeSchemaVersion;
  envelope["ok"] = true;
  envelope["command"] = std::string(command);
  envelope["result"] = result;
  std::cout << writeCompactJson(envelope) << '\n' << std::flush;
}

void emitError(std::string_view command, std::string_view code,
               std::string_view message) {
  Json::Value envelope(Json::objectValue);
  envelope["schemaVersion"] = kCliEnvelopeSchemaVersion;
  envelope["ok"] = false;
  if (!command.empty()) {
    envelope["command"] = std::string(command);
  }
  Json::Value error(Json::objectValue);
  error["code"] = std::string(code);
  error["message"] = std::string(message);
  envelope["error"] = std::move(error);
  std::cout << writeCompactJson(envelope) << '\n' << std::flush;
}

void emitErrorWithResult(std::string_view command, const Json::Value& result,
                         std::string_view code, std::string_view message) {
  Json::Value envelope(Json::objectValue);
  envelope["schemaVersion"] = kCliEnvelopeSchemaVersion;
  envelope["ok"] = false;
  if (!command.empty()) {
    envelope["command"] = std::string(command);
  }
  envelope["result"] = result;
  Json::Value error(Json::objectValue);
  error["code"] = std::string(code);
  error["message"] = std::string(message);
  envelope["error"] = std::move(error);
  std::cout << writeCompactJson(envelope) << '\n' << std::flush;
}

std::string catalogStatusName(catalog::CatalogInspectionStatus status) {
  using S = catalog::CatalogInspectionStatus;
  switch (status) {
    case S::ok: return "ok";
    case S::invalidPath: return "invalid_path";
    case S::missing: return "missing";
    case S::unsafeSymlink: return "unsafe_symlink";
    case S::notAFile: return "not_a_file";
    case S::unreadable: return "unreadable";
    case S::walUnreadable: return "wal_unreadable";
    case S::journalUnreadable: return "journal_unreadable";
    case S::uninitialized: return "uninitialized";
    case S::invalidSchema: return "invalid_schema";
    case S::needsMigration: return "needs_migration";
    case S::schemaTooNew: return "schema_too_new";
  }
  return "unreadable";
}

bool hasTaggerModelRootEnv() {
#ifdef _WIN32
  const wchar_t* value = _wgetenv(L"TAGGER_MODEL_ROOT");
  return value != nullptr && *value != L'\0';
#else
  const char* value = std::getenv("TAGGER_MODEL_ROOT");
  return value != nullptr && *value != '\0';
#endif
}

double parseRatioFlag(std::string_view value, std::string_view flag) {
  const double parsed = parseDoubleFlag(value, flag);
  if (parsed < 0.0 || parsed > 1.0) {
    throw CliUsageError("invalid_argument",
                        std::string(flag) + " must be within [0, 1]");
  }
  return parsed;
}

double computeRatio(std::uint64_t numerator, std::uint64_t denominator) {
  if (denominator == 0) return 0.0;
  return static_cast<double>(numerator) / static_cast<double>(denominator);
}

void validateJobWaitOptions(std::uint64_t pollMs, std::uint64_t timeoutSec) {
  if (pollMs == 0 || pollMs > 60000) {
    throw CliUsageError("invalid_argument", "--poll-ms must be within [1, 60000]");
  }
  if (timeoutSec > 86400) {
    throw CliUsageError("invalid_argument", "--timeout-sec must be <= 86400");
  }
}

int waitForJob(service::LocalService& service, const std::string& commandName,
               const std::string& jobId, std::uint64_t pollMs,
               std::uint64_t timeoutSec) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(timeoutSec);
  Json::Value req(Json::objectValue);
  req["schemaVersion"] = 1;
  req["id"] = jobId;
  const std::string reqJson = writeCompactJson(req);
  for (;;) {
    const auto res = parseJsonStrict(service.getJobJson(reqJson), "jobs.get");
    const std::string status = res["job"]["status"].asString();
    if (isTerminalJobStatus(status)) {
      emitSuccess(commandName, res, false, nullptr);
      return status == "succeeded" ? 0 : 1;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      emitError(commandName, "wait_timeout",
                "timed out waiting for job " + jobId + " (last status: " + status + ")");
      return 1;
    }
    const auto remaining = deadline - std::chrono::steady_clock::now();
    const auto step = std::min(
        std::chrono::duration_cast<std::chrono::milliseconds>(remaining),
        std::chrono::milliseconds(pollMs));
    if (step.count() > 0) {
      std::this_thread::sleep_for(step);
    }
  }
}

}  // namespace

void printBackendHelp() {
  std::cout << "ALICE local catalog CLI and desktop sidecar\n\nUsage:\n  " << kCliUsage
            << "\n  " << kDoctorUsage
            << "\n  alice-gallery help     (versioned JSON help)"
            << "\n  alice-gallery [--help] (text help, also -h)"
            << "\n  alice-gallery --version (also -V)"
            << "\n  Startup paths accept --option=PATH; -- ends startup option parsing."
            << "\n\nFor desktop integrations only (NDJSON over stdin/stdout):\n"
            << "  alice-gallery --stdio --database /absolute/path/catalog.sqlite3 "
               "[--model-repository /absolute/path/repository]\n\nCommands:\n";
  for (const auto command : kCliCommands) std::cout << "  " << command << '\n';
  std::cout << "\nCommands write versioned JSON to stdout.\n";
  for (const auto note : kCliNotes) std::cout << "  " << note << '\n';
  std::cout << "\nRPC methods requiring --confirm-destructive:\n";
  for (const auto method : kDestructiveRpcMethods) std::cout << "  " << method << '\n';
}

bool tryRunAgentCliHelp(const std::vector<std::string>& args) {
  if (!args.empty() && args[0] != "help" && args[0] != "--help" && args[0] != "-h") {
    return false;
  }
  emitSuccess("help", helpResultJson(), false, nullptr);
  return true;
}

std::optional<int> tryRunAgentCliDoctor(const DoctorContext& context,
                                        const std::vector<std::string>& args) {
  if (args.empty() || args[0] != "doctor") {
    return std::nullopt;
  }

  try {
    if (context.hasModelRepositoryOption) {
      throw CliUsageError(
          "invalid_argument",
          "--model-repository cannot be combined with doctor (doctor is strictly "
          "immutable by default and SQL-read-only with --allow-live-wal)");
    }

    auto requireModelIdArg = [&](std::size_t& idx, std::string_view flag) -> std::string {
      const std::string& value = requireNextArg(args, idx, flag);
      if (value.empty() || value.starts_with('-')) {
        throw CliUsageError(
            "invalid_argument",
            std::string(flag) + " requires a non-flag model ID value");
      }
      return value;
    };

    bool requireCatalog = false;
    bool allowLiveWal = false;
    std::optional<std::uint64_t> minImages;
    std::optional<std::uint64_t> minAvailableImages;
    std::vector<std::string> requiredTagModels;
    std::unordered_set<std::string> seenRequiredTagModels;
    std::vector<std::string> requiredEmbeddingModels;
    std::unordered_set<std::string> seenRequiredEmbeddingModels;
    bool requireTextSearch = false;
    std::optional<double> minTagCoverage;
    std::optional<double> minEmbeddingCoverage;

    for (std::size_t i = 1; i < args.size(); ++i) {
      const std::string& flag = args[i];
      if (flag == "--require-catalog") {
        requireCatalog = true;
      } else if (flag == "--allow-live-wal") {
        allowLiveWal = true;
      } else if (flag == "--min-images") {
        if (minImages.has_value()) {
          throw CliUsageError("invalid_argument", "duplicate doctor option: --min-images");
        }
        minImages = parseUnsignedFlag(requireNextArg(args, i, flag), flag);
      } else if (flag == "--min-available-images") {
        if (minAvailableImages.has_value()) {
          throw CliUsageError("invalid_argument",
                              "duplicate doctor option: --min-available-images");
        }
        minAvailableImages = parseUnsignedFlag(requireNextArg(args, i, flag), flag);
      } else if (flag == "--require-tag-model") {
        std::string id = requireModelIdArg(i, flag);
        if (seenRequiredTagModels.insert(id).second) {
          requiredTagModels.push_back(std::move(id));
        }
      } else if (flag == "--require-embedding-model") {
        std::string id = requireModelIdArg(i, flag);
        if (seenRequiredEmbeddingModels.insert(id).second) {
          requiredEmbeddingModels.push_back(std::move(id));
        }
      } else if (flag == "--require-text-search") {
        requireTextSearch = true;
      } else if (flag == "--min-tag-coverage") {
        if (minTagCoverage.has_value()) {
          throw CliUsageError("invalid_argument",
                              "duplicate doctor option: --min-tag-coverage");
        }
        minTagCoverage = parseRatioFlag(requireNextArg(args, i, flag), flag);
      } else if (flag == "--min-embedding-coverage") {
        if (minEmbeddingCoverage.has_value()) {
          throw CliUsageError("invalid_argument",
                              "duplicate doctor option: --min-embedding-coverage");
        }
        minEmbeddingCoverage = parseRatioFlag(requireNextArg(args, i, flag), flag);
      } else {
        throw CliUsageError("invalid_argument", "unknown doctor option: " + flag);
      }
    }

    const bool hasDatabase = !context.databasePath.empty();
    if (!hasDatabase) {
      if (allowLiveWal) {
        throw CliUsageError("missing_argument", "--allow-live-wal requires --database");
      }
      if (minImages) {
        throw CliUsageError("missing_argument", "--min-images requires --database");
      }
      if (minAvailableImages) {
        throw CliUsageError("missing_argument",
                            "--min-available-images requires --database");
      }
      if (minTagCoverage) {
        throw CliUsageError("missing_argument", "--min-tag-coverage requires --database");
      }
      if (minEmbeddingCoverage) {
        throw CliUsageError("missing_argument",
                            "--min-embedding-coverage requires --database");
      }
    }

    Json::Value checks(Json::arrayValue);
    Json::Value warnings(Json::arrayValue);
    std::vector<std::string> failures;
    auto recordCheck = [&](std::string_view name, bool ok, std::string_view code,
                           std::string_view message) {
      Json::Value entry(Json::objectValue);
      entry["name"] = std::string(name);
      entry["ok"] = ok;
      entry["severity"] = "error";
      entry["code"] = std::string(code);
      entry["message"] = std::string(message);
      checks.append(std::move(entry));
      if (!ok) {
        failures.push_back(std::string(message));
      }
    };
    auto recordWarning = [&](std::string_view code, std::string_view message) {
      Json::Value entry(Json::objectValue);
      entry["code"] = std::string(code);
      entry["message"] = std::string(message);
      warnings.append(std::move(entry));
    };

    // 1. Executable check
    Json::Value executableJson(Json::objectValue);
    bool executableOk = false;
    std::string executablePortablePath;
    if (!context.executablePath.empty()) {
      std::error_code exeEc;
      const auto status = std::filesystem::status(
          core::pathForFilesystem(context.executablePath), exeEc);
      executableOk = !exeEc && status.type() == std::filesystem::file_type::regular;
      try {
        executablePortablePath = core::pathToPortableUtf8(
            context.executablePath.lexically_normal());
      } catch (const std::exception&) {
        executablePortablePath = context.executablePath.string();
      }
    }
    executableJson["path"] = executablePortablePath.empty()
                                 ? Json::Value(Json::nullValue)
                                 : Json::Value(executablePortablePath);
    executableJson["version"] = context.cliVersion;
    executableJson["expectedCatalogSchemaVersion"] =
        catalog::CatalogDatabase::kCurrentSchemaVersion;
    executableJson["ok"] = executableOk;
    recordCheck("executable", executableOk,
                executableOk ? "ok" : "executable_unverified",
                executableOk ? "executable verified"
                             : "unable to verify executable path on disk");

    // 2. Catalog check (strictly read-only; never creates or migrates)
    Json::Value catalogJson(Json::objectValue);
    std::optional<catalog::CatalogInspection> catalogInspection;
    if (!hasDatabase) {
      catalogJson["specified"] = false;
      catalogJson["path"] = Json::Value(Json::nullValue);
      catalogJson["status"] = "not_specified";
      catalogJson["ok"] = !requireCatalog;
      if (requireCatalog) {
        recordCheck("catalog", false, "catalog_not_specified",
                    "no --database path was specified");
      } else {
        recordCheck("catalog", true, "not_specified",
                    "no --database specified; skipped catalog inspection");
      }
    } else {
      catalog::CatalogInspectionOptions inspectOptions;
      inspectOptions.allowLiveWal = allowLiveWal;
      catalogInspection = catalog::CatalogDatabase::inspectReadOnly(
          context.databasePath, inspectOptions);
      const auto& ci = *catalogInspection;
      const bool catalogOk = ci.status == catalog::CatalogInspectionStatus::ok;
      catalogJson["specified"] = true;
      catalogJson["path"] = core::pathToPortableUtf8(ci.path);
      catalogJson["status"] = catalogStatusName(ci.status);
      catalogJson["ok"] = catalogOk;
      catalogJson["readMode"] =
          ci.readMode.empty() ? Json::Value(Json::nullValue) : Json::Value(ci.readMode);
      catalogJson["strictlyImmutable"] = ci.strictlyImmutable;
      catalogJson["exists"] = ci.exists;
      catalogJson["isRegularFile"] = ci.isRegularFile;
      catalogJson["isSymlink"] = ci.isSymlink;
      catalogJson["parentIsSymlink"] = ci.parentIsSymlink;
      catalogJson["ancestorIsSymlink"] = ci.ancestorIsSymlink;
      catalogJson["fileSizeBytes"] = Json::UInt64(ci.fileSizeBytes);
      catalogJson["walExists"] = ci.walExists;
      catalogJson["walSizeBytes"] = Json::UInt64(ci.walSizeBytes);
      catalogJson["shmExists"] = ci.shmExists;
      catalogJson["journalExists"] = ci.journalExists;
      catalogJson["journalSizeBytes"] = Json::UInt64(ci.journalSizeBytes);
      catalogJson["schemaVersion"] = ci.schemaVersion;
      catalogJson["expectedSchemaVersion"] = ci.expectedSchemaVersion;
      catalogJson["needsMigration"] =
          ci.status == catalog::CatalogInspectionStatus::needsMigration;
      catalogJson["imageCount"] = Json::UInt64(ci.imageCount);
      catalogJson["availableImageCount"] = Json::UInt64(ci.availableImageCount);
      catalogJson["missingImageCount"] = Json::UInt64(ci.missingImageCount);
      catalogJson["collectionCount"] = Json::UInt64(ci.collectionCount);
      catalogJson["taggedImageCount"] = Json::UInt64(ci.taggedImageCount);
      catalogJson["tagCoverageRatio"] = computeRatio(ci.taggedImageCount, ci.imageCount);
      if (!ci.errorMessage.empty()) {
        catalogJson["errorMessage"] = ci.errorMessage;
      }
      recordCheck("catalog", catalogOk,
                  catalogOk ? "ok" : ("catalog_" + catalogStatusName(ci.status)),
                  catalogOk ? "catalog verified read-only" : ci.errorMessage);
    }

    // 3. Model root & installed models inspection (strictly read-only)
    Json::Value modelsJson(Json::objectValue);
    std::optional<std::filesystem::path> modelRoot;
    std::string modelRootSource = context.explicitModelRoot
                                      ? "explicit"
                                      : (hasTaggerModelRootEnv() ? "TAGGER_MODEL_ROOT"
                                                                 : "platform_default");
    std::string modelRootError;
    try {
      modelRoot = context.explicitModelRoot
                      ? context.explicitModelRoot->lexically_normal()
                      : inference::currentPlatformModelRoot();
    } catch (const std::exception& error) {
      modelRootError = error.what();
    }

    bool modelRootExists = false;
    bool modelRootIsDir = false;
    bool modelRootIsSymlink = false;
    bool modelRootValid = false;

    const std::vector<inference::InferenceBackend> supportedBackends{
        inference::InferenceBackend::tensorRt,
        inference::InferenceBackend::windowsMl,
        inference::InferenceBackend::onnxCuda,
        inference::InferenceBackend::onnxCpu};

    inference::ModelRegistryDiagnostics tagDiag;
    inference::EmbeddingRegistryDiagnostics embDiag;
    std::optional<inference::ModelRegistry> tagRegistry;
    std::optional<inference::EmbeddingModelRegistry> embRegistry;

    if (!modelRoot) {
      modelsJson["root"] = Json::Value(Json::nullValue);
      modelsJson["rootSource"] = modelRootSource;
      modelsJson["rootExists"] = false;
      modelsJson["rootIsDirectory"] = false;
      modelsJson["rootIsSymlink"] = false;
      modelsJson["status"] = "unresolved";
      recordCheck("model_root", false, "model_root_unresolved",
                  "failed to resolve model root: " + modelRootError);
    } else {
      modelsJson["root"] = core::pathToPortableUtf8(*modelRoot);
      modelsJson["rootSource"] = modelRootSource;
      std::error_code rootEc;
      const auto rootStatus = std::filesystem::symlink_status(
          core::pathForFilesystem(*modelRoot), rootEc);
      if (!rootEc && rootStatus.type() != std::filesystem::file_type::not_found) {
        modelRootExists = true;
        modelRootIsSymlink =
            rootStatus.type() == std::filesystem::file_type::symlink;
        modelRootIsDir =
            !modelRootIsSymlink &&
            rootStatus.type() == std::filesystem::file_type::directory;
      } else if (rootEc &&
                 rootEc.default_error_condition() !=
                     std::make_error_condition(std::errc::no_such_file_or_directory) &&
                 rootEc.default_error_condition() !=
                     std::make_error_condition(std::errc::not_a_directory)) {
        modelRootError = rootEc.message();
      }
      modelsJson["rootExists"] = modelRootExists;
      modelsJson["rootIsDirectory"] = modelRootIsDir;
      modelsJson["rootIsSymlink"] = modelRootIsSymlink;

      if (!modelRootError.empty()) {
        modelsJson["status"] = "unreadable";
        recordCheck("model_root", false, "model_root_unreadable",
                    "failed to inspect model root: " + modelRootError);
      } else if (modelRootExists && !modelRootIsDir) {
        modelsJson["status"] = "invalid_root";
        recordCheck("model_root", false, "model_root_invalid",
                    modelRootIsSymlink ? "model root must not be a symlink"
                                       : "model root path is not a directory");
      } else {
        modelRootValid = true;
        try {
          tagRegistry = inference::ModelRegistry::inspectReadOnly(
              *modelRoot, supportedBackends, tagDiag);
          embRegistry =
              inference::EmbeddingModelRegistry::loadIsolated(*modelRoot, &embDiag);
          recordCheck("model_root", true, "ok",
                      modelRootExists
                          ? "model root verified read-only"
                          : "model root does not exist yet (no models installed)");
        } catch (const std::exception& error) {
          modelRootValid = false;
          modelsJson["status"] = "unreadable";
          recordCheck("model_root", false, "model_root_unreadable",
                      std::string("failed to inspect installed models: ") +
                          error.what());
        }
      }
    }

    const std::uint64_t totalCatalogImages =
        catalogInspection ? catalogInspection->imageCount : 0;
    const bool catalogHasValidData =
        catalogInspection &&
        (catalogInspection->status == catalog::CatalogInspectionStatus::ok ||
         catalogInspection->status ==
             catalog::CatalogInspectionStatus::needsMigration);

    // Build merged tagging models coverage
    struct TagModelMerged {
      std::string modelId;
      std::string revision;
      bool installed = false;
      std::uint64_t tagCount = 0;
      std::uint64_t activeImageCount = 0;
    };
    std::map<std::pair<std::string, std::string>, TagModelMerged> mergedTagModels;
    if (tagRegistry) {
      for (const auto& pkg : tagRegistry->packages()) {
        const auto key =
            std::make_pair(pkg.manifest.modelId, pkg.manifest.semanticModelRevision);
        auto& item = mergedTagModels[key];
        item.modelId = pkg.manifest.modelId;
        item.revision = pkg.manifest.semanticModelRevision;
        item.installed = true;
        item.tagCount = pkg.manifest.tagCount;
      }
    }
    if (catalogHasValidData) {
      for (const auto& cov : catalogInspection->taggingModels) {
        const auto key = std::make_pair(cov.modelId, cov.revision);
        auto& item = mergedTagModels[key];
        item.modelId = cov.modelId;
        item.revision = cov.revision;
        item.activeImageCount = cov.activeImageCount;
      }
    }

    Json::Value taggingJson(Json::objectValue);
    Json::Value taggingModelsArr(Json::arrayValue);
    std::size_t installedTagModelCount = 0;
    std::unordered_set<std::string> installedTagModelIds;
    for (const auto& [key, item] : mergedTagModels) {
      if (item.installed) {
        ++installedTagModelCount;
        installedTagModelIds.insert(item.modelId);
      }
      Json::Value entry(Json::objectValue);
      entry["modelId"] = item.modelId;
      entry["revision"] = item.revision;
      entry["installed"] = item.installed;
      entry["tagCount"] = Json::UInt64(item.tagCount);
      entry["activeImageCount"] = Json::UInt64(item.activeImageCount);
      entry["coverageRatio"] =
          computeRatio(item.activeImageCount, totalCatalogImages);
      taggingModelsArr.append(std::move(entry));
    }
    Json::Value tagIssuesArr(Json::arrayValue);
    for (const auto& issue : tagDiag.issues) {
      Json::Value entry(Json::objectValue);
      entry["code"] = issue.code;
      if (issue.modelId) entry["modelId"] = *issue.modelId;
      if (issue.revision) entry["revision"] = *issue.revision;
      tagIssuesArr.append(std::move(entry));
    }
    taggingJson["installedCount"] = Json::UInt64(installedTagModelCount);
    taggingJson["invalidPackageCount"] = Json::UInt64(tagDiag.invalidPackageCount);
    taggingJson["issues"] = std::move(tagIssuesArr);
    taggingJson["models"] = std::move(taggingModelsArr);
    if (tagDiag.invalidPackageCount > 0) {
      recordWarning("invalid_tagging_model_packages",
                    std::to_string(tagDiag.invalidPackageCount) +
                        " invalid or duplicate tagging model package(s) in model root");
    }

    // Build merged embedding models coverage
    struct EmbModelMerged {
      std::string modelId;
      std::string modelRevision;
      std::string displayName;
      std::size_t expectedDimension = 0;
      std::size_t storedMinDimension = 0;
      std::size_t storedMaxDimension = 0;
      bool storedDimensionMismatch = false;
      std::string defaultQuantization;
      std::string quantization;
      bool installed = false;
      bool supportsTextSearch = false;
      bool supportsImageSearch = false;
      std::uint64_t indexedImageCount = 0;
    };
    std::map<std::pair<std::string, std::string>, EmbModelMerged> mergedEmbModels;
    if (embRegistry) {
      for (const auto& pkg : embRegistry->packages()) {
        const auto key =
            std::make_pair(pkg.manifest.modelId, pkg.manifest.revision);
        auto& item = mergedEmbModels[key];
        item.modelId = pkg.manifest.modelId;
        item.modelRevision = pkg.manifest.revision;
        item.displayName = pkg.manifest.displayName;
        item.expectedDimension = pkg.manifest.dimension.value_or(0);
        item.defaultQuantization =
            std::string(inference::embeddingQuantizationName(
                pkg.manifest.defaultQuantization));
        item.quantization = item.defaultQuantization;
        item.installed = true;
        item.supportsTextSearch = pkg.supportsTextSearch();
        item.supportsImageSearch = true;
      }
    }
    if (catalogHasValidData) {
      for (const auto& indexed : catalogInspection->embeddingModels) {
        const auto key = std::make_pair(indexed.modelId, indexed.modelRevision);
        auto& item = mergedEmbModels[key];
        item.modelId = indexed.modelId;
        item.modelRevision = indexed.modelRevision;
        if (item.displayName.empty()) item.displayName = indexed.modelId;
        item.storedMinDimension = indexed.dimension;
        item.storedMaxDimension = indexed.maxDimension;
        item.storedDimensionMismatch = indexed.hasDimensionMismatch;
        if (indexed.imageCount > 0 || item.quantization.empty()) {
          item.quantization = std::string(
              inference::embeddingQuantizationName(indexed.quantization));
        }
        item.indexedImageCount = indexed.imageCount;
      }
    }

    Json::Value embeddingsJson(Json::objectValue);
    Json::Value embModelsArr(Json::arrayValue);
    std::size_t installedEmbModelCount = 0;
    std::size_t textSearchReadyCount = 0;
    std::unordered_set<std::string> installedEmbModelIds;
    std::unordered_set<std::string> textSearchReadyEmbIds;
    std::unordered_set<std::string> indexedTextSearchEmbIds;
    std::map<std::string, double> bestCoverageByEmbId;
    double bestInstalledEmbCoverage = 0.0;
    double bestTextSearchEmbCoverage = 0.0;
    bool hasIndexedTextSearchModel = false;

    for (const auto& [key, item] : mergedEmbModels) {
      const bool manifestDimensionMismatch =
          item.installed && item.expectedDimension > 0 &&
          item.indexedImageCount > 0 &&
          (item.storedMinDimension != item.expectedDimension ||
           item.storedMaxDimension != item.expectedDimension);
      const bool dimensionConsistent =
          !item.storedDimensionMismatch && !manifestDimensionMismatch;
      if (!dimensionConsistent) {
        std::string detail =
            "embedding dimension mismatch for " + item.modelId + "@" +
            item.modelRevision + " (stored " +
            std::to_string(item.storedMinDimension) + ".." +
            std::to_string(item.storedMaxDimension);
        if (item.expectedDimension > 0) {
          detail += ", manifest expects " + std::to_string(item.expectedDimension);
        }
        detail += ")";
        recordCheck("embedding_dimensions:" + item.modelId + "@" + item.modelRevision,
                    false, "embedding_dimension_mismatch", detail);
      }

      const double ratio =
          dimensionConsistent
              ? computeRatio(item.indexedImageCount, totalCatalogImages)
              : 0.0;
      if (item.installed) {
        ++installedEmbModelCount;
        installedEmbModelIds.insert(item.modelId);
        if (dimensionConsistent) {
          bestInstalledEmbCoverage = std::max(bestInstalledEmbCoverage, ratio);
          auto it = bestCoverageByEmbId.find(item.modelId);
          if (it == bestCoverageByEmbId.end() || ratio > it->second) {
            bestCoverageByEmbId[item.modelId] = ratio;
          }
          if (item.supportsTextSearch) {
            ++textSearchReadyCount;
            textSearchReadyEmbIds.insert(item.modelId);
            bestTextSearchEmbCoverage = std::max(bestTextSearchEmbCoverage, ratio);
            if (item.indexedImageCount > 0) {
              hasIndexedTextSearchModel = true;
              indexedTextSearchEmbIds.insert(item.modelId);
            }
          }
        }
      }
      const std::size_t reportedDimension =
          item.expectedDimension > 0 ? item.expectedDimension
                                     : item.storedMinDimension;
      Json::Value entry(Json::objectValue);
      entry["modelId"] = item.modelId;
      entry["modelRevision"] = item.modelRevision;
      entry["displayName"] = item.displayName;
      entry["dimension"] = Json::UInt64(reportedDimension);
      entry["storedMinDimension"] = Json::UInt64(item.storedMinDimension);
      entry["storedMaxDimension"] = Json::UInt64(item.storedMaxDimension);
      entry["dimensionConsistent"] = dimensionConsistent;
      entry["quantization"] = item.quantization;
      if (!item.defaultQuantization.empty()) {
        entry["defaultQuantization"] = item.defaultQuantization;
      }
      entry["installed"] = item.installed;
      entry["supportsTextSearch"] = item.supportsTextSearch;
      entry["supportsImageSearch"] = item.supportsImageSearch;
      entry["indexedImageCount"] = Json::UInt64(item.indexedImageCount);
      entry["coverageRatio"] = ratio;
      embModelsArr.append(std::move(entry));
    }
    Json::Value embIssuesArr(Json::arrayValue);
    for (const auto& issue : embDiag.issues) {
      Json::Value entry(Json::objectValue);
      entry["code"] = issue.code;
      entry["path"] = issue.path;
      entry["message"] = issue.message;
      embIssuesArr.append(std::move(entry));
    }
    embeddingsJson["installedCount"] = Json::UInt64(installedEmbModelCount);
    embeddingsJson["textSearchReadyCount"] = Json::UInt64(textSearchReadyCount);
    embeddingsJson["invalidPackageCount"] =
        Json::UInt64(embDiag.invalidPackageCount);
    embeddingsJson["issues"] = std::move(embIssuesArr);
    embeddingsJson["models"] = std::move(embModelsArr);
    if (embDiag.invalidPackageCount > 0) {
      recordWarning(
          "invalid_embedding_model_packages",
          std::to_string(embDiag.invalidPackageCount) +
              " invalid or duplicate embedding model package(s) in model root");
    }

    if (modelRootValid) {
      modelsJson["status"] =
          (tagDiag.invalidPackageCount == 0 && embDiag.invalidPackageCount == 0)
              ? "ok"
              : "degraded";
    }
    modelsJson["tagging"] = std::move(taggingJson);
    modelsJson["embeddings"] = std::move(embeddingsJson);

    // 4. Optional expectation checks
    if (minImages) {
      const bool ok =
          catalogHasValidData && catalogInspection->imageCount >= *minImages;
      recordCheck("min_images", ok, ok ? "ok" : "insufficient_images",
                  ok ? "catalog image count meets requirement"
                     : ("expected at least " + std::to_string(*minImages) +
                        " image(s), found " +
                        std::to_string(catalogHasValidData
                                           ? catalogInspection->imageCount
                                           : 0)));
    }
    if (minAvailableImages) {
      const bool ok = catalogHasValidData &&
                      catalogInspection->availableImageCount >= *minAvailableImages;
      recordCheck(
          "min_available_images", ok,
          ok ? "ok" : "insufficient_available_images",
          ok ? "available image count meets requirement"
             : ("expected at least " + std::to_string(*minAvailableImages) +
                " available image(s), found " +
                std::to_string(catalogHasValidData
                                   ? catalogInspection->availableImageCount
                                   : 0)));
    }
    for (const std::string& modelId : requiredTagModels) {
      const bool ok = installedTagModelIds.contains(modelId);
      recordCheck("require_tag_model:" + modelId, ok,
                  ok ? "ok" : "tag_model_missing",
                  ok ? ("tagging model installed: " + modelId)
                     : ("required tagging model is not installed: " + modelId));
    }
    for (const std::string& modelId : requiredEmbeddingModels) {
      const bool ok = installedEmbModelIds.contains(modelId);
      recordCheck("require_embedding_model:" + modelId, ok,
                  ok ? "ok" : "embedding_model_missing",
                  ok ? ("embedding model installed: " + modelId)
                     : ("required embedding model is not installed: " + modelId));
    }
    if (requireTextSearch) {
      const bool needsIndexedImages =
          hasDatabase && catalogHasValidData && totalCatalogImages > 0;
      bool hasInstalledTextModel = false;
      bool hasIndexedTextModel = false;
      if (!requiredEmbeddingModels.empty()) {
        for (const std::string& modelId : requiredEmbeddingModels) {
          if (textSearchReadyEmbIds.contains(modelId)) {
            hasInstalledTextModel = true;
          }
          if (indexedTextSearchEmbIds.contains(modelId)) {
            hasIndexedTextModel = true;
          }
        }
      } else {
        hasInstalledTextModel = textSearchReadyCount > 0;
        hasIndexedTextModel = hasIndexedTextSearchModel;
      }
      const bool ok =
          hasInstalledTextModel && (!needsIndexedImages || hasIndexedTextModel);
      std::string code = "ok";
      std::string msg = "text search embedding model ready";
      if (!hasInstalledTextModel) {
        code = "text_search_model_missing";
        msg = requiredEmbeddingModels.empty()
                  ? "no installed embedding model supports text search"
                  : "none of the required embedding models support text search";
      } else if (needsIndexedImages && !hasIndexedTextModel) {
        code = "text_search_not_indexed";
        msg = requiredEmbeddingModels.empty()
                  ? "installed text-search embedding model has 0 indexed images in catalog"
                  : "required text-search embedding model has 0 indexed images in catalog";
      }
      recordCheck("require_text_search", ok, code, msg);
    }
    if (minTagCoverage) {
      const double actual =
          catalogHasValidData
              ? computeRatio(catalogInspection->taggedImageCount,
                             catalogInspection->imageCount)
              : 0.0;
      const bool ok = catalogHasValidData && actual >= *minTagCoverage;
      recordCheck("min_tag_coverage", ok,
                  ok ? "ok" : "insufficient_tag_coverage",
                  ok ? "tag coverage meets threshold"
                     : ("tag coverage " + std::to_string(actual) +
                        " is below required " + std::to_string(*minTagCoverage)));
    }
    if (minEmbeddingCoverage) {
      if (!requiredEmbeddingModels.empty()) {
        for (const std::string& modelId : requiredEmbeddingModels) {
          const auto it = bestCoverageByEmbId.find(modelId);
          const double actual = it == bestCoverageByEmbId.end() ? 0.0 : it->second;
          const bool ok =
              catalogHasValidData && it != bestCoverageByEmbId.end() &&
              actual >= *minEmbeddingCoverage;
          recordCheck(
              "min_embedding_coverage:" + modelId, ok,
              ok ? "ok" : "insufficient_embedding_coverage",
              ok ? ("embedding coverage meets threshold for " + modelId)
                 : ("embedding coverage for " + modelId + " (" +
                    std::to_string(actual) + ") is below required " +
                    std::to_string(*minEmbeddingCoverage)));
        }
      } else {
        const double actual =
            requireTextSearch ? bestTextSearchEmbCoverage : bestInstalledEmbCoverage;
        const bool hasCandidate = requireTextSearch ? (textSearchReadyCount > 0)
                                                    : (installedEmbModelCount > 0);
        const bool ok =
            catalogHasValidData && hasCandidate && actual >= *minEmbeddingCoverage;
        recordCheck(
            "min_embedding_coverage", ok,
            ok ? "ok" : "insufficient_embedding_coverage",
            ok ? "embedding coverage meets threshold"
               : ("embedding coverage " + std::to_string(actual) +
                  " is below required " + std::to_string(*minEmbeddingCoverage)));
      }
    }

    const bool ready = failures.empty();
    const bool strictlyImmutable =
        !catalogInspection || catalogInspection->strictlyImmutable;
    Json::Value result(Json::objectValue);
    result["status"] = !ready ? "failed" : (warnings.empty() ? "ok" : "degraded");
    result["ready"] = ready;
    result["readOnly"] = strictlyImmutable;
    result["sqlReadOnly"] = true;
    result["strictlyImmutable"] = strictlyImmutable;
    result["executable"] = std::move(executableJson);
    result["catalog"] = std::move(catalogJson);
    result["models"] = std::move(modelsJson);
    result["checks"] = std::move(checks);
    result["warnings"] = std::move(warnings);

    if (ready) {
      emitSuccess("doctor", result, false, nullptr);
      return 0;
    }
    std::string combined;
    for (std::size_t i = 0; i < failures.size(); ++i) {
      if (i > 0) combined += "; ";
      combined += failures[i];
    }
    emitErrorWithResult("doctor", result, "diagnostics_failed", combined);
    return 1;
  } catch (const CliUsageError& error) {
    emitError("doctor", error.code(), error.what());
    return 2;
  } catch (const std::invalid_argument& error) {
    emitError("doctor", "invalid_params", error.what());
    return 2;
  } catch (const std::exception& error) {
    emitError("doctor", "internal_error", error.what());
    return 1;
  }
}

int runAgentCli(service::LocalService& service,
                const std::vector<std::string>& args) {
  std::string commandName;
  try {
    if (tryRunAgentCliHelp(args)) return 0;

    const std::string& group = args[0];
    if (group == "health") {
      commandName = "health";
      if (args.size() != 1) {
        throw CliUsageError("invalid_argument", "health does not accept extra arguments");
      }
      emitSuccess(commandName, parseJsonStrict(service.healthJson(), "health"),
                  false, nullptr);
      return 0;
    }

    if (group == "collections") {
      if (args.size() < 2 || args[1] != "list") {
        throw CliUsageError("unknown_command", "usage: collections list [--json-lines]");
      }
      commandName = "collections list";
      bool jsonLines = false;
      for (std::size_t i = 2; i < args.size(); ++i) {
        if (args[i] == "--json-lines") {
          jsonLines = true;
        } else {
          throw CliUsageError("invalid_argument", "unknown option: " + args[i]);
        }
      }
      emitSuccess(commandName,
                  parseJsonStrict(service.listCollectionsJson(), "collections"),
                  jsonLines, "collections");
      return 0;
    }

    if (group == "models") {
      if (args.size() < 2 || args[1] != "list") {
        throw CliUsageError("unknown_command", "usage: models list [--json-lines]");
      }
      commandName = "models list";
      bool jsonLines = false;
      for (std::size_t i = 2; i < args.size(); ++i) {
        if (args[i] == "--json-lines") {
          jsonLines = true;
        } else {
          throw CliUsageError("invalid_argument", "unknown option: " + args[i]);
        }
      }
      emitSuccess(commandName,
                  parseJsonStrict(service.listModelsJson(), "models"),
                  jsonLines, "models");
      return 0;
    }

    if (group == "tags") {
      if (args.size() < 3 || args[1] != "search") {
        throw CliUsageError("unknown_command",
                            "usage: tags search <query> [--limit N] [--json-lines]");
      }
      commandName = "tags search";
      const std::string& queryText = args[2];
      std::uint64_t limit = 20;
      bool jsonLines = false;
      for (std::size_t i = 3; i < args.size(); ++i) {
        if (args[i] == "--limit") {
          limit = parseUnsignedFlag(requireNextArg(args, i, "--limit"), "--limit");
        } else if (args[i] == "--json-lines") {
          jsonLines = true;
        } else {
          throw CliUsageError("invalid_argument", "unknown option: " + args[i]);
        }
      }
      Json::Value req(Json::objectValue);
      req["schemaVersion"] = 1;
      req["query"] = queryText;
      req["limit"] = Json::UInt64(limit);
      const auto res = parseJsonStrict(
          service.searchTagsJson(writeCompactJson(req)), "tags.search");
      emitSuccess(commandName, res, jsonLines, "tags");
      return 0;
    }

    if (group == "images") {
      if (args.size() < 2) {
        throw CliUsageError("unknown_command",
                            "usage: images <query|tags|tags-batch|previews> [options]");
      }
      const std::string& sub = args[1];
      if (sub == "tags") {
        commandName = "images tags";
        if (args.size() != 3) {
          throw CliUsageError("invalid_argument", "usage: images tags <image-id>");
        }
        Json::Value req(Json::objectValue);
        req["schemaVersion"] = 1;
        req["imageId"] = args[2];
        const auto res = parseJsonStrict(
            service.getImageTagsJson(writeCompactJson(req)), "images.tags.get");
        emitSuccess(commandName, res, false, nullptr);
        return 0;
      }
      if (sub == "tags-batch" || sub == "previews") {
        commandName = "images " + sub;
        const bool previews = sub == "previews";
        const Json::ArrayIndex maxIds = previews ? 24 : 100;
        Json::Value ids(Json::arrayValue);
        std::unordered_set<std::string> seen;
        std::string profile = "balanced";
        bool jsonLines = false;
        for (std::size_t i = 2; i < args.size(); ++i) {
          const auto& arg = args[i];
          if (arg == "--json-lines") {
            jsonLines = true;
          } else if (previews && arg == "--profile") {
            profile = requireNextArg(args, i, arg);
          } else if (arg.starts_with('-')) {
            throw CliUsageError("invalid_argument", "unknown option: " + arg);
          } else if (seen.insert(arg).second) {
            core::requireUuidV7(arg, "image ID");
            ids.append(arg);
            if (ids.size() > maxIds) {
              throw CliUsageError("invalid_argument", commandName + " accepts at most " +
                                  std::to_string(maxIds) + " unique image IDs");
            }
          }
        }
        if (ids.empty()) {
          throw CliUsageError("missing_argument", commandName + " requires image IDs");
        }
        Json::Value req(Json::objectValue);
        req["schemaVersion"] = 1;
        req["imageIds"] = std::move(ids);
        if (previews) req["profile"] = profile;
        const auto payload = writeCompactJson(req);
        const auto res = parseJsonStrict(
            previews ? service.prepareThumbnailPathsJson(payload)
                     : service.getImageTagsBatchJson(payload),
            commandName);
        emitSuccess(commandName, res, jsonLines, "items");
        return 0;
      }
      if (sub == "query") {
        commandName = "images query";
        Json::Value query(Json::objectValue);
        Json::Value tagAll(Json::arrayValue);
        Json::Value tagAny(Json::arrayValue);
        Json::Value tagNone(Json::arrayValue);
        std::optional<std::string> filenameText;
        std::optional<std::string> cursorToken;
        std::optional<std::string> filenameMatch;
        std::string sortField = "importedAt";
        std::string sortDirection = "desc";
        std::uint64_t limit = 50;
        bool compact = false;
        bool jsonLines = false;

        for (std::size_t i = 2; i < args.size(); ++i) {
          const std::string& flag = args[i];
          if (flag == "--collection") {
            query["collectionId"] = requireNextArg(args, i, flag);
          } else if (flag == "--filename") {
            filenameText = requireNextArg(args, i, flag);
          } else if (flag == "--match") {
            filenameMatch = requireNextArg(args, i, flag);
          } else if (flag == "--text") {
            query["textQuery"] = requireNextArg(args, i, flag);
          } else if (flag == "--favorite") {
            query["favorite"] = parseBoolFlag(requireNextArg(args, i, flag), flag);
          } else if (flag == "--min-rating") {
            query["minimumRating"] = Json::UInt64(
                parseUnsignedFlag(requireNextArg(args, i, flag), flag));
          } else if (flag == "--max-rating") {
            query["maximumRating"] = Json::UInt64(
                parseUnsignedFlag(requireNextArg(args, i, flag), flag));
          } else if (flag == "--has-note") {
            query["hasNote"] = parseBoolFlag(requireNextArg(args, i, flag), flag);
          } else if (flag == "--has-generation-metadata") {
            query["hasGenerationMetadata"] =
                parseBoolFlag(requireNextArg(args, i, flag), flag);
          } else if (flag == "--generator") {
            query["generator"] = requireNextArg(args, i, flag);
          } else if (flag == "--tag-all") {
            tagAll.append(requireNextArg(args, i, flag));
          } else if (flag == "--tag-any") {
            tagAny.append(requireNextArg(args, i, flag));
          } else if (flag == "--tag-none") {
            tagNone.append(requireNextArg(args, i, flag));
          } else if (flag == "--orientation") {
            query["orientation"] = requireNextArg(args, i, flag);
          } else if (flag == "--sort") {
            sortField = requireNextArg(args, i, flag);
          } else if (flag == "--direction") {
            sortDirection = requireNextArg(args, i, flag);
          } else if (flag == "--cursor") {
            cursorToken = requireNextArg(args, i, flag);
          } else if (flag == "--limit") {
            limit = parseUnsignedFlag(requireNextArg(args, i, flag), flag);
          } else if (flag == "--compact") {
            compact = true;
          } else if (flag == "--json-lines") {
            jsonLines = true;
          } else {
            throw CliUsageError("invalid_argument", "unknown option: " + flag);
          }
        }
        if (filenameMatch && !filenameText) {
          throw CliUsageError("invalid_argument", "--match requires --filename");
        }
        if (filenameText) {
          Json::Value fn(Json::objectValue);
          fn["match"] = filenameMatch.value_or("substring");
          fn["value"] = *filenameText;
          fn["extensions"] = Json::Value(Json::arrayValue);
          query["filename"] = std::move(fn);
        }
        if (!tagAll.empty() || !tagAny.empty() || !tagNone.empty()) {
          Json::Value tags(Json::objectValue);
          tags["all"] = std::move(tagAll);
          tags["any"] = std::move(tagAny);
          tags["none"] = std::move(tagNone);
          tags["sources"] = Json::Value(Json::arrayValue);
          query["tags"] = std::move(tags);
        }
        Json::Value sort(Json::objectValue);
        sort["field"] = sortField;
        sort["direction"] = sortDirection;
        query["sort"] = std::move(sort);
        query["limit"] = Json::UInt64(limit);

        Json::Value req(Json::objectValue);
        req["schemaVersion"] = 1;
        req["query"] = std::move(query);
        if (cursorToken) {
          req["cursor"] = *cursorToken;
        }
        auto res = parseJsonStrict(
            service.queryImagesJson(writeCompactJson(req)), "images.query");
        if (compact) res = compactSearchResult(std::move(res), false);
        emitSuccess(commandName, res, jsonLines, "items");
        return 0;
      }
      throw CliUsageError("unknown_command",
                          "unknown images subcommand: " + sub);
    }

    if (group == "embeddings") {
      if (args.size() < 2) {
        throw CliUsageError("unknown_command",
                            "usage: embeddings <models|missing|search|clusters|index> [options]");
      }
      const std::string& sub = args[1];
      if (sub == "models") {
        commandName = "embeddings models";
        bool jsonLines = false;
        for (std::size_t i = 2; i < args.size(); ++i) {
          if (args[i] == "--json-lines") {
            jsonLines = true;
          } else {
            throw CliUsageError("invalid_argument", "unknown option: " + args[i]);
          }
        }
        const auto res = parseJsonStrict(service.listEmbeddingModelsJson(),
                                         "embeddings.models.list");
        emitSuccess(commandName, res, jsonLines, "models");
        return 0;
      }
      if (sub == "missing") {
        commandName = "embeddings missing";
        std::string modelId;
        std::string modelRevision;
        std::optional<std::string> collectionId;
        std::uint64_t limit = 256;
        bool jsonLines = false;
        for (std::size_t i = 2; i < args.size(); ++i) {
          const std::string& flag = args[i];
          if (flag == "--model") {
            modelId = requireNextArg(args, i, flag);
          } else if (flag == "--revision") {
            modelRevision = requireNextArg(args, i, flag);
          } else if (flag == "--collection") {
            collectionId = requireNextArg(args, i, flag);
          } else if (flag == "--limit") {
            limit = parseUnsignedFlag(requireNextArg(args, i, flag), flag);
          } else if (flag == "--json-lines") {
            jsonLines = true;
          } else {
            throw CliUsageError("invalid_argument", "unknown option: " + flag);
          }
        }
        if (modelId.empty() || modelRevision.empty()) {
          throw CliUsageError("missing_argument",
                              "embeddings missing requires --model and --revision");
        }
        Json::Value req(Json::objectValue);
        req["schemaVersion"] = 1;
        req["modelId"] = modelId;
        req["modelRevision"] = modelRevision;
        if (collectionId) req["collectionId"] = *collectionId;
        req["limit"] = Json::UInt64(limit);
        const auto res = parseJsonStrict(
            service.listMissingEmbeddingsJson(writeCompactJson(req)),
            "embeddings.missing");
        emitSuccess(commandName, res, jsonLines, "imageIds");
        return 0;
      }
      if (sub == "search") {
        commandName = "embeddings search";
        std::string modelId;
        std::string modelRevision;
        Json::Value positiveIds(Json::arrayValue);
        Json::Value negativeIds(Json::arrayValue);
        Json::Value filter(Json::objectValue);
        Json::Value tagAll(Json::arrayValue);
        std::optional<Json::Value> queryVector;
        std::optional<std::string> queryText;
        std::optional<std::string> referenceImagePath;
        std::optional<double> negativeWeight;
        std::optional<double> minScore;
        bool includeSeeds = false;
        std::uint64_t limit = 50;
        bool compact = false;
        bool jsonLines = false;
        bool hasFilter = false;

        for (std::size_t i = 2; i < args.size(); ++i) {
          const std::string& flag = args[i];
          if (flag == "--model") {
            modelId = requireNextArg(args, i, flag);
          } else if (flag == "--revision") {
            modelRevision = requireNextArg(args, i, flag);
          } else if (flag == "--text") {
            queryText = requireNextArg(args, i, flag);
          } else if (flag == "--reference-image") {
            referenceImagePath = requireNextArg(args, i, flag);
          } else if (flag == "--like") {
            positiveIds.append(requireNextArg(args, i, flag));
          } else if (flag == "--dislike") {
            negativeIds.append(requireNextArg(args, i, flag));
          } else if (flag == "--negative-weight") {
            negativeWeight = parseDoubleFlag(requireNextArg(args, i, flag), flag);
          } else if (flag == "--vector") {
            queryVector = parseJsonStrict(requireNextArg(args, i, flag), "--vector");
          } else if (flag == "--collection") {
            filter["collectionId"] = requireNextArg(args, i, flag);
            hasFilter = true;
          } else if (flag == "--tag-all") {
            tagAll.append(requireNextArg(args, i, flag));
            hasFilter = true;
          } else if (flag == "--orientation") {
            filter["orientation"] = requireNextArg(args, i, flag);
            hasFilter = true;
          } else if (flag == "--min-score") {
            minScore = parseDoubleFlag(requireNextArg(args, i, flag), flag);
          } else if (flag == "--include-seeds") {
            includeSeeds = true;
          } else if (flag == "--limit") {
            limit = parseUnsignedFlag(requireNextArg(args, i, flag), flag);
          } else if (flag == "--compact") {
            compact = true;
          } else if (flag == "--json-lines") {
            jsonLines = true;
          } else {
            throw CliUsageError("invalid_argument", "unknown option: " + flag);
          }
        }
        if (modelId.empty() || modelRevision.empty()) {
          throw CliUsageError("missing_argument",
                              "embeddings search requires --model and --revision");
        }
        Json::Value req(Json::objectValue);
        req["schemaVersion"] = 1;
        req["modelId"] = modelId;
        req["modelRevision"] = modelRevision;
        if (queryVector) req["queryVector"] = *queryVector;
        if (queryText) req["queryText"] = *queryText;
        if (referenceImagePath) req["referenceImagePath"] = *referenceImagePath;
        if (!positiveIds.empty()) req["positiveImageIds"] = std::move(positiveIds);
        if (!negativeIds.empty()) req["negativeImageIds"] = std::move(negativeIds);
        if (negativeWeight) req["negativeWeight"] = *negativeWeight;
        if (includeSeeds) req["excludeSeeds"] = false;
        if (minScore) req["minimumScore"] = *minScore;
        if (!tagAll.empty()) {
          Json::Value tags(Json::objectValue);
          tags["all"] = std::move(tagAll);
          tags["any"] = Json::Value(Json::arrayValue);
          tags["none"] = Json::Value(Json::arrayValue);
          tags["sources"] = Json::Value(Json::arrayValue);
          filter["tags"] = std::move(tags);
        }
        if (hasFilter) req["filter"] = std::move(filter);
        req["limit"] = Json::UInt64(limit);

        auto res = parseJsonStrict(
            service.searchSemanticEmbeddingsJson(writeCompactJson(req)),
            "embeddings.search");
        if (compact) res = compactSearchResult(std::move(res), true);
        emitSuccess(commandName, res, jsonLines, compact ? "items" : "hits");
        return 0;
      }
      if (sub == "clusters") {
        commandName = "embeddings clusters";
        std::string modelId;
        std::string modelRevision;
        std::optional<std::string> collectionId;
        std::optional<double> minSimilarity;
        std::optional<std::uint64_t> maxGroupSize;
        std::uint64_t limit = 50;
        bool jsonLines = false;
        for (std::size_t i = 2; i < args.size(); ++i) {
          const std::string& flag = args[i];
          if (flag == "--model") {
            modelId = requireNextArg(args, i, flag);
          } else if (flag == "--revision") {
            modelRevision = requireNextArg(args, i, flag);
          } else if (flag == "--collection") {
            collectionId = requireNextArg(args, i, flag);
          } else if (flag == "--min-similarity") {
            minSimilarity = parseDoubleFlag(requireNextArg(args, i, flag), flag);
          } else if (flag == "--max-group-size") {
            maxGroupSize = parseUnsignedFlag(requireNextArg(args, i, flag), flag);
          } else if (flag == "--limit") {
            limit = parseUnsignedFlag(requireNextArg(args, i, flag), flag);
          } else if (flag == "--json-lines") {
            jsonLines = true;
          } else {
            throw CliUsageError("invalid_argument", "unknown option: " + flag);
          }
        }
        if (modelId.empty() || modelRevision.empty()) {
          throw CliUsageError("missing_argument",
                              "embeddings clusters requires --model and --revision");
        }
        Json::Value req(Json::objectValue);
        req["schemaVersion"] = 1;
        req["modelId"] = modelId;
        req["modelRevision"] = modelRevision;
        if (collectionId) req["collectionId"] = *collectionId;
        if (minSimilarity) req["minimumSimilarity"] = *minSimilarity;
        if (maxGroupSize) req["maxGroupSize"] = Json::UInt64(*maxGroupSize);
        req["limit"] = Json::UInt64(limit);
        const auto res = parseJsonStrict(
            service.findSemanticClustersJson(writeCompactJson(req)),
            "embeddings.clusters");
        emitSuccess(commandName, res, jsonLines, "clusters");
        return 0;
      }
      if (sub == "index") {
        commandName = "embeddings index";
        std::string modelId;
        std::string modelRevision;
        std::optional<std::string> collectionId;
        std::optional<std::uint64_t> batchSize;
        std::optional<std::string> backend;
        bool wait = false;
        std::optional<std::uint64_t> waitPollMs;
        std::optional<std::uint64_t> waitTimeoutSec;
        for (std::size_t i = 2; i < args.size(); ++i) {
          const std::string& flag = args[i];
          if (flag == "--model") {
            modelId = requireNextArg(args, i, flag);
          } else if (flag == "--revision") {
            modelRevision = requireNextArg(args, i, flag);
          } else if (flag == "--collection") {
            collectionId = requireNextArg(args, i, flag);
          } else if (flag == "--batch-size") {
            batchSize = parseUnsignedFlag(requireNextArg(args, i, flag), flag);
          } else if (flag == "--backend") {
            backend = requireNextArg(args, i, flag);
          } else if (flag == "--wait") {
            wait = true;
          } else if (flag == "--poll-ms") {
            waitPollMs = parseUnsignedFlag(requireNextArg(args, i, flag), flag);
          } else if (flag == "--timeout-sec") {
            waitTimeoutSec = parseUnsignedFlag(requireNextArg(args, i, flag), flag);
          } else {
            throw CliUsageError("invalid_argument", "unknown option: " + flag);
          }
        }
        if (modelId.empty() || modelRevision.empty()) {
          throw CliUsageError("missing_argument",
                              "embeddings index requires --model and --revision");
        }
        if (!wait && (waitPollMs || waitTimeoutSec)) {
          throw CliUsageError("invalid_argument", "--poll-ms and --timeout-sec require --wait");
        }
        const auto pollMs = waitPollMs.value_or(200);
        const auto timeoutSec = waitTimeoutSec.value_or(600);
        if (wait) validateJobWaitOptions(pollMs, timeoutSec);

        Json::Value req(Json::objectValue);
        req["schemaVersion"] = 1;
        req["modelId"] = modelId;
        req["modelRevision"] = modelRevision;
        if (collectionId) req["collectionId"] = *collectionId;
        if (batchSize) req["batchSize"] = Json::UInt64(*batchSize);
        if (backend) req["requestedBackend"] = *backend;
        const auto res = parseJsonStrict(
            service.createEmbeddingIndexJobJson(writeCompactJson(req)),
            "embeddings.index");
        if (wait && res.isMember("job") && res["job"]["id"].isString()) {
          return waitForJob(service, commandName, res["job"]["id"].asString(),
                            pollMs, timeoutSec);
        }
        emitSuccess(commandName, res, false, nullptr);
        return 0;
      }
      throw CliUsageError("unknown_command",
                          "unknown embeddings subcommand: " + sub);
    }

    if (group == "jobs") {
      if (args.size() < 2) {
        throw CliUsageError(
            "unknown_command",
            "usage: jobs <list|wait> [options]");
      }
      if (args[1] == "wait") {
        commandName = "jobs wait";
        if (args.size() < 3) {
          throw CliUsageError(
              "missing_argument",
              "usage: jobs wait <job-id> [--poll-ms N] [--timeout-sec N]");
        }
        const std::string& jobId = args[2];
        std::uint64_t pollMs = 200;
        std::uint64_t timeoutSec = 600;
        for (std::size_t i = 3; i < args.size(); ++i) {
          const std::string& flag = args[i];
          if (flag == "--poll-ms") {
            pollMs = parseUnsignedFlag(requireNextArg(args, i, flag), flag);
          } else if (flag == "--timeout-sec") {
            timeoutSec = parseUnsignedFlag(requireNextArg(args, i, flag), flag);
          } else {
            throw CliUsageError("invalid_argument", "unknown option: " + flag);
          }
        }
        validateJobWaitOptions(pollMs, timeoutSec);
        return waitForJob(service, commandName, jobId, pollMs, timeoutSec);
      }
      if (args[1] != "list") {
        throw CliUsageError("unknown_command",
                            "usage: jobs <list|wait> [options]");
      }
      commandName = "jobs list";
      std::optional<std::string> status;
      std::uint64_t limit = 50;
      bool jsonLines = false;
      for (std::size_t i = 2; i < args.size(); ++i) {
        const std::string& flag = args[i];
        if (flag == "--status") {
          status = requireNextArg(args, i, flag);
        } else if (flag == "--limit") {
          limit = parseUnsignedFlag(requireNextArg(args, i, flag), flag);
        } else if (flag == "--json-lines") {
          jsonLines = true;
        } else {
          throw CliUsageError("invalid_argument", "unknown option: " + flag);
        }
      }
      Json::Value req(Json::objectValue);
      req["schemaVersion"] = 1;
      if (status) req["status"] = *status;
      req["limit"] = Json::UInt64(limit);
      const auto res = parseJsonStrict(
          service.listJobsJson(writeCompactJson(req)), "jobs.list");
      emitSuccess(commandName, res, jsonLines, "jobs");
      return 0;
    }

    if (group == "catalog") {
      commandName = "catalog";
      if (args.size() < 2 || args[1] != "relink") {
        throw CliUsageError(
            "missing_argument",
            "usage: catalog relink --from <old-prefix> --to <new-prefix> [--apply] [--no-verify] [--sample-limit N]");
      }
      commandName = "catalog relink";
      std::optional<std::string> oldPrefix;
      std::optional<std::string> newPrefix;
      bool dryRun = true;
      bool verifyDisk = true;
      std::uint64_t sampleLimit = 10;
      for (std::size_t i = 2; i < args.size(); ++i) {
        const std::string& flag = args[i];
        if (flag == "--from") {
          oldPrefix = requireNextArg(args, i, flag);
        } else if (flag == "--to") {
          newPrefix = requireNextArg(args, i, flag);
        } else if (flag == "--apply") {
          dryRun = false;
        } else if (flag == "--no-verify") {
          verifyDisk = false;
        } else if (flag == "--sample-limit") {
          sampleLimit = parseUnsignedFlag(requireNextArg(args, i, flag), flag);
        } else {
          throw CliUsageError("invalid_argument", "unknown option: " + flag);
        }
      }
      if (!oldPrefix || !newPrefix) {
        throw CliUsageError(
            "missing_argument",
            "catalog relink requires --from <old-prefix> and --to <new-prefix>");
      }
      Json::Value req(Json::objectValue);
      req["schemaVersion"] = 1;
      req["oldPrefix"] = *oldPrefix;
      req["newPrefix"] = *newPrefix;
      req["dryRun"] = dryRun;
      req["verifyDisk"] = verifyDisk;
      req["sampleLimit"] = Json::UInt64(sampleLimit);
      const auto res = parseJsonStrict(
          service.relinkPathPrefixJson(writeCompactJson(req)),
          "catalog.relinkPrefix");
      emitSuccess(commandName, res, false, nullptr);
      return 0;
    }

    if (group == "rpc") {
      commandName = "rpc";
      if (args.size() < 2) {
        throw CliUsageError(
            "missing_argument",
            "usage: rpc <method> [--params JSON | --params-file PATH] [--confirm-destructive]");
      }
      const std::string& method = args[1];
      std::optional<std::string> rawParams;
      std::optional<std::string> paramsFile;
      bool confirmDestructive = false;
      for (std::size_t i = 2; i < args.size(); ++i) {
        const std::string& flag = args[i];
        if (flag == "--params" || flag == "--params-file") {
          if (rawParams || paramsFile) {
            throw CliUsageError("invalid_argument", "use only one of --params or --params-file");
          }
          const auto& value = requireNextArg(args, i, flag);
          if (flag == "--params") rawParams = value;
          else paramsFile = value;
        } else if (flag == "--confirm-destructive") {
          confirmDestructive = true;
        } else {
          throw CliUsageError("invalid_argument", "unknown option: " + flag);
        }
      }
      if (isDestructiveRpcMethod(method)) {
        requireDestructiveConfirmation(method, confirmDestructive);
      }
      if (paramsFile) {
        const auto native = core::pathFromPortableUtf8(*paramsFile);
        std::ifstream input(core::pathForFilesystem(native), std::ios::binary);
        if (!input) {
          throw CliUsageError("invalid_argument", "failed to open params file: " + *paramsFile);
        }
        std::ostringstream buffer;
        buffer << input.rdbuf();
        rawParams = buffer.str();
      }

      Json::Value params(Json::objectValue);
      if (rawParams) {
        params = parseJsonStrict(*rawParams, paramsFile ? "--params-file" : "--params");
        if (!params.isObject()) {
          throw CliUsageError("invalid_argument", "rpc params must be a JSON object");
        }
      }
      if (method == "catalog.relinkPrefix" && params.isMember("dryRun") &&
          params["dryRun"].isBool() && !params["dryRun"].asBool()) {
        requireDestructiveConfirmation(method, confirmDestructive);
      }
      Json::Value frame(Json::objectValue);
      frame["v"] = transport::kNdjsonRpcVersion;
      frame["id"] = "018f0000-0000-7000-8000-000000000001";
      frame["method"] = method;
      frame["params"] = std::move(params);

      transport::NdjsonRpcDispatcher dispatcher(service);
      const Json::Value response = parseJsonStrict(
          dispatcher.dispatchLine(writeCompactJson(frame)), "rpc response");
      if (!response["ok"].asBool()) {
        const std::string code = response["error"]["code"].asString();
        const std::string message = response["error"]["message"].asString();
        emitError("rpc " + method, code, message);
        return code == "invalid_params" || code == "method_not_found" ? 2 : 1;
      }
      emitSuccess("rpc " + method, response["result"], false, nullptr);
      return 0;
    }

    throw CliUsageError("unknown_command", "unknown CLI command: " + group);
  } catch (const CliUsageError& error) {
    emitError(commandName, error.code(), error.what());
    return 2;
  } catch (const std::invalid_argument& error) {
    emitError(commandName, "invalid_params", error.what());
    return 2;
  } catch (const std::out_of_range& error) {
    emitError(commandName, "not_found", error.what());
    return 1;
  } catch (const std::exception& error) {
    emitError(commandName, "internal_error", error.what());
    return 1;
  }
}

}  // namespace tagger::backend
