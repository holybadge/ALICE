#pragma once

#include <string>
#include <vector>

#include "tagger/service/local_service.hpp"

namespace tagger::backend {

// Executes a controlled one-shot Agent/Bot CLI command directly against
// LocalService without opening any network port.
// Prints structured versioned JSON (or JSON Lines with --json-lines) to stdout
// and returns 0 on success, 2 on CLI/guard/validation error, or 1 on runtime error.
[[nodiscard]] int runAgentCli(service::LocalService& service,
                              const std::vector<std::string>& args);

}  // namespace tagger::backend
