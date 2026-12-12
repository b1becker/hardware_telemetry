#pragma once

// Builds Redfish responses from the resource registry (structure), discovery
// (instances) and the telemetry engine (values).  Independent of Crow, so the
// whole request path can be unit tested without a socket.

#include "app/Configuration.h"
#include "discovery/Discovery.h"
#include "redfish/Json.h"
#include "telemetry/Health.h"
#include "telemetry/TelemetryEngine.h"

#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace hwtel {

struct ResourceNode {
    enum class Kind { Resource, Collection };
    Kind kind = Kind::Resource;
    const ResourceTypeDef* def = nullptr;
    std::string uri;
    std::string parentUri;
    std::string name;               // resource Name
    std::string state = "Enabled";  // Status.State
    ResourceContext context;        // telemetry context (resources only)
    std::vector<std::string> members;                             // collections
    std::vector<std::pair<std::string, std::string>> navigation;  // property -> URI
    std::vector<std::string> subordinates;  // child resource URIs (health rollup)
};

// Immutable snapshot of every URI the service serves.
class ResourceTree {
public:
    static std::shared_ptr<const ResourceTree> discover(const ResourceRegistry& registry,
                                                        const DiscoveryRegistry& discovery,
                                                        const Platform& platform,
                                                        std::vector<std::string>& warnings);

    const ResourceNode* find(const std::string& uri) const;
    // Former URI -> current URI (e.g. legacy logical-CPU processor Ids).
    const std::string* redirect(const std::string& uri) const;
    std::vector<const ResourceNode*> ofType(const std::string& type) const;
    std::size_t size() const { return nodes_.size(); }

private:
    std::unordered_map<std::string, ResourceNode> nodes_;
    std::unordered_map<std::string, std::string> redirects_;
    std::vector<std::string> order_;  // URIs in discovery order
};

struct HttpResult {
    int status = 200;
    Json body;
    std::vector<std::pair<std::string, std::string>> headers;
};

class ResourceService {
public:
    ResourceService(const Configuration& config, const Platform& platform,
                    const DiscoveryRegistry& discovery = DiscoveryRegistry::builtin());

    // Handle GET (and HEAD) for a request path.
    HttpResult get(const std::string& path);

    // Current snapshot; rediscovered when older than the configured interval.
    std::shared_ptr<const ResourceTree> tree();

    // Redfish error response.
    static HttpResult error(int status, const std::string& messageKey, const std::string& message,
                            const std::vector<std::string>& args = {});

    const TelemetryEngine& engine() const { return engine_; }

private:
    Json buildResource(const ResourceNode& node, const ResourceTree& tree);
    Json buildCollection(const ResourceNode& node) const;
    PropertyMap collect(const ResourceNode& node);
    std::optional<Health> health(const ResourceNode& node, const ResourceTree& tree);
    std::optional<Health> rollup(const ResourceNode& node, const ResourceTree& tree, int depth);

    const Configuration& config_;
    const Platform& platform_;
    const DiscoveryRegistry& discovery_;
    TelemetryEngine engine_;

    std::mutex treeMutex_;
    std::shared_ptr<const ResourceTree> tree_;
    std::chrono::steady_clock::time_point discoveredAt_;
};

// "/redfish/v1/" -> "/redfish/v1"; collapses duplicate slashes.
std::string normalizePath(const std::string& path);

}  // namespace hwtel
