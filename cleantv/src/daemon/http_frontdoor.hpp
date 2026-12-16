#pragma once

#include "daemon/http_server.hpp"
#include "daemon/http_static_assets.hpp"
#include <string>

namespace cleantv {
namespace daemon {
class TvCore;

// The TV app's routes: the loopback check, the request bodies and the answers.
// What each route does is TvCore's.
class HttpFrontDoor {
  public:
    HttpFrontDoor(const TvCore &core, std::string assetsRoot);
    void handle(HttpExchange &exchange) const;

  private:
    void dispatch(HttpExchange &exchange) const;

    const TvCore &core_;
    HttpStaticAssets staticAssets_;
};
} // namespace daemon
} // namespace cleantv
