#pragma once

// Loads and cross-validates config/resources.json and config/telemetry.json,
// and finds the config directory independently of the working directory.

#include "redfish/ResourceRegistry.h"
#include "telemetry/TelemetryRegistry.h"

#include <optional>
#include <set>
#include <string>
#include <vector>

namespace hwtel {

struct Configuration {
    std::string directory;
    ResourceRegistry resources;
    TelemetryRegistry telemetry;
};

// Load both registries.  The telemetry registry is validated against the
// resource registry (types, placeholders), the built-in transforms and
// functions, and the command allowlist.
std::optional<Configuration> loadConfiguration(const std::string& directory,
                                               const std::set<std::string>& discoveryNames,
                                               RegistryDiagnostics& diagnostics);

// Config directory search order (first that contains resources.json wins):
//   1. --config-dir argument          2. $HWTEL_CONFIG_DIR
//   3. <executable dir>/config, <executable dir>/../config
//   4. /etc/hardware-telemetry        5. the source tree (compile-time path)
std::vector<std::string> configSearchPath(const std::string& explicitDir);
std::optional<std::string> findConfigDirectory(const std::string& explicitDir);

}  // namespace hwtel
