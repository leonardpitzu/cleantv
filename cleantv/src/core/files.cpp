#include "core/files.hpp"
#include "core/text.hpp"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace cleantv {

std::string directoryOf(const std::string &path) {
    const size_t slash = path.find_last_of('/');
    if (slash == std::string::npos)
        return ".";
    return slash == 0 ? "/" : path.substr(0, slash);
}

std::string fileNameOf(const std::string &path) {
    const size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string rooted(const std::string &root, const std::string &absolute) {
    if (root.empty() || root == "/")
        return absolute;
    size_t end = root.size();
    while (end > 1 && root[end - 1] == '/')
        --end;
    return root.substr(0, end) + absolute;
}

bool exists(const std::string &path) {
    return access(path.c_str(), F_OK) == 0;
}

std::string systemError(const std::string &action, const std::string &path) {
    return action + " " + path + ": " + std::strerror(errno);
}

bool ensureDirectory(const std::string &path, std::string *error, mode_t mode) {
    if (path.empty() || path == "." || path == "/")
        return true;
    if (mkdir(path.c_str(), mode) == 0)
        return true;
    if (errno == ENOENT) {
        const std::string parent = directoryOf(path);
        if (parent == path || !ensureDirectory(parent, error, mode))
            return false;
        if (mkdir(path.c_str(), mode) == 0)
            return true;
    }
    if (errno != EEXIST) {
        if (error)
            *error = systemError("create directory", path);
        return false;
    }
    struct stat info;
    if (stat(path.c_str(), &info) == 0 && S_ISDIR(info.st_mode))
        return true;
    if (error)
        *error = path + " exists but is not a directory";
    return false;
}

namespace {

ReadStatus readRegularFile(const std::string &path, int flags, std::string &contents,
                           std::string *error, size_t limit) {
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | flags);
    if (fd < 0) {
        if (errno == ENOENT)
            return ReadStatus::Missing;
        if (error)
            *error = systemError("open", path);
        return ReadStatus::Error;
    }
    const auto fail = [&](const std::string &message) {
        if (error)
            *error = message;
        close(fd);
        return ReadStatus::Error;
    };
    struct stat info;
    if (fstat(fd, &info) != 0)
        return fail(systemError("inspect", path));
    if (!S_ISREG(info.st_mode))
        return fail(path + " is not a regular file");
    if (info.st_size < 0 || static_cast<unsigned long long>(info.st_size) > limit)
        return fail(path + " exceeds the size limit");
    contents.clear();
    contents.reserve(static_cast<size_t>(info.st_size));
    char buffer[16384];
    while (true) {
        const ssize_t count = read(fd, buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0)
            return fail(systemError("read", path));
        if (count == 0)
            break;
        if (static_cast<size_t>(count) > limit - contents.size())
            return fail(path + " exceeds the size limit");
        contents.append(buffer, static_cast<size_t>(count));
    }
    if (close(fd) != 0) {
        if (error)
            *error = systemError("close", path);
        return ReadStatus::Error;
    }
    return ReadStatus::Ok;
}

} // namespace

bool syncDirectory(const std::string &directory, std::string *error) {
    const int fd = open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
        if (error)
            *error = systemError("open directory", directory);
        return false;
    }
    const int result = fsync(fd);
    const int saved = errno;
    close(fd);
    if (result == 0)
        return true;
    errno = saved;
    if (error)
        *error = systemError("sync directory", directory);
    return false;
}

ReadStatus readFile(const std::string &path, std::string &contents, std::string *error, size_t limit) {
    return readRegularFile(path, 0, contents, error, limit);
}

ReadStatus readOwnFile(const std::string &path, std::string &contents, std::string *error,
                       size_t limit) {
    return readRegularFile(path, O_NOFOLLOW, contents, error, limit);
}

std::string readText(const std::string &path, size_t limit) {
    std::string contents;
    return readFile(path, contents, nullptr, limit) == ReadStatus::Ok ? contents : std::string();
}

bool writeAtomic(const std::string &path, const std::string &contents, std::string *error,
                 const WriteOptions &options) {
    const std::string directory = directoryOf(path);
    if (!ensureDirectory(directory, error, options.directoryMode))
        return false;
    const std::string pattern = path + ".tmp.XXXXXX";
    std::vector<char> name(pattern.begin(), pattern.end());
    name.push_back('\0');
    const int fd = mkstemp(name.data());
    if (fd < 0) {
        if (error)
            *error = systemError("create temporary file for", path);
        return false;
    }
    const std::string temporary(name.data());
    bool ok = fchmod(fd, options.fileMode) == 0;
    if (!ok && error)
        *error = systemError("set permissions on", temporary);
    size_t offset = 0;
    while (ok && offset < contents.size()) {
        const ssize_t written = write(fd, contents.data() + offset, contents.size() - offset);
        if (written < 0 && errno == EINTR)
            continue;
        if (written <= 0) {
            ok = false;
            if (error)
                *error = written == 0 ? "write made no progress for " + temporary
                                      : systemError("write", temporary);
            break;
        }
        offset += static_cast<size_t>(written);
    }
    if (ok && fsync(fd) != 0) {
        ok = false;
        if (error)
            *error = systemError("sync", temporary);
    }
    if (close(fd) != 0 && ok) {
        ok = false;
        if (error)
            *error = systemError("close", temporary);
    }
    if (ok && options.beforeCommit) {
        try {
            options.beforeCommit();
        } catch (...) {
            ok = false;
            if (error)
                *error = "pre-commit hook failed for " + path;
        }
    }
    if (ok && rename(temporary.c_str(), path.c_str()) != 0) {
        ok = false;
        if (error)
            *error = systemError("replace", path);
    }
    if (!ok) {
        unlink(temporary.c_str());
        return false;
    }
    return syncDirectory(directory, error);
}

std::string readTrimmed(const std::string &path) { return trim(readText(path)); }

} // namespace cleantv
