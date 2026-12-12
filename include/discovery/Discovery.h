#pragma once

// Hardware discovery and resource identity.
//
// A discovery mechanism (named in config/resources.json) enumerates the
// instances of one resource type below one parent instance, and gives each a
// stable Id derived from hardware identity rather than enumeration order.

#include "platform/Readers.h"
#include "redfish/ResourceRegistry.h"

#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace hwtel {

struct DiscoveredInstance {
    std::string id;                           // stable Redfish Id
    std::string name;                         // Redfish Name
    std::map<std::string, std::string> vars;  // registry placeholders
    std::string state = "Enabled";            // Status.State
    std::vector<std::string> aliases;         // former Ids that redirect here
};

struct DiscoveryRequest {
    const Platform& platform;
    const ResourceTypeDef& type;
    const std::map<std::string, std::string>& parentVars;
};

using DiscoveryFn = std::function<std::vector<DiscoveredInstance>(const DiscoveryRequest&)>;

class DiscoveryRegistry {
public:
    static const DiscoveryRegistry& builtin();

    void add(const std::string& name, DiscoveryFn fn);
    const DiscoveryFn* find(const std::string& name) const;
    std::set<std::string> names() const;

private:
    std::map<std::string, DiscoveryFn> mechanisms_;
};

// True when an Id is safe to place in a URI segment.
bool isValidResourceId(const std::string& id);

// Built-in mechanisms, exposed for unit tests.
std::vector<DiscoveredInstance> discoverProcessors(const Platform& platform);
std::vector<DiscoveredInstance> discoverTemperatureSensors(const Platform& platform);
std::vector<DiscoveredInstance> discoverNetworkInterfaces(const Platform& platform);
std::vector<DiscoveredInstance> discoverNetworkAdapters(const Platform& platform);
std::vector<DiscoveredInstance> discoverNetworkPorts(const Platform& platform, const std::string& adapterPath);
std::vector<DiscoveredInstance> discoverDrives(const Platform& platform);

}  // namespace hwtel
