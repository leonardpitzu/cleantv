// The TV app's page is assembled once, on the first request for /, with its
// stylesheet and scripts inline; nothing else under the assets folder is served.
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
        check(has(missing.body, "ui.html"), "the 503 names the missing file");
    }

    put(root + "/ui.html",
        "<!doctype html><html><head>\n<link rel=\"stylesheet\" href=\"/assets/ui/app.css\">\n</head><body>\n"
        "<script src=\"/assets/ui/app.js\"></script>\n</body></html>\n");
    {
        HttpStaticAssets assets(root);
        const Answer part = get(assets, "/", false);
        check(part.status == 503 && has(part.body, "ui/app.css"), "a missing part answers 503 naming it");
    }

    put(root + "/ui/app.css", "body{color:red}\n");
    put(root + "/ui/app.js", "var cleanTvScript = 1;\n");
    put(root + "/ui/secret.txt", "not served\n");
    put(root + "/google-tv/pages/setup/index.html", "old page\n");
    HttpStaticAssets assets(root);

    const Answer page = get(assets, "/", false);
    check(page.handled && page.status == 200, "/ answers 200");
    check(has(page.body, "<style>\nbody{color:red}\n</style>"), "the stylesheet is inline");
    check(has(page.body, "<script>\nvar cleanTvScript = 1;\n</script>"), "the script is inline");
    check(!has(page.body, "/assets/ui/"), "no part is left to fetch");

    const Answer index = get(assets, "/index.html", false);
    check(index.status == 200 && index.body == page.body, "/index.html is the same page");

    const Answer zipped = get(assets, "/", true);
    check(zipped.status == 200 && gzipped(zipped.body), "the page is gzipped when the client accepts it");

    const char *const notServed[] = {"/assets/ui/app.js", "/assets/ui/secret.txt", "/assets/ui.html",
                                     "/assets/google-tv/pages/setup/index.html", "/ui.html",
                                     "/assets/../ui.html"};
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
