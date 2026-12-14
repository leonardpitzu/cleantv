#include "daemon/http_static_assets.hpp"
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <cstdlib>
#include <fcntl.h>
#include <regex>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>
#include <zlib.h>

namespace cleantv {
namespace daemon {
namespace {
const size_t kMaximumUiBytes = 8u * 1024u * 1024u;

bool startsWith(const std::string &value, const std::string &prefix) {
    return value.compare(0, prefix.size(), prefix) == 0;
}

bool safeRelativePath(const std::string &path) {
    if (path.empty() || path[0] == '/' || path.find('\\') != std::string::npos ||
        path.find('\0') != std::string::npos)
        return false;
    size_t start = 0;
    while (start <= path.size()) {
        const size_t end = path.find('/', start);
        const size_t limit = end == std::string::npos ? path.size() : end;
        if (limit == start)
            return false;
        const std::string segment = path.substr(start, limit - start);
        if (segment == "." || segment == "..")
            return false;
        for (unsigned char character : segment) {
            const bool valid = (character >= 'a' && character <= 'z') ||
                               (character >= 'A' && character <= 'Z') ||
                               (character >= '0' && character <= '9') ||
                               character == '.' || character == '_' || character == '-';
            if (!valid)
                return false;
        }
        if (end == std::string::npos)
            return true;
        start = end + 1;
    }
    return false;
}

bool readFile(const std::string &root, const std::string &relative, std::string &contents,
              size_t maximumBytes) {
    if (root.empty() || !safeRelativePath(relative))
        return false;
    const std::string candidate = root + "/" + relative;
    char resolved[4096];
    if (!realpath(candidate.c_str(), resolved))
        return false;
    const std::string fullPath(resolved);
    const std::string prefix = root + "/";
    if (!startsWith(fullPath, prefix))
        return false;

    int flags = O_RDONLY;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    const int descriptor = open(fullPath.c_str(), flags);
    if (descriptor < 0)
        return false;
    struct stat info;
    bool ok = fstat(descriptor, &info) == 0 && S_ISREG(info.st_mode) && info.st_size >= 0 &&
              static_cast<unsigned long long>(info.st_size) <= maximumBytes;
    contents.clear();
    if (ok) {
        contents.reserve(static_cast<size_t>(info.st_size));
        char buffer[16384];
        for (;;) {
            const ssize_t count = read(descriptor, buffer, sizeof(buffer));
            if (count < 0 && errno == EINTR)
                continue;
            if (count < 0) {
                ok = false;
                break;
            }
            if (count == 0)
                break;
            if (static_cast<size_t>(count) > maximumBytes ||
                contents.size() > maximumBytes - static_cast<size_t>(count)) {
                ok = false;
                break;
            }
            contents.append(buffer, static_cast<size_t>(count));
        }
    }
    close(descriptor);
    if (!ok)
        contents.clear();
    return ok;
}

// The page arrives in one response: its stylesheet and scripts under
// /assets/ui/ are put inline.
bool inlineAssetParts(const std::string &root, std::string &html, std::string &missing) {
    const std::regex linkExpression(
        "<link rel=\"stylesheet\" href=\"/assets/(ui/[A-Za-z0-9_./-]+\\.css)\">[ \\t]*\\r?\\n");
    std::string rewritten;
    size_t cursor = 0;
    for (std::sregex_iterator item(html.begin(), html.end(), linkExpression), end;
         item != end; ++item) {
        const size_t start = static_cast<size_t>(item->position());
        rewritten.append(html, cursor, start - cursor);
        const std::string relative = (*item)[1].str();
        std::string css;
        if (!readFile(root, relative, css, kMaximumUiBytes)) {
            missing = relative;
            return false;
        }
        rewritten += "<style>\n" + css + "</style>\n";
        cursor = start + static_cast<size_t>(item->length());
    }
    rewritten.append(html, cursor, std::string::npos);
    html.swap(rewritten);

    // One tag per match, adjacent ones joined into a run here: libstdc++ recurses
    // once per character of a repeated group, which overflows a worker's stack
    // over a page's run of scripts when built with ASan.
    const std::regex script("[ \\t]*<script src=\"/assets/(ui/[A-Za-z0-9_./-]+\\.js)\"></script>[ \\t]*\\r?\\n");
    rewritten.clear();
    cursor = 0;
    std::string scripts;
    bool inRun = false;
    for (std::sregex_iterator item(html.begin(), html.end(), script), end; item != end; ++item) {
        const size_t start = static_cast<size_t>(item->position());
        std::string source;
        const std::string path = (*item)[1].str();
        if (!readFile(root, path, source, kMaximumUiBytes)) {
            missing = path;
            return false;
        }
        if (inRun && start == cursor) {
            scripts += "\n;\n";
        } else {
            if (inRun)
                rewritten += "<script>\n" + scripts + "</script>\n";
            rewritten.append(html, cursor, start - cursor);
            scripts.clear();
            inRun = true;
        }
        scripts += source;
        cursor = start + static_cast<size_t>(item->length());
    }
    if (inRun)
        rewritten += "<script>\n" + scripts + "</script>\n";
    rewritten.append(html, cursor, std::string::npos);
    html.swap(rewritten);
    return html.size() <= kMaximumUiBytes;
}

std::string missingAssetsPage(const std::string &missing) {
    return "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\">"
           "<title>cleanTV &middot; page missing</title></head><body>"
           "<h1>The app's page is missing</h1><p><code>" + missing +
           "</code> was not found. The server is running, but it has no page to show.</p>"
           "</body></html>";
}

bool supportedMethod(const HttpRequest &request) {
    return request.method == "GET" || request.method == "HEAD";
}

bool acceptsGzip(const std::string &value) {
    std::string encodings = value;
    std::transform(encodings.begin(), encodings.end(), encodings.begin(),
                   [](unsigned char character) {
                       return static_cast<char>(character >= 'A' && character <= 'Z'
                                                    ? character + ('a' - 'A')
                                                    : character);
                   });
    size_t start = 0;
    while (start <= encodings.size()) {
        const size_t end = encodings.find(',', start);
        const std::string item = encodings.substr(start, end == std::string::npos
                                                            ? std::string::npos
                                                            : end - start);
        const size_t semicolon = item.find(';');
        std::string name = item.substr(0, semicolon);
        name.erase(std::remove_if(name.begin(), name.end(), [](unsigned char character) {
                       return character == ' ' || character == '\t';
                   }), name.end());
        bool accepted = true;
        size_t parameterStart = semicolon == std::string::npos ? item.size() : semicolon + 1;
        while (parameterStart < item.size()) {
            const size_t parameterEnd = item.find(';', parameterStart);
            std::string parameter = item.substr(parameterStart,
                parameterEnd == std::string::npos ? std::string::npos : parameterEnd - parameterStart);
            const size_t equals = parameter.find('=');
            if (equals != std::string::npos && parameter.substr(0, equals) == "q") {
                char *endPointer = nullptr;
                const double quality = std::strtod(parameter.c_str() + equals + 1, &endPointer);
                accepted = endPointer != parameter.c_str() + equals + 1 &&
                           quality > 0.0 && quality <= 1.0;
                break;
            }
            if (parameterEnd == std::string::npos)
                break;
            parameterStart = parameterEnd + 1;
        }
        if (name == "gzip" && accepted)
            return true;
        if (end == std::string::npos)
            break;
        start = end + 1;
    }
    return false;
}

bool gzipEncode(const std::string &input, std::string &output) {
    z_stream stream;
    std::memset(&stream, 0, sizeof(stream));
    if (deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, MAX_WBITS + 16,
                     MAX_MEM_LEVEL, Z_DEFAULT_STRATEGY) != Z_OK)
        return false;
    const uLong bound = deflateBound(&stream, static_cast<uLong>(input.size()));
    if (bound > static_cast<uLong>(kMaximumUiBytes + 65536)) {
        deflateEnd(&stream);
        return false;
    }
    output.resize(static_cast<size_t>(bound));
    stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(input.data()));
    stream.avail_in = static_cast<uInt>(input.size());
    stream.next_out = reinterpret_cast<Bytef *>(&output[0]);
    stream.avail_out = static_cast<uInt>(output.size());
    const int status = deflate(&stream, Z_FINISH);
    const size_t written = static_cast<size_t>(stream.total_out);
    deflateEnd(&stream);
    if (status != Z_STREAM_END) {
        output.clear();
        return false;
    }
    output.resize(written);
    return true;
}

} // namespace

HttpStaticAssets::HttpStaticAssets(std::string root) : root_(std::move(root)) {
    char resolved[4096];
    if (realpath(root_.c_str(), resolved))
        root_ = resolved;
    else
        root_.clear();
}

bool HttpStaticAssets::loadUi(std::shared_ptr<const std::string> &page,
                              std::shared_ptr<const std::string> &gzipPage,
                              std::string &missing) const {
    std::lock_guard<std::mutex> lock(uiMutex_);
    if (!uiLoaded_) {
        uiLoaded_ = true;
        std::string html;
        if (!readFile(root_, "ui.html", html, kMaximumUiBytes)) {
            uiMissing_ = "ui.html";
        } else if (inlineAssetParts(root_, html, uiMissing_)) {
            std::shared_ptr<const std::string> uncompressed(new std::string(std::move(html)));
            uiPage_ = uncompressed;
            std::string compressed;
            if (gzipEncode(*uiPage_, compressed))
                uiGzipPage_.reset(new std::string(std::move(compressed)));
            uiAvailable_ = true;
        } else if (uiMissing_.empty()) {
            uiMissing_ = "ui.html: the assembled page exceeds the size limit";
        }
    }
    page = uiPage_;
    gzipPage = uiGzipPage_;
    missing = uiMissing_;
    return uiAvailable_;
}

bool HttpStaticAssets::handle(HttpExchange &exchange) const {
    const HttpRequest &request = exchange.request();
    if (request.uri != "/" && request.uri != "/index.html")
        return false;
    if (!supportedMethod(request))
        return false;
    std::shared_ptr<const std::string> page;
    std::shared_ptr<const std::string> gzipPage;
    std::string missing;
    if (!loadUi(page, gzipPage, missing)) {
        const std::string body = missingAssetsPage(missing);
        return exchange.respond(503,
                                {{"Content-Type", "text/html; charset=utf-8"},
                                 {"Cache-Control", "no-store"},
                                 {"X-Content-Type-Options", "nosniff"},
                                 {"Referrer-Policy", "no-referrer"}}, body);
    }
    if (gzipPage && acceptsGzip(request.header("accept-encoding"))) {
        return exchange.respond(200,
                                {{"Content-Type", "text/html; charset=utf-8"},
                                 {"Content-Encoding", "gzip"},
                                 {"Vary", "Accept-Encoding"},
                                 {"Cache-Control", "no-store"},
                                 {"X-Content-Type-Options", "nosniff"},
                                 {"Referrer-Policy", "no-referrer"}}, *gzipPage);
    }
    return exchange.respond(200,
                            {{"Content-Type", "text/html; charset=utf-8"},
                             {"Vary", "Accept-Encoding"},
                             {"Cache-Control", "no-store"},
                             {"X-Content-Type-Options", "nosniff"},
                             {"Referrer-Policy", "no-referrer"}}, *page);
}

} // namespace daemon
} // namespace cleantv
