#include "platform/FileSystem.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace hwtel {

std::string joinPath(const std::string& left, const std::string& right)
{
    if (left.empty())
        return right;
    if (right.empty())
        return left;
    const bool leftSlash = left.back() == '/';
    const bool rightSlash = right.front() == '/';
    if (leftSlash && rightSlash)
        return left + right.substr(1);
    if (leftSlash || rightSlash)
        return left + right;
    return left + "/" + right;
}

RootedFileSystem::RootedFileSystem(std::string root)
{
    while (!root.empty() && root.back() == '/')
        root.pop_back();
    root_ = std::move(root);
}

std::string RootedFileSystem::physical(const std::string& path) const
{
    return root_.empty() ? path : joinPath(root_, path);
}

namespace {
FsStatus statusFromErrno(int error)
{
    switch (error) {
    case ENOENT:
    case ENOTDIR:
        return FsStatus::NotFound;
    case EACCES:
    case EPERM:
        return FsStatus::PermissionDenied;
    default:
        return FsStatus::IoError;
    }
}
}  // namespace

FileRead RootedFileSystem::read(const std::string& path, std::size_t maxBytes) const
{
    FileRead result;
    const int fd = ::open(physical(path).c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        result.status = statusFromErrno(errno);
        result.error = std::strerror(errno);
        return result;
    }

    // sysfs reports a size of 4096 for every attribute, so read until EOF
    // instead of trusting st_size.
    char buffer[4096];
    for (;;) {
        const ssize_t count = ::read(fd, buffer, sizeof(buffer));
        if (count < 0) {
            if (errno == EINTR)
                continue;
            result.status = statusFromErrno(errno);
            if (result.status == FsStatus::NotFound)
                result.status = FsStatus::IoError;  // opened fine, so it exists
            result.error = std::strerror(errno);
            result.content.clear();
            ::close(fd);
            return result;
        }
        if (count == 0)
            break;
        if (result.content.size() + static_cast<std::size_t>(count) > maxBytes) {
            result.status = FsStatus::TooLarge;
            result.error = "larger than " + std::to_string(maxBytes) + " bytes";
            result.content.clear();
            ::close(fd);
            return result;
        }
        result.content.append(buffer, static_cast<std::size_t>(count));
    }
    ::close(fd);
    result.status = FsStatus::Ok;
    return result;
}

std::optional<std::vector<std::string>> RootedFileSystem::list(const std::string& path) const
{
    DIR* dir = ::opendir(physical(path).c_str());
    if (!dir)
        return std::nullopt;
    std::vector<std::string> names;
    while (const dirent* entry = ::readdir(dir)) {
        const std::string name = entry->d_name;
        if (name != "." && name != "..")
            names.push_back(name);
    }
    ::closedir(dir);
    std::sort(names.begin(), names.end());
    return names;
}

bool RootedFileSystem::exists(const std::string& path) const
{
    struct stat info {};
    return ::stat(physical(path).c_str(), &info) == 0;
}

bool RootedFileSystem::isDirectory(const std::string& path) const
{
    struct stat info {};
    return ::stat(physical(path).c_str(), &info) == 0 && S_ISDIR(info.st_mode);
}

std::optional<std::string> RootedFileSystem::canonical(const std::string& path) const
{
    char resolved[PATH_MAX];
    if (!::realpath(physical(path).c_str(), resolved))
        return std::nullopt;
    std::string full = resolved;
    if (root_.empty())
        return full;

    // Fixture roots may themselves sit behind a symlink (e.g. /tmp on macOS).
    char rootResolved[PATH_MAX];
    const std::string root = ::realpath(root_.c_str(), rootResolved) ? rootResolved : root_;
    if (full.compare(0, root.size(), root) != 0)
        return std::nullopt;  // link escapes the fixture root
    full.erase(0, root.size());
    return full.empty() ? std::string("/") : full;
}

}  // namespace hwtel
