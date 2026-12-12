#pragma once

// Read-only filesystem access with a configurable root directory.
//
// All Linux paths in the code and in config/telemetry.json are written as
// absolute paths ("/sys/class/net/eth0/address").  RootedFileSystem prefixes
// them with a root directory, so tests and fixture runs can point the daemon
// at tests/fixtures/<platform>/ instead of the real /proc and /sys.

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace hwtel {

enum class FsStatus {
    Ok,
    NotFound,          // ENOENT / ENOTDIR: the source does not exist
    PermissionDenied,  // EACCES / EPERM
    IoError,           // exists, but reading failed (e.g. EINVAL from sysfs)
    TooLarge,          // larger than the caller's limit
};

struct FileRead {
    FsStatus status = FsStatus::NotFound;
    std::string content;
    std::string error;  // strerror text when status != Ok
};

class FileSystem {
public:
    virtual ~FileSystem() = default;

    virtual FileRead read(const std::string& path,
                          std::size_t maxBytes = 1024 * 1024) const = 0;

    // Sorted entry names, or nullopt when path is not a readable directory.
    virtual std::optional<std::vector<std::string>> list(const std::string& path) const = 0;

    virtual bool exists(const std::string& path) const = 0;
    virtual bool isDirectory(const std::string& path) const = 0;

    // Resolve symlinks and return the canonical absolute path (relative to the
    // root), e.g. /sys/class/net/eth0/device -> /sys/devices/.../1-1.1:1.0.
    // Used to derive stable hardware identities.
    virtual std::optional<std::string> canonical(const std::string& path) const = 0;
};

class RootedFileSystem final : public FileSystem {
public:
    explicit RootedFileSystem(std::string root = "/");

    FileRead read(const std::string& path, std::size_t maxBytes) const override;
    std::optional<std::vector<std::string>> list(const std::string& path) const override;
    bool exists(const std::string& path) const override;
    bool isDirectory(const std::string& path) const override;
    std::optional<std::string> canonical(const std::string& path) const override;

    const std::string& root() const { return root_; }
    bool isRealRoot() const { return root_.empty(); }

private:
    std::string physical(const std::string& path) const;

    std::string root_;  // "" for the real root, otherwise no trailing slash
};

// Join path components with exactly one '/' between them.
std::string joinPath(const std::string& left, const std::string& right);

}  // namespace hwtel
