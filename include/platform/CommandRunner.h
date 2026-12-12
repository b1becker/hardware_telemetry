#pragma once

// Execution of explicitly allowlisted hardware utilities (e.g. vcgencmd).
//
// Configuration can only name a utility from the allowlist compiled into the
// daemon; it never supplies a shell command line.  Utilities are started with
// posix_spawn and an explicit argument vector (no shell), with a time limit
// and an output size limit.

#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace hwtel {

class FileSystem;

enum class CommandStatus {
    Ok,
    NotAllowed,   // name is not on the allowlist
    NotFound,     // no executable at any allowlisted location
    Failed,       // non-zero exit status, or spawn failure
    TimedOut,
    TooLarge,     // output exceeded the limit
};

const char* toString(CommandStatus status);

struct CommandOutput {
    CommandStatus status = CommandStatus::NotFound;
    int exitCode = -1;
    std::string output;  // stdout only
    std::string error;
};

class CommandRunner {
public:
    virtual ~CommandRunner() = default;
    virtual CommandOutput run(const std::string& name, const std::vector<std::string>& args) = 0;
    virtual bool isAllowed(const std::string& name) const = 0;
};

// Names of utilities the daemon may run, with the absolute paths searched.
const std::map<std::string, std::vector<std::string>>& defaultCommandAllowlist();

class ProcessCommandRunner final : public CommandRunner {
public:
    ProcessCommandRunner(std::map<std::string, std::vector<std::string>> allowlist,
                         std::chrono::milliseconds timeout = std::chrono::milliseconds(2000),
                         std::size_t maxOutputBytes = 64 * 1024);

    CommandOutput run(const std::string& name, const std::vector<std::string>& args) override;
    bool isAllowed(const std::string& name) const override;

private:
    std::map<std::string, std::vector<std::string>> allowlist_;
    std::chrono::milliseconds timeout_;
    std::size_t maxOutputBytes_;
};

// Replays recorded command output from a fixture tree:
//   <root>/.fixture/commands/<name>[_<arg1>_<arg2>...].out
// A missing file behaves like an executable that is not installed; a file
// ending in ".exit" next to it holds a non-zero exit status to simulate.
class FixtureCommandRunner final : public CommandRunner {
public:
    FixtureCommandRunner(const FileSystem& fs,
                         std::map<std::string, std::vector<std::string>> allowlist);

    CommandOutput run(const std::string& name, const std::vector<std::string>& args) override;
    bool isAllowed(const std::string& name) const override;

private:
    const FileSystem& fs_;
    std::map<std::string, std::vector<std::string>> allowlist_;
};

// Caches successful output for a short time so that one expensive utility is
// not executed once per property or once per concurrent request.
class CachingCommandRunner final : public CommandRunner {
public:
    CachingCommandRunner(CommandRunner& inner, std::chrono::milliseconds ttl);

    CommandOutput run(const std::string& name, const std::vector<std::string>& args) override;
    bool isAllowed(const std::string& name) const override { return inner_.isAllowed(name); }

private:
    struct Entry {
        CommandOutput output;
        std::chrono::steady_clock::time_point fetched;
    };
    CommandRunner& inner_;
    std::chrono::milliseconds ttl_;
    std::mutex mutex_;
    std::map<std::string, Entry> cache_;
};

}  // namespace hwtel
