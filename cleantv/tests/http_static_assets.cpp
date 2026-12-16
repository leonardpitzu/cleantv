// The TV app's page is read once, as tools/build_page.py built it, and served
// gzipped; nothing else under the assets folder is served.
#include "daemon/http_server.hpp"
#include "daemon/http_static_assets.hpp"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

// Fixture folders are made and removed with the shell; a failure shows in the checks that read them.
static void runShell(const std::string &command) {
    if (std::system(command.c_str()) != 0) {
    }
}


using namespace cleantv::daemon;

namespace {
int failures = 0;
void check(bool condition, const char *what) {
    std::printf("%s %s\n", condition ? "  ok" : "FAIL", what);
    if (!condition) ++failures;
}
void put(const std::string &path, const std::string &text) {
    const size_t slash = path.rfind('/');
    runShell(("mkdir -p '" + path.substr(0, slash) + "'"));
    std::ofstream(path.c_str(), std::ios::binary | std::ios::trunc) << text;
}
bool has(const std::string &text, const std::string &part) { return text.find(part) != std::string::npos; }

struct Answer {
    int status = 0;
    std::string body;
    bool handled = false;
};
Answer get(const HttpStaticAssets &assets, const std::string &uri, bool gzip) {
    HttpRequest request;
    request.method = "GET";
    request.uri = uri;
    request.version = "1.1";
    request.remoteAddress = "127.0.0.1";
    if (gzip) request.headers.push_back({"Accept-Encoding", "gzip"});
    HttpExchange exchange(request, std::string());
    Answer answer;
    answer.handled = assets.handle(exchange);
    answer.status = exchange.responseStatus();
    answer.body = exchange.responseBody();
    return answer;
}
bool gzipped(const std::string &body) {
    return body.size() > 2 && static_cast<unsigned char>(body[0]) == 0x1f && static_cast<unsigned char>(body[1]) == 0x8b;
}
} // namespace

int main() {
    char pattern[] = "/tmp/cleantv-static-XXXXXX";
    const std::string root = mkdtemp(pattern);

    {
        HttpStaticAssets assets(root);
        const Answer missing = get(assets, "/", false);
        check(missing.handled && missing.status == 503, "a missing page answers 503");
        check(has(missing.body, "ui.html.gz"), "the 503 names the missing file");
    }

    put(root + "/ui.html.gz", "<!doctype html>not gzipped\n");
    {
        HttpStaticAssets assets(root);
        check(get(assets, "/", false).status == 503, "a page that is not gzip answers 503");
    }

    const std::string zippedPage("\x1f\x8b\x08\x00page", 8);
    put(root + "/ui.html.gz", zippedPage);
    put(root + "/ui/app.js", "var cleanTvScript = 1;\n");
    put(root + "/ui.html", "old page\n");
    HttpStaticAssets assets(root);

    const Answer page = get(assets, "/", false);
    check(page.handled && page.status == 200 && page.body == zippedPage,
          "/ answers 200 with the built page as it is");
    check(gzipped(get(assets, "/", true).body), "the page is gzipped either way");

    const Answer index = get(assets, "/index.html", false);
    check(index.status == 200 && index.body == page.body, "/index.html is the same page");

    const char *const notServed[] = {"/assets/ui/app.js", "/assets/ui.html", "/ui.html.gz",
                                     "/ui.html", "/assets/../ui.html.gz"};
    for (const char *uri : notServed) {
        const Answer other = get(assets, uri, false);
        check(!other.handled, (std::string("not served: ") + uri).c_str());
    }

    runShell("rm -rf '" + root + "'");
    if (failures) {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::printf("all passed\n");
    return 0;
}
