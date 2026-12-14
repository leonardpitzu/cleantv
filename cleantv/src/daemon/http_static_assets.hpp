#pragma once

#include "daemon/http_server.hpp"
#include <memory>
#include <mutex>
#include <string>

namespace cleantv {
namespace daemon {
class HttpStaticAssets {
  public:
    // root holds ui.html and the ui/ folder it names.
    explicit HttpStaticAssets(std::string root);
    // Answers / with the TV app's page, its parts inline; false for any other path.
    bool handle(HttpExchange &exchange) const;

  private:
    bool loadUi(std::shared_ptr<const std::string> &page,
                std::shared_ptr<const std::string> &gzipPage,
                std::string &missing) const;
    std::string root_;
    mutable std::mutex uiMutex_;
    mutable bool uiLoaded_ = false;
    mutable bool uiAvailable_ = false;
    mutable std::shared_ptr<const std::string> uiPage_;
    mutable std::shared_ptr<const std::string> uiGzipPage_;
    mutable std::string uiMissing_;
};
} // namespace daemon
} // namespace cleantv
