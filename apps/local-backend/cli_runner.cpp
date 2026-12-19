#include "cli_runner.hpp"

#include "tagger/core/portable_path.hpp"
#include "tagger/core/uuid.hpp"
#include "tagger/transport/ndjson_rpc.hpp"

#include <json/json.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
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
constexpr std::string_view kCliCommands[] = {
    "help (versioned JSON, no database required)",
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
