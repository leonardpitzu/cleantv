#include "daemon/http_static_assets.hpp"
#include <cerrno>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace cleantv {
namespace daemon {
namespace {
const size_t kMaximumPageBytes = 4u * 1024u * 1024u;

bool readPage(const std::string &path, std::string &contents) {
    int flags = O_RDONLY;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    const int descriptor = open(path.c_str(), flags);
    if (descriptor < 0)
        return false;
    struct stat info;
    bool ok = fstat(descriptor, &info) == 0 && S_ISREG(info.st_mode) &&
              static_cast<unsigned long long>(info.st_size) <= kMaximumPageBytes;
    contents.clear();
    if (ok) {
        contents.reserve(static_cast<size_t>(info.st_size));
        char buffer[16384];
        for (;;) {
            const ssize_t count = read(descriptor, buffer, sizeof(buffer));
            if (count < 0 && errno == EINTR)
                continue;
            if (count <= 0) {
                ok = count == 0;
                break;
            }
            if (contents.size() + static_cast<size_t>(count) > kMaximumPageBytes) {
                ok = false;
                break;
            }
            contents.append(buffer, static_cast<size_t>(count));
        }
    }
    close(descriptor);
    // Built by tools/build_page.py, so anything else is not the page.
    ok = ok && contents.size() > 2 && static_cast<unsigned char>(contents[0]) == 0x1f &&
         static_cast<unsigned char>(contents[1]) == 0x8b;
    if (!ok)
        contents.clear();
    return ok;
}

const char *const kPageFile = "ui.html.gz";
} // namespace

HttpStaticAssets::HttpStaticAssets(std::string root) : root_(std::move(root)) {}

std::shared_ptr<const std::string> HttpStaticAssets::page() const {
    std::lock_guard<std::mutex> lock(pageMutex_);
    std::string contents;
    if (!page_ && readPage(root_ + "/" + kPageFile, contents))
        page_.reset(new std::string(std::move(contents)));
    return page_;
}

bool HttpStaticAssets::handle(HttpExchange &exchange) const {
    const HttpRequest &request = exchange.request();
    if (request.uri != "/" && request.uri != "/index.html")
        return false;
    if (request.method != "GET" && request.method != "HEAD")
        return false;
    const std::shared_ptr<const std::string> body = page();
    if (!body) {
        return exchange.respond(503,
                                {{"Content-Type", "text/html; charset=utf-8"},
                                 {"Cache-Control", "no-store"},
                                 {"X-Content-Type-Options", "nosniff"},
                                 {"Referrer-Policy", "no-referrer"}},
                                std::string("<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\">"
                                            "<title>cleanTV &middot; page missing</title></head><body>"
                                            "<h1>The app's page is missing</h1><p><code>") +
                                    kPageFile +
                                    "</code> was not found. The server is running, but it has "
                                    "no page to show.</p></body></html>");
    }
    // Gzipped whatever the request asks: the TV's browser takes it, and the
    // daemon carries no deflate code to undo it.
    return exchange.respond(200,
                            {{"Content-Type", "text/html; charset=utf-8"},
                             {"Content-Encoding", "gzip"},
                             {"Cache-Control", "no-store"},
                             {"X-Content-Type-Options", "nosniff"},
                             {"Referrer-Policy", "no-referrer"}}, *body);
}

} // namespace daemon
} // namespace cleantv
