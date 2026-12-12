#include "platform/CommandRunner.h"

#include "platform/FileSystem.h"

#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace hwtel {

const char* toString(CommandStatus status)
{
    switch (status) {
    case CommandStatus::Ok: return "Ok";
    case CommandStatus::NotAllowed: return "NotAllowed";
    case CommandStatus::NotFound: return "NotFound";
    case CommandStatus::Failed: return "Failed";
    case CommandStatus::TimedOut: return "TimedOut";
    case CommandStatus::TooLarge: return "TooLarge";
    }
    return "Unknown";
}

const std::map<std::string, std::vector<std::string>>& defaultCommandAllowlist()
{
    static const std::map<std::string, std::vector<std::string>> allowlist = {
        // Raspberry Pi firmware interface (throttling flags).
        {"vcgencmd", {"/usr/bin/vcgencmd", "/opt/vc/bin/vcgencmd"}},
        // Permanent MAC address (ethtool -P <interface>).
        {"ethtool", {"/usr/sbin/ethtool", "/sbin/ethtool"}},
        // NVMe SMART log (pending: not yet used by any implemented property).
        {"nvme", {"/usr/sbin/nvme", "/usr/bin/nvme"}},
    };
    return allowlist;
}

ProcessCommandRunner::ProcessCommandRunner(std::map<std::string, std::vector<std::string>> allowlist,
                                           std::chrono::milliseconds timeout,
                                           std::size_t maxOutputBytes)
    : allowlist_(std::move(allowlist)), timeout_(timeout), maxOutputBytes_(maxOutputBytes)
{
}

bool ProcessCommandRunner::isAllowed(const std::string& name) const
{
    return allowlist_.count(name) != 0;
}

CommandOutput ProcessCommandRunner::run(const std::string& name, const std::vector<std::string>& args)
{
    CommandOutput result;
    const auto allowed = allowlist_.find(name);
    if (allowed == allowlist_.end()) {
        result.status = CommandStatus::NotAllowed;
        result.error = name + " is not on the command allowlist";
        return result;
    }

    std::string executable;
    for (const auto& candidate : allowed->second) {
        if (::access(candidate.c_str(), X_OK) == 0) {
            executable = candidate;
            break;
        }
    }
    if (executable.empty()) {
        result.status = CommandStatus::NotFound;
        result.error = name + " is not installed";
        return result;
    }

    int pipeFds[2];
    if (::pipe(pipeFds) != 0) {
        result.status = CommandStatus::Failed;
        result.error = std::string("pipe: ") + std::strerror(errno);
        return result;
    }
    ::fcntl(pipeFds[0], F_SETFD, FD_CLOEXEC);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&actions, pipeFds[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addclose(&actions, pipeFds[1]);

    std::vector<std::string> argvStorage;
    argvStorage.push_back(executable);
    argvStorage.insert(argvStorage.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (auto& arg : argvStorage)
        argv.push_back(arg.data());
    argv.push_back(nullptr);

    pid_t pid = 0;
    const int spawnError = ::posix_spawn(&pid, executable.c_str(), &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    ::close(pipeFds[1]);
    if (spawnError != 0) {
        ::close(pipeFds[0]);
        result.status = CommandStatus::Failed;
        result.error = std::string("spawn: ") + std::strerror(spawnError);
        return result;
    }

    const auto deadline = std::chrono::steady_clock::now() + timeout_;
    bool timedOut = false;
    bool tooLarge = false;
    char buffer[4096];
    for (;;) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        if (remaining.count() <= 0) {
            timedOut = true;
            break;
        }
        pollfd pfd{pipeFds[0], POLLIN, 0};
        const int ready = ::poll(&pfd, 1, static_cast<int>(remaining.count()));
        if (ready < 0 && errno == EINTR)
            continue;
        if (ready <= 0) {
            timedOut = ready == 0;
            break;
        }
        const ssize_t count = ::read(pipeFds[0], buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            break;
        if (result.output.size() + static_cast<std::size_t>(count) > maxOutputBytes_) {
            tooLarge = true;
            break;
        }
        result.output.append(buffer, static_cast<std::size_t>(count));
    }
    ::close(pipeFds[0]);

    if (timedOut || tooLarge)
        ::kill(pid, SIGKILL);
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }

    if (timedOut) {
        result.status = CommandStatus::TimedOut;
        result.error = name + " did not finish within " + std::to_string(timeout_.count()) + " ms";
        result.output.clear();
    } else if (tooLarge) {
        result.status = CommandStatus::TooLarge;
        result.error = name + " produced more than " + std::to_string(maxOutputBytes_) + " bytes";
        result.output.clear();
    } else if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        result.status = CommandStatus::Ok;
        result.exitCode = 0;
    } else {
        result.status = CommandStatus::Failed;
        result.exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        result.error = name + " exited with status " + std::to_string(result.exitCode);
    }
    return result;
}

FixtureCommandRunner::FixtureCommandRunner(const FileSystem& fs,
                                           std::map<std::string, std::vector<std::string>> allowlist)
    : fs_(fs), allowlist_(std::move(allowlist))
{
}

bool FixtureCommandRunner::isAllowed(const std::string& name) const
{
    return allowlist_.count(name) != 0;
}

CommandOutput FixtureCommandRunner::run(const std::string& name, const std::vector<std::string>& args)
{
    CommandOutput result;
    if (!isAllowed(name)) {
        result.status = CommandStatus::NotAllowed;
        result.error = name + " is not on the command allowlist";
        return result;
    }
    std::string file = "/.fixture/commands/" + name;
    for (const auto& arg : args)
        file += "_" + arg;
    const FileRead out = fs_.read(file + ".out", 64 * 1024);
    if (out.status != FsStatus::Ok) {
        result.status = CommandStatus::NotFound;
        result.error = name + " is not installed (no fixture " + file + ".out)";
        return result;
    }
    const FileRead exitFile = fs_.read(file + ".exit", 64);
    if (exitFile.status == FsStatus::Ok && std::atoi(exitFile.content.c_str()) != 0) {
        result.status = CommandStatus::Failed;
        result.exitCode = std::atoi(exitFile.content.c_str());
        result.error = name + " exited with status " + std::to_string(result.exitCode);
        return result;
    }
    result.status = CommandStatus::Ok;
    result.exitCode = 0;
    result.output = out.content;
    return result;
}

CachingCommandRunner::CachingCommandRunner(CommandRunner& inner, std::chrono::milliseconds ttl)
    : inner_(inner), ttl_(ttl)
{
}

CommandOutput CachingCommandRunner::run(const std::string& name, const std::vector<std::string>& args)
{
    std::string key = name;
    for (const auto& arg : args)
        key += '\0' + arg;

    // Holding the lock while the command runs is deliberate: concurrent
    // requests wait for one execution instead of each starting their own.
    std::lock_guard<std::mutex> lock(mutex_);
    const auto now = std::chrono::steady_clock::now();
    const auto cached = cache_.find(key);
    if (cached != cache_.end() && now - cached->second.fetched < ttl_)
        return cached->second.output;

    CommandOutput output = inner_.run(name, args);
    cache_[key] = Entry{output, now};
    return output;
}

}  // namespace hwtel
