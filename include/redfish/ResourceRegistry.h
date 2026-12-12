#pragma once

// In-memory form of config/resources.json: the Redfish resource model.
// Centralizes URIs, schema types/versions, collections, parent-child
// relationships, navigation properties, links and discovery mechanisms.

#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace hwtel {

struct CollectionDef {
    std::string property;  // navigation property in the parent, e.g. "Processors"
    std::string segment;   // URI segment, e.g. "Processors"
    std::string schema;    // e.g. "ProcessorCollection"
    std::string name;      // collection Name
};

struct SingletonDef {
    std::string property;  // navigation property in the parent, e.g. "Metrics"
    std::string segment;   // URI segment, e.g. "ProcessorMetrics"
};

struct ResourceTypeDef {
    std::string type;          // "Processor"
    std::string schema;        // "Processor.v1_24_0"
    bool implemented = false;  // served and linked only when true
    std::string uri;           // root resource only
    std::string parent;        // parent resource type
    std::optional<CollectionDef> collection;
    std::optional<SingletonDef> singleton;
    std::string discovery;     // discovery mechanism name
    std::string id;            // fixed Id for singleton discovery / subresources
    std::string name;          // fixed Name, if any
    bool hasStatus = false;
    std::vector<std::pair<std::string, std::string>> links;  // "Links.Chassis" -> "Chassis"
    std::set<std::string> context;  // discovery variables this type adds

    // "#Processor.v1_24_0.Processor"
    std::string odataType() const;
    // "#ProcessorCollection.ProcessorCollection"
    std::string collectionOdataType() const;
};

struct RegistryDiagnostics;

class ResourceRegistry {
public:
    static ResourceRegistry loadFile(const std::string& file, const std::set<std::string>& discoveryNames,
                                     RegistryDiagnostics& diagnostics);
    static ResourceRegistry loadString(const std::string& json, const std::set<std::string>& discoveryNames,
                                       RegistryDiagnostics& diagnostics);

    const ResourceTypeDef* find(const std::string& type) const;
    const ResourceTypeDef* root() const;
    std::vector<const ResourceTypeDef*> children(const std::string& parentType) const;
    const std::vector<ResourceTypeDef>& types() const { return types_; }

    // Context variables available to a type: its own plus its ancestors'.
    std::set<std::string> effectiveContext(const std::string& type) const;
    // type -> effective context, for telemetry registry validation.
    std::map<std::string, std::set<std::string>> contextVocabulary() const;

    const std::string& redfishVersion() const { return redfishVersion_; }
    unsigned discoveryIntervalSeconds() const { return discoveryInterval_; }
    const std::map<std::string, std::string>& schemaBundle() const { return schemaBundle_; }

private:
    std::vector<ResourceTypeDef> types_;
    std::string redfishVersion_;
    unsigned discoveryInterval_ = 30;
    std::map<std::string, std::string> schemaBundle_;
};

}  // namespace hwtel
