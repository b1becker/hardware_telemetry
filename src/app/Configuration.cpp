#include "app/Configuration.h"

#include "platform/CommandRunner.h"
#include "telemetry/TelemetryEngine.h"
#include "telemetry/Transforms.h"

#include <climits>
#include <cstdlib>
#include <sys/stat.h>
#include <unistd.h>

#ifndef HWTEL_SOURCE_CONFIG_DIR
#define HWTEL_SOURCE_CONFIG_DIR ""
#endif

namespace hwtel {

std::optional<Configuration> loadConfiguration(const std::string& directory,
                                               const std::set<std::string>& discoveryNames,
                                               RegistryDiagnostics& diagnostics)
{
    Configuration config;
    config.directory = directory;
    config.resources = ResourceRegistry::loadFile(directory + "/resources.json", discoveryNames, diagnostics);
    if (!diagnostics.ok())
        return std::nullopt;

    RegistryVocabulary vocabulary;
    for (const auto& name : TransformRegistry::builtin().names())
        vocabulary.transforms.insert(name);
    vocabulary.functions = FunctionRegistry::builtin().names();
    for (const auto& entry : defaultCommandAllowlist())
        vocabulary.commands.insert(entry.first);
    vocabulary.resourceContexts = config.resources.contextVocabulary();

    config.telemetry = TelemetryRegistry::loadFile(directory + "/telemetry.json", vocabulary, diagnostics);
    if (!diagnostics.ok())
        return std::nullopt;
    return config;
}

namespace {
std::string executableDirectory()
{
    char buffer[PATH_MAX];
    const ssize_t length = ::readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
    if (length <= 0)
        return {};
    std::string path(buffer, static_cast<std::size_t>(length));
    return path.substr(0, path.rfind('/'));
}

bool hasConfig(const std::string& dir)
{
    struct stat info {};
    return !dir.empty() && ::stat((dir + "/resources.json").c_str(), &info) == 0;
}
}  // namespace

std::vector<std::string> configSearchPath(const std::string& explicitDir)
{
    std::vector<std::string> dirs;
    if (!explicitDir.empty()) {
        dirs.push_back(explicitDir);
        return dirs;  // an explicit choice must not silently fall back
    }
    if (const char* env = std::getenv("HWTEL_CONFIG_DIR"); env && *env)
        dirs.push_back(env);
    const std::string exeDir = executableDirectory();
    if (!exeDir.empty()) {
        dirs.push_back(exeDir + "/config");
        dirs.push_back(exeDir + "/../config");
    }
    dirs.push_back("/etc/hardware-telemetry");
    if (*HWTEL_SOURCE_CONFIG_DIR)
        dirs.push_back(HWTEL_SOURCE_CONFIG_DIR);
    return dirs;
}

std::optional<std::string> findConfigDirectory(const std::string& explicitDir)
{
    for (const auto& dir : configSearchPath(explicitDir))
        if (hasConfig(dir)) {
            char resolved[PATH_MAX];
            return ::realpath(dir.c_str(), resolved) ? std::string(resolved) : dir;
        }
    return std::nullopt;
}

}  // namespace hwtel
