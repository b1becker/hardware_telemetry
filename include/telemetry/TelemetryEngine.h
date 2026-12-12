#pragma once

// Generic collection engine: evaluates the registry's candidate sources for a
// resource instance and returns one CollectionResult per property.
//
//   for each property of the resource type (status "implemented"):
//     for each source whose "when" conditions hold, in order:
//       read (file / key_value / field / command / function / constant / context)
//       apply the transform chain
//       check the declared type
//       first Available result wins
//     otherwise report the most informative failure
//
// Capability tracking: once a property has been Available for a resource, a
// later "not found" is reported as Unavailable (null), not Unsupported, so a
// transient failure never makes a supported property disappear.

#include "platform/Readers.h"
#include "telemetry/TelemetryRegistry.h"
#include "telemetry/Transforms.h"

#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace hwtel {

// Identity and discovery variables of one resource instance.  The variables
// fill "{placeholders}" in registry paths, e.g. {"cpu": "cpu0"}.
struct ResourceContext {
    std::string type;  // Redfish resource type, e.g. "Processor"
    std::string id;    // e.g. "CPU0"
    std::map<std::string, std::string> vars;
    // Unique instance key (the resource URI).  Needed because Ids are unique
    // only within a collection: every PortMetrics resource has Id "Metrics".
    std::string instance;

    std::string key() const { return instance.empty() ? type + "/" + id : instance; }
    std::string var(const std::string& name) const
    {
        const auto it = vars.find(name);
        return it == vars.end() ? std::string() : it->second;
    }
};

struct PropertyResult {
    const PropertyDef* def = nullptr;
    CollectionResult result;
};

class TelemetryEngine;

struct FunctionCall {
    const Platform& platform;
    const ResourceContext& context;
    const SourceDef& source;
    const TelemetryEngine& engine;
    // Result of another property of the same resource, collected on demand.
    std::function<CollectionResult(const std::string& path)> sibling;
};

using CollectionFunction = std::function<CollectionResult(const FunctionCall&)>;

class FunctionRegistry {
public:
    // Every built-in specialised collector (telemetry/Functions.cpp).
    static const FunctionRegistry& builtin();

    void add(const std::string& name, CollectionFunction fn);
    const CollectionFunction* find(const std::string& name) const;
    std::set<std::string> names() const;

private:
    std::map<std::string, CollectionFunction> functions_;
};

class TelemetryEngine {
public:
    TelemetryEngine(const TelemetryRegistry& registry, const Platform& platform,
                    const FunctionRegistry& functions = FunctionRegistry::builtin(),
                    const TransformRegistry& transforms = TransformRegistry::builtin());

    // All implemented properties of the resource, in registry order.
    std::vector<PropertyResult> collect(const ResourceContext& context) const;

    // One property, e.g. ("ComputerSystem", "UUID").
    CollectionResult collectProperty(const ResourceContext& context, const std::string& path) const;

    const TelemetryRegistry& registry() const { return registry_; }
    const Platform& platform() const { return platform_; }

    // Drop cached values (tests; also used when discovery changes).
    void clearCache() const;

    // Substitute {placeholders}; nullopt if a variable is missing.
    static std::optional<std::string> expand(const std::string& text, const ResourceContext& context);

private:
    using Memo = std::map<std::string, CollectionResult>;

    CollectionResult evaluate(const PropertyDef& def, const ResourceContext& context, Memo& memo) const;
    CollectionResult evaluateSource(const SourceDef& source, const PropertyDef& def,
                                    const ResourceContext& context, Memo& memo) const;
    bool conditionsHold(const SourceCondition& when, const ResourceContext& context) const;
    CollectionResult checkType(const PropertyDef& def, CollectionResult result) const;

    const TelemetryRegistry& registry_;
    const Platform& platform_;
    const FunctionRegistry& functions_;
    const TransformRegistry& transforms_;

    struct CacheEntry {
        CollectionResult result;
        std::chrono::steady_clock::time_point fetched;
    };
    // Available values, reused according to the property's refresh class.
    mutable std::mutex mutex_;
    mutable std::map<std::string, CacheEntry> cache_;
    mutable std::set<std::string> everAvailable_;
};

}  // namespace hwtel
