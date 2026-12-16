#pragma once

#include "daemon/http_server.hpp"
#include <memory>
#include <mutex>
#include <string>

namespace cleantv {
namespace daemon {
class HttpStaticAssets {
  public:
    // root holds ui.html.gz, the TV app's page as tools/build_page.py builds it.
    explicit HttpStaticAssets(std::string root);
    // Answers / with the page; false for any other path.
    bool handle(HttpExchange &exchange) const;

  private:
    std::shared_ptr<const std::string> page() const;
    std::string root_;
    mutable std::mutex pageMutex_;
    mutable std::shared_ptr<const std::string> page_;
};
} // namespace daemon
} // namespace cleantv
