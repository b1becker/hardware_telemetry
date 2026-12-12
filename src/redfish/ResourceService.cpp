#include "redfish/ResourceService.h"

#include "platform/Log.h"

#include <algorithm>
#include <set>

namespace hwtel {

std::string normalizePath(const std::string& path)
{
    std::string out;
    out.reserve(path.size());
    for (char c : path) {
        if (c == '/' && !out.empty() && out.back() == '/')
            continue;
        out += c;
    }
    while (out.size() > 1 && out.back() == '/')
        out.pop_back();
    return out.empty() ? "/" : out;
}

// ---- resource tree ------------------------------------------------------------

namespace {

struct TreeBuilder {
    const ResourceRegistry& registry;
    const DiscoveryRegistry& discovery;
    const Platform& platform;
    std::vector<std::string>& warnings;
    std::unordered_map<std::string, ResourceNode>& nodes;
    std::unordered_map<std::string, std::string>& redirects;
    std::vector<std::string>& order;

    ResourceNode& add(ResourceNode node)
    {
        order.push_back(node.uri);
        const std::string uri = node.uri;
        return nodes[uri] = std::move(node);
    }

    ResourceNode makeResource(const ResourceTypeDef& def, const std::string& uri, const std::string& parentUri,
                              const DiscoveredInstance& instance, const std::map<std::string, std::string>& parentVars)
    {
        ResourceNode node;
        node.kind = ResourceNode::Kind::Resource;
        node.def = &def;
        node.uri = uri;
        node.parentUri = parentUri;
        node.name = instance.name;
        node.state = instance.state;
        node.context.type = def.type;
        node.context.id = instance.id;
        node.context.instance = uri;
        node.context.vars = parentVars;  // ancestors' variables ...
        for (const auto& var : instance.vars)
            node.context.vars[var.first] = var.second;  // ... overridden by the instance's
        return node;
    }

    void expand(const std::string& parentUri, int depth)
    {
        if (depth > 8)
            return;
        // Copy what we need: `nodes` may rehash as children are added.
        const ResourceTypeDef* parentDef = nodes.at(parentUri).def;
        const auto parentVars = nodes.at(parentUri).context.vars;

        for (const ResourceTypeDef* def : registry.children(parentDef->type)) {
            if (!def->implemented)
                continue;  // never served or linked
            const DiscoveryFn* fn = discovery.find(def->discovery);
            if (!fn) {
                warnings.push_back(def->type + ": no discovery mechanism " + def->discovery);
                continue;
            }
            std::vector<DiscoveredInstance> instances = (*fn)(DiscoveryRequest{platform, *def, parentVars});

            std::vector<DiscoveredInstance> valid;
            std::set<std::string> ids;
            for (auto& instance : instances) {
                if (!isValidResourceId(instance.id) || !ids.insert(instance.id).second) {
                    warnings.push_back(def->type + ": skipped invalid or duplicate Id \"" + instance.id + "\"");
                    continue;
                }
                valid.push_back(std::move(instance));
            }

            if (def->collection) {
                const std::string collectionUri = parentUri + "/" + def->collection->segment;
                ResourceNode collection;
                collection.kind = ResourceNode::Kind::Collection;
                collection.def = def;
                collection.uri = collectionUri;
                collection.parentUri = parentUri;
                collection.name = def->collection->name;
                std::vector<std::string> members;
                for (const auto& instance : valid)
                    members.push_back(collectionUri + "/" + instance.id);
                collection.members = members;
                add(std::move(collection));
                nodes.at(parentUri).navigation.emplace_back(def->collection->property, collectionUri);

                for (const auto& instance : valid) {
                    const std::string uri = collectionUri + "/" + instance.id;
                    add(makeResource(*def, uri, parentUri, instance, parentVars));
                    nodes.at(parentUri).subordinates.push_back(uri);
                    for (const auto& alias : instance.aliases) {
                        const std::string from = collectionUri + "/" + alias;
                        if (!ids.count(alias) && isValidResourceId(alias))
                            redirects[from] = uri;
                    }
                    expand(uri, depth + 1);
                }
            } else if (def->singleton && !valid.empty()) {
                const std::string uri = parentUri + "/" + def->singleton->segment;
                add(makeResource(*def, uri, parentUri, valid.front(), parentVars));
                nodes.at(parentUri).navigation.emplace_back(def->singleton->property, uri);
                nodes.at(parentUri).subordinates.push_back(uri);
                expand(uri, depth + 1);
            }
        }
    }
};

}  // namespace

std::shared_ptr<const ResourceTree> ResourceTree::discover(const ResourceRegistry& registry,
                                                           const DiscoveryRegistry& discovery,
                                                           const Platform& platform,
                                                           std::vector<std::string>& warnings)
{
    auto tree = std::make_shared<ResourceTree>();
    const ResourceTypeDef* root = registry.root();
    if (!root)
        return tree;
    TreeBuilder builder{registry, discovery, platform, warnings, tree->nodes_, tree->redirects_, tree->order_};
    DiscoveredInstance rootInstance;
    rootInstance.id = root->id;
    rootInstance.name = root->name;
    builder.add(builder.makeResource(*root, root->uri, "", rootInstance, {}));
    builder.expand(root->uri, 0);
    return tree;
}

const ResourceNode* ResourceTree::find(const std::string& uri) const
{
    const auto it = nodes_.find(uri);
    return it == nodes_.end() ? nullptr : &it->second;
}

const std::string* ResourceTree::redirect(const std::string& uri) const
{
    const auto it = redirects_.find(uri);
    return it == redirects_.end() ? nullptr : &it->second;
}

std::vector<const ResourceNode*> ResourceTree::ofType(const std::string& type) const
{
    std::vector<const ResourceNode*> out;
    for (const auto& uri : order_) {
        const ResourceNode& node = nodes_.at(uri);
        if (node.kind == ResourceNode::Kind::Resource && node.def->type == type)
            out.push_back(&node);
    }
    return out;
}

// ---- service ------------------------------------------------------------------

ResourceService::ResourceService(const Configuration& config, const Platform& platform,
                                 const DiscoveryRegistry& discovery)
    : config_(config), platform_(platform), discovery_(discovery), engine_(config.telemetry, platform)
{
}

std::shared_ptr<const ResourceTree> ResourceService::tree()
{
    std::lock_guard<std::mutex> lock(treeMutex_);
    const auto now = std::chrono::steady_clock::now();
    const auto maxAge = std::chrono::seconds(config_.resources.discoveryIntervalSeconds());
    if (!tree_ || now - discoveredAt_ >= maxAge) {
        std::vector<std::string> warnings;
        tree_ = ResourceTree::discover(config_.resources, discovery_, platform_, warnings);
        discoveredAt_ = now;
        for (const auto& warning : warnings)
            log::warning("discovery: " + warning);
        log::debug("discovery: " + std::to_string(tree_->size()) + " URIs");
    }
    return tree_;
}

HttpResult ResourceService::error(int status, const std::string& messageKey, const std::string& message,
                                  const std::vector<std::string>& args)
{
    // Message IDs from the DMTF Base message registry, version 1.0.
    const std::string id = "Base.1.0." + messageKey;
    Json info = Json::object();
    info["MessageId"] = id;
    info["Message"] = message;
    Json messageArgs = Json::array();
    for (const auto& arg : args)
        messageArgs.push_back(arg);
    info["MessageArgs"] = std::move(messageArgs);
    info["MessageSeverity"] = "Critical";
    Json extended = Json::array();
    extended.push_back(std::move(info));

    HttpResult result;
    result.status = status;
    result.body = Json::object();
    result.body["error"]["code"] = id;
    result.body["error"]["message"] = message;
    result.body["error"]["@Message.ExtendedInfo"] = std::move(extended);
    return result;
}

namespace {
Json toJson(const Value& value)
{
    struct Visitor {
        Json operator()(std::monostate) const { return nullptr; }
        Json operator()(bool v) const { return v; }
        Json operator()(std::int64_t v) const { return v; }
        Json operator()(std::uint64_t v) const { return v; }
        Json operator()(double v) const { return v; }
        Json operator()(const std::string& v) const { return v; }
        Json operator()(const StringList& v) const
        {
            Json array = Json::array();
            for (const auto& item : v)
                array.push_back(item);
            return array;
        }
    };
    return std::visit(Visitor{}, value);
}
}  // namespace

PropertyMap ResourceService::collect(const ResourceNode& node)
{
    PropertyMap map;
    for (auto& entry : engine_.collect(node.context))
        map[entry.def->path] = std::move(entry.result);
    return map;
}

std::optional<Health> ResourceService::health(const ResourceNode& node, const ResourceTree& tree)
{
    if (node.def->type != "Sensor" && node.def->type != "Drive" && node.def->type != "Memory")
        return std::nullopt;  // no rule: Health is omitted rather than assumed
    const PropertyMap own = collect(node);
    std::map<std::string, PropertyMap> subresourceResults;
    for (const auto& nav : node.navigation) {
        const ResourceNode* child = tree.find(nav.second);
        if (child && child->kind == ResourceNode::Kind::Resource && child->def->singleton)
            subresourceResults[child->def->type] = collect(*child);
    }
    HealthInputs inputs{own, {}};
    for (const auto& entry : subresourceResults)
        inputs.subresources[entry.first] = &entry.second;
    return evaluateHealth(node.def->type, inputs);
}

std::optional<Health> ResourceService::rollup(const ResourceNode& node, const ResourceTree& tree, int depth)
{
    std::vector<std::optional<Health>> values{health(node, tree)};
    if (depth < 8)
        for (const auto& uri : node.subordinates)
            if (const ResourceNode* child = tree.find(uri))
                values.push_back(rollup(*child, tree, depth + 1));
    return worst(values);
}

Json ResourceService::buildCollection(const ResourceNode& node) const
{
    Json doc = Json::object();
    doc["@odata.id"] = node.uri;
    doc["@odata.type"] = node.def->collectionOdataType();
    doc["Name"] = node.name;
    doc["Members@odata.count"] = static_cast<std::uint64_t>(node.members.size());
    Json members = Json::array();  // always an array, even when empty
    for (const auto& uri : node.members) {
        Json member = Json::object();
        member["@odata.id"] = uri;
        members.push_back(std::move(member));
    }
    doc["Members"] = std::move(members);
    return doc;
}

Json ResourceService::buildResource(const ResourceNode& node, const ResourceTree& tree)
{
    const ResourceTypeDef& def = *node.def;
    Json doc = Json::object();
    doc["@odata.id"] = node.uri;
    doc["@odata.type"] = def.odataType();
    doc["Id"] = node.context.id;
    doc["Name"] = node.name;
    if (def.type == "ServiceRoot")
        doc["RedfishVersion"] = config_.resources.redfishVersion();

    for (auto& entry : engine_.collect(node.context)) {
        const PropertyDef& property = *entry.def;
        const CollectionResult& result = entry.result;
        if (result.ok()) {
            doc.setPath(property.path, toJson(result.value));
        } else if (result.availability == Availability::Unsupported) {
            log::debug(node.uri + " " + property.path + " omitted: " + result.diagnostic);
        } else if (property.nullable) {
            doc.setPath(property.path, nullptr);
            log::debug(node.uri + " " + property.path + " null (" + toString(result.availability) +
                       "): " + result.diagnostic);
        } else {
            log::info(node.uri + " " + property.path + " omitted (not nullable, " +
                      toString(result.availability) + "): " + result.diagnostic);
        }
    }

    if (def.hasStatus) {
        doc["Status"]["State"] = node.state;
        if (const auto own = health(node, tree))
            doc["Status"]["Health"] = toString(*own);
        if (def.type == "ComputerSystem" || def.type == "Chassis")
            if (const auto rolled = rollup(node, tree, 0))
                doc["Status"]["HealthRollup"] = toString(*rolled);
    }

    for (const auto& nav : node.navigation)
        doc[nav.first]["@odata.id"] = nav.second;

    for (const auto& link : def.links) {
        const ResourceTypeDef* target = config_.resources.find(link.second);
        if (!target || !target->implemented)
            continue;
        Json array = Json::array();
        for (const ResourceNode* other : tree.ofType(link.second)) {
            Json ref = Json::object();
            ref["@odata.id"] = other->uri;
            array.push_back(std::move(ref));
        }
        doc.setPath(link.first, std::move(array));
    }

    if (def.type == "ServiceRoot")
        doc["Links"] = Json::object();  // Sessions is not implemented (out of scope)
    return doc;
}

HttpResult ResourceService::get(const std::string& rawPath)
{
    const std::string path = normalizePath(rawPath);
    try {
        if (path == "/redfish") {
            HttpResult result;
            result.body = Json::object();
            result.body["v1"] = "/redfish/v1/";
            return result;
        }
        const auto snapshot = tree();
        if (const ResourceNode* node = snapshot->find(path)) {
            HttpResult result;
            result.body = node->kind == ResourceNode::Kind::Collection ? buildCollection(*node)
                                                                       : buildResource(*node, *snapshot);
            return result;
        }
        if (const std::string* target = snapshot->redirect(path)) {
            HttpResult result;
            result.status = 301;
            result.headers.emplace_back("Location", *target);
            return result;
        }
        return error(404, "ResourceMissingAtURI", "The resource at the URI " + path + " was not found.", {path});
    } catch (const std::exception& failure) {
        log::error("GET " + path + " failed: " + failure.what());
        return error(500, "InternalError", "The request failed due to an internal service error.");
    }
}

}  // namespace hwtel
