#include "daemon/media_seen.hpp"
#include "core/files.hpp"

namespace cleantv {
namespace daemon {

bool markMediaSeen(const std::string &path, std::string *error) {
    std::string contents;
    const ReadStatus status = readOwnFile(path, contents, error);
    if (status == ReadStatus::Error)
        return false;
    if (status == ReadStatus::Ok && contents == "1\n")
        return true;
    return writeAtomic(path, "1\n", error);
}

} // namespace daemon
} // namespace cleantv
