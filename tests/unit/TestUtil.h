#pragma once

// Helpers for building throw-away filesystem trees in unit tests.

#include "platform/FileSystem.h"

#include <cstdlib>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace testutil {

class TempTree {
public:
    TempTree()
    {
        const char* base = std::getenv("TMPDIR");
        std::string pattern = std::string(base && *base ? base : "/tmp") + "/hwtel-test-XXXXXX";
        root_ = ::mkdtemp(pattern.data()) ? pattern : std::string();
    }
    ~TempTree()
    {
        if (!root_.empty())
            std::system(("chmod -R u+rwx '" + root_ + "' 2>/dev/null; rm -rf '" + root_ + "'").c_str());
    }
    TempTree(const TempTree&) = delete;
    TempTree& operator=(const TempTree&) = delete;

    const std::string& root() const { return root_; }

    // Write a file at an absolute "virtual" path, creating parent directories.
    void write(const std::string& path, const std::string& content) const
    {
        mkdirs(parentOf(path));
        std::ofstream out(root_ + path, std::ios::binary);
        out << content;
    }

    void mkdirs(const std::string& path) const
    {
        std::string current = root_;
        std::size_t start = 1;
        while (start <= path.size()) {
            std::size_t slash = path.find('/', start);
            if (slash == std::string::npos)
                slash = path.size();
            current += "/" + path.substr(start, slash - start);
            ::mkdir(current.c_str(), 0755);
            start = slash + 1;
        }
    }

    void symlink(const std::string& target, const std::string& linkPath) const
    {
        mkdirs(parentOf(linkPath));
        if (::symlink(target.c_str(), (root_ + linkPath).c_str()) != 0) {
            // ignored: tests that depend on the link will fail visibly
        }
    }

    void chmod(const std::string& path, mode_t mode) const { ::chmod((root_ + path).c_str(), mode); }

private:
    static std::string parentOf(const std::string& path) { return path.substr(0, path.rfind('/')); }

    std::string root_;
};

inline bool runningAsRoot() { return ::geteuid() == 0; }

}  // namespace testutil
