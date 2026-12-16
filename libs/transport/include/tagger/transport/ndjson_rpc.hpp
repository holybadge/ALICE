#pragma once

#include <cstddef>
#include <functional>
#include <iosfwd>
#include <string>
#include <string_view>

#include "tagger/service/local_service.hpp"

namespace tagger::transport {

inline constexpr int kNdjsonRpcVersion = 1;
inline constexpr std::size_t kDefaultMaximumFrameBytes = 1024 * 1024;

class NdjsonRpcDispatcher {
 public:
  explicit NdjsonRpcDispatcher(
      service::LocalService& service,
      std::size_t maximumFrameBytes = kDefaultMaximumFrameBytes);

  [[nodiscard]] std::string dispatchLine(std::string_view line) const;

  // Responses may arrive concurrently and out of order. Drain pending work at EOF.
  void dispatchStream(std::istream& input,
                      const std::function<void(std::string_view)>& respond,
                      const std::function<void()>& notifyWorkers) const;

 private:
  struct WindowsMlQueue;
  std::string dispatchFrame(std::string_view line, WindowsMlQueue* queue) const;
  service::LocalService& service_;
  std::size_t maximumFrameBytes_;
};

[[nodiscard]] std::string serializeEventFrame(std::string_view event,
                                              std::string_view dataJson);

}  // namespace tagger::transport
