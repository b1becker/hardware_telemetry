#include "redfish/ResourceRegistry.h"

#include "telemetry/TelemetryRegistry.h"

#include "crow/json.h"

#include <fstream>
#include <regex>
#include <sstream>

namespace hwtel {

std::string ResourceTypeDef::odataType() const
{
    return "#" + schema + "." + type;
}

std::string ResourceTypeDef::collectionOdataType() const
{
    return collection ? "#" + collection->schema + "." + collection->schema : std::string();
}

namespace {

using crow::json::rvalue;
using crow::json::type;

std::string getString(const rvalue& node, const std::string& key, const std::string& where,
                      RegistryDiagnostics& diag, bool required)
{
    if (!node.has(key)) {
        if (required)
            diag.errors.push_back(where + ": missing \"" + key + "\"");
        return {};
    }
    if (node[key].t() != type::String) {
        diag.errors.push_back(where + ": \"" + key + "\" must be a string");
        return {};
    }
    return node[key].s();
}

void checkKeys(const rvalue& node, const std::set<std::string>& allowed, const std::string& where,
               RegistryDiagnostics& diag)
{
    std::set<std::string> seen;
    for (const auto& key : node.keys()) {
        if (!seen.insert(key).second)
            diag.errors.push_back(where + ": duplicate key \"" + key + "\"");
        if (!allowed.count(key))
            diag.errors.push_back(where + ": unknown key \"" + key + "\"");
    }
}

bool getBool(const rvalue& node, const std::string& key, const std::string& where, RegistryDiagnostics& diag)
{
    if (!node.has(key))
        return false;
    if (node[key].t() == type::True)
        return true;
    if (node[key].t() != type::False)
        diag.errors.push_back(where + ": \"" + key + "\" must be a boolean");
    return false;
}

}  // namespace

ResourceRegistry ResourceRegistry::loadString(const std::string& json, const std::set<std::string>& discoveryNames,
                                              RegistryDiagnostics& diag)
{
    ResourceRegistry registry;
    const std::size_t errorsBefore = diag.errors.size();
    rvalue root;
    try {
        root = crow::json::load(json);
    } catch (const std::exception& error) {
        diag.errors.push_back(std::string("resources.json: ") + error.what());
        return {};
    }
    if (!root || root.t() != type::Object) {
        diag.errors.push_back("resources.json: not a valid JSON object");
        return {};
    }
    checkKeys(root, {"$comment", "formatVersion", "schemaBundle", "redfishVersion", "discoveryIntervalSeconds",
                     "resources"},
              "resources.json", diag);

    registry.redfishVersion_ = getString(root, "redfishVersion", "resources.json", diag, true);
    if (!std::regex_match(registry.redfishVersion_, std::regex(R"(\d+\.\d+\.\d+)")))
        diag.errors.push_back("resources.json: redfishVersion must look like 1.6.0");
    if (root.has("discoveryIntervalSeconds"))
        registry.discoveryInterval_ = static_cast<unsigned>(root["discoveryIntervalSeconds"].u());
    if (root.has("schemaBundle"))
        for (const auto& entry : root["schemaBundle"])
            registry.schemaBundle_[std::string(entry.key())] = entry.t() == type::String ? std::string(entry.s()) : std::string();

    if (!root.has("resources") || root["resources"].t() != type::Object) {
        diag.errors.push_back("resources.json: \"resources\" object is required");
        return {};
    }
    std::set<std::string> seen;
    for (const auto& node : root["resources"]) {
        const std::string where = "resources." + std::string(node.key());
        ResourceTypeDef def;
        def.type = std::string(node.key());
        if (!seen.insert(def.type).second) {
            diag.errors.push_back(where + ": defined twice");
            continue;
        }
        checkKeys(node, {"$comment", "schema", "implemented", "uri", "parent", "collection", "singleton",
                         "discovery", "id", "name", "hasStatus", "links", "context"},
                  where, diag);
        def.schema = getString(node, "schema", where, diag, true);
        if (!std::regex_match(def.schema, std::regex(def.type + R"(\.v\d+_\d+_\d+)")))
            diag.errors.push_back(where + ": schema must be " + def.type + ".vX_Y_Z, not \"" + def.schema + "\"");
        def.implemented = getBool(node, "implemented", where, diag);
        def.hasStatus = getBool(node, "hasStatus", where, diag);
        def.uri = getString(node, "uri", where, diag, false);
        def.parent = getString(node, "parent", where, diag, false);
        def.discovery = getString(node, "discovery", where, diag, true);
        if (!def.discovery.empty() && !discoveryNames.count(def.discovery))
            diag.errors.push_back(where + ": unknown discovery mechanism \"" + def.discovery + "\"");
        def.id = getString(node, "id", where, diag, false);
        def.name = getString(node, "name", where, diag, false);
        if (node.has("collection")) {
            const rvalue& c = node["collection"];
            checkKeys(c, {"property", "segment", "schema", "name"}, where + ".collection", diag);
            def.collection = CollectionDef{getString(c, "property", where, diag, true),
                                           getString(c, "segment", where, diag, true),
                                           getString(c, "schema", where, diag, true),
                                           getString(c, "name", where, diag, true)};
        }
        if (node.has("singleton")) {
            const rvalue& s = node["singleton"];
            checkKeys(s, {"property", "segment"}, where + ".singleton", diag);
            def.singleton = SingletonDef{getString(s, "property", where, diag, true),
                                         getString(s, "segment", where, diag, true)};
            if (def.id.empty())
                diag.errors.push_back(where + ": singleton sub-resources need a fixed \"id\"");
        }
        if (node.has("links"))
            for (const auto& link : node["links"])
                def.links.emplace_back(std::string(link.key()), link.t() == type::String ? std::string(link.s()) : std::string());
        if (node.has("context"))
            for (const auto& var : node["context"])
                def.context.insert(var.s());
        if (def.discovery == "singleton" && def.id.empty())
            diag.errors.push_back(where + ": singleton discovery needs a fixed \"id\"");
        registry.types_.push_back(std::move(def));
    }

    // Cross-reference checks.
    int roots = 0;
    for (const auto& def : registry.types_) {
        const std::string where = "resources." + def.type;
        if (def.parent.empty()) {
            ++roots;
            if (def.uri.empty())
                diag.errors.push_back(where + ": the root resource needs a \"uri\"");
            continue;
        }
        const ResourceTypeDef* parent = registry.find(def.parent);
        if (!parent)
            diag.errors.push_back(where + ": unknown parent \"" + def.parent + "\"");
        else if (def.implemented && !parent->implemented)
            diag.errors.push_back(where + ": implemented, but parent " + def.parent + " is not");
        if (def.collection.has_value() == def.singleton.has_value())
            diag.errors.push_back(where + ": needs exactly one of \"collection\" or \"singleton\"");
        for (const auto& link : def.links)
            if (!registry.find(link.second))
                diag.errors.push_back(where + ".links: unknown target type \"" + link.second + "\"");
    }
    if (roots != 1)
        diag.errors.push_back("resources.json: exactly one resource without a parent (the service root) is required");

    if (diag.errors.size() != errorsBefore)
        return {};
    return registry;
}

ResourceRegistry ResourceRegistry::loadFile(const std::string& file, const std::set<std::string>& discoveryNames,
                                            RegistryDiagnostics& diag)
{
    std::ifstream in(file);
    if (!in) {
        diag.errors.push_back(file + ": cannot open");
        return {};
    }
    std::stringstream buffer;
    buffer << in.rdbuf();
    return loadString(buffer.str(), discoveryNames, diag);
}

const ResourceTypeDef* ResourceRegistry::find(const std::string& type) const
{
    for (const auto& def : types_)
        if (def.type == type)
            return &def;
    return nullptr;
}

const ResourceTypeDef* ResourceRegistry::root() const
{
    for (const auto& def : types_)
        if (def.parent.empty())
            return &def;
    return nullptr;
}

std::vector<const ResourceTypeDef*> ResourceRegistry::children(const std::string& parentType) const
{
    std::vector<const ResourceTypeDef*> out;
    for (const auto& def : types_)
        if (def.parent == parentType)
            out.push_back(&def);
    return out;
}

std::set<std::string> ResourceRegistry::effectiveContext(const std::string& type) const
{
    std::set<std::string> vars;
    const ResourceTypeDef* def = find(type);
    for (int depth = 0; def && depth < 16; ++depth) {
        vars.insert(def->context.begin(), def->context.end());
        def = def->parent.empty() ? nullptr : find(def->parent);
    }
    return vars;
}

std::map<std::string, std::set<std::string>> ResourceRegistry::contextVocabulary() const
{
    std::map<std::string, std::set<std::string>> out;
    for (const auto& def : types_)
        out[def.type] = effectiveContext(def.type);
    return out;
}

}  // namespace hwtel
