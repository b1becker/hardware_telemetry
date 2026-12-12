#include "telemetry/TelemetryRegistry.h"

#include "crow/json.h"

#include <fstream>
#include <sstream>

namespace hwtel {

const char* toString(Requirement value)
{
    switch (value) {
    case Requirement::Required: return "Required";
    case Requirement::Conditional: return "Conditional";
    case Requirement::Stretch: return "Stretch";
    case Requirement::Supplementary: return "Supplementary";
    }
    return "?";
}

const char* toString(ValueType value)
{
    switch (value) {
    case ValueType::String: return "string";
    case ValueType::Integer: return "integer";
    case ValueType::Number: return "number";
    case ValueType::Boolean: return "boolean";
    case ValueType::StringArray: return "string_array";
    case ValueType::Enum: return "enum";
    case ValueType::DateTime: return "date-time";
    case ValueType::Duration: return "duration";
    case ValueType::Object: return "object";
    }
    return "?";
}

const char* toString(PropertyStatus value)
{
    return value == PropertyStatus::Implemented ? "implemented" : "pending";
}

const char* toString(ReaderKind value)
{
    switch (value) {
    case ReaderKind::File: return "file";
    case ReaderKind::KeyValue: return "key_value";
    case ReaderKind::Field: return "field";
    case ReaderKind::Command: return "command";
    case ReaderKind::Function: return "function";
    case ReaderKind::Constant: return "constant";
    case ReaderKind::Context: return "context";
    }
    return "?";
}

std::vector<std::string> placeholdersIn(const std::string& text)
{
    std::vector<std::string> names;
    std::size_t start = 0;
    while ((start = text.find('{', start)) != std::string::npos) {
        const std::size_t end = text.find('}', start);
        if (end == std::string::npos)
            break;
        names.push_back(text.substr(start + 1, end - start - 1));
        start = end + 1;
    }
    return names;
}

namespace {

using crow::json::rvalue;
using crow::json::type;

const std::map<std::string, Requirement> kRequirements = {
    {"Required", Requirement::Required}, {"Conditional", Requirement::Conditional},
    {"Stretch", Requirement::Stretch}, {"Supplementary", Requirement::Supplementary}};
const std::map<std::string, ValueType> kTypes = {
    {"string", ValueType::String}, {"integer", ValueType::Integer}, {"number", ValueType::Number},
    {"boolean", ValueType::Boolean}, {"string_array", ValueType::StringArray}, {"enum", ValueType::Enum},
    {"date-time", ValueType::DateTime}, {"duration", ValueType::Duration}, {"object", ValueType::Object}};
const std::map<std::string, ReaderKind> kReaders = {
    {"file", ReaderKind::File}, {"key_value", ReaderKind::KeyValue}, {"field", ReaderKind::Field},
    {"command", ReaderKind::Command}, {"function", ReaderKind::Function},
    {"constant", ReaderKind::Constant}, {"context", ReaderKind::Context}};
const std::set<std::string> kVerificationStates = {"verified", "absent", "fixture", "untested"};

class Parser {
public:
    Parser(const RegistryVocabulary& vocabulary, RegistryDiagnostics& diagnostics)
        : vocabulary_(vocabulary), diag_(diagnostics)
    {
    }

    void error(const std::string& where, const std::string& message)
    {
        diag_.errors.push_back(where + ": " + message);
    }
    void warning(const std::string& where, const std::string& message)
    {
        diag_.warnings.push_back(where + ": " + message);
    }

    std::string str(const rvalue& node, const std::string& key, const std::string& where, bool required = true)
    {
        if (!node.has(key)) {
            if (required)
                error(where, "missing \"" + key + "\"");
            return {};
        }
        if (node[key].t() != type::String) {
            error(where, "\"" + key + "\" must be a string");
            return {};
        }
        return node[key].s();
    }

    std::vector<std::string> strList(const rvalue& node, const std::string& key, const std::string& where)
    {
        std::vector<std::string> out;
        if (!node.has(key))
            return out;
        const rvalue& value = node[key];
        if (value.t() == type::String) {
            out.push_back(value.s());
            return out;
        }
        if (value.t() != type::List) {
            error(where, "\"" + key + "\" must be a string or a list of strings");
            return out;
        }
        for (const auto& item : value) {
            if (item.t() != type::String)
                error(where, "\"" + key + "\" entries must be strings");
            else
                out.push_back(item.s());
        }
        return out;
    }

    void checkObjectKeys(const rvalue& node, const std::set<std::string>& allowed, const std::string& where)
    {
        std::set<std::string> seen;
        for (const auto& key : node.keys()) {
            if (!seen.insert(key).second)
                error(where, "duplicate key \"" + key + "\"");
            if (!allowed.count(key))
                error(where, "unknown key \"" + key + "\"");
        }
    }

    void checkPlaceholders(const std::string& text, const std::string& resourceType, const std::string& where)
    {
        const auto context = vocabulary_.resourceContexts.find(resourceType);
        for (const auto& name : placeholdersIn(text)) {
            if (context == vocabulary_.resourceContexts.end() || !context->second.count(name))
                error(where, "placeholder {" + name + "} is not provided by " + resourceType + " discovery");
        }
    }

    Value constant(const rvalue& node, const std::string& where)
    {
        switch (node.t()) {
        case type::String: return std::string(node.s());
        case type::True: return true;
        case type::False: return false;
        case type::Number:
            if (node.nt() == crow::json::num_type::Floating_point)
                return node.d();
            if (node.nt() == crow::json::num_type::Signed_integer)
                return static_cast<std::int64_t>(node.i());
            return static_cast<std::uint64_t>(node.u());
        default:
            error(where, "constant must be a string, number or boolean");
            return std::monostate{};
        }
    }

    SourceDef source(const rvalue& node, const PropertyDef& property, const std::string& where)
    {
        SourceDef source;
        if (node.t() != type::Object) {
            error(where, "source must be an object");
            return source;
        }
        checkObjectKeys(node, {"reader", "path", "key", "separator", "index", "command", "args", "function",
                               "value", "transform", "when", "note", "verified"},
                        where);
        const std::string reader = str(node, "reader", where);
        const auto kind = kReaders.find(reader);
        if (kind == kReaders.end()) {
            if (!reader.empty())
                error(where, "unknown reader \"" + reader + "\"");
            return source;
        }
        source.reader = kind->second;
        const bool pending = property.status == PropertyStatus::Pending;

        switch (source.reader) {
        case ReaderKind::File:
        case ReaderKind::KeyValue:
        case ReaderKind::Field:
            source.path = str(node, "path", where);
            // Absolute, or starting with a placeholder that discovery fills
            // with an absolute path (checked again after expansion).
            if (!source.path.empty() && source.path.front() != '/' && source.path.front() != '{')
                error(where, "path must be absolute: " + source.path);
            checkPlaceholders(source.path, property.resourceType, where);
            if (source.reader == ReaderKind::KeyValue) {
                source.key = str(node, "key", where);
                if (node.has("separator"))
                    source.separator = str(node, "separator", where);
            }
            if (source.reader == ReaderKind::Field) {
                if (!node.has("index") || node["index"].t() != type::Number ||
                    node["index"].nt() == crow::json::num_type::Floating_point || node["index"].i() < 0)
                    error(where, "field reader needs a non-negative integer \"index\"");
                else
                    source.index = static_cast<std::size_t>(node["index"].u());
            }
            break;
        case ReaderKind::Command:
            source.command = str(node, "command", where);
            source.args = strList(node, "args", where);
            for (const auto& arg : source.args)
                checkPlaceholders(arg, property.resourceType, where);
            if (!source.command.empty() && !vocabulary_.commands.count(source.command))
                error(where, "command \"" + source.command + "\" is not on the allowlist");
            break;
        case ReaderKind::Function:
            source.function = str(node, "function", where);
            if (!pending && !source.function.empty() && !vocabulary_.functions.count(source.function))
                error(where, "unknown function \"" + source.function + "\"");
            break;
        case ReaderKind::Constant:
            if (!node.has("value"))
                error(where, "constant reader needs \"value\"");
            else
                source.constant = constant(node["value"], where);
            if (!node.has("note"))
                error(where, "constant sources must explain themselves in \"note\"");
            break;
        case ReaderKind::Context:
            source.key = str(node, "key", where);
            checkPlaceholders("{" + source.key + "}", property.resourceType, where);
            break;
        }

        source.transforms = strList(node, "transform", where);
        for (const auto& name : source.transforms)
            if (!vocabulary_.transforms.count(name))
                error(where, "unknown transform \"" + name + "\"");

        if (node.has("when")) {
            const rvalue& when = node["when"];
            checkObjectKeys(when, {"path_exists", "path_missing", "context"}, where + ".when");
            source.when.pathExists = strList(when, "path_exists", where);
            source.when.pathMissing = strList(when, "path_missing", where);
            for (const auto& path : source.when.pathExists)
                checkPlaceholders(path, property.resourceType, where);
            for (const auto& path : source.when.pathMissing)
                checkPlaceholders(path, property.resourceType, where);
            if (when.has("context")) {
                for (const auto& entry : when["context"]) {
                    if (entry.t() != type::String) {
                        error(where, "when.context values must be strings");
                        continue;
                    }
                    source.when.contextEquals[std::string(entry.key())] = entry.s();
                    checkPlaceholders("{" + std::string(entry.key()) + "}", property.resourceType, where);
                }
            }
        }
        source.note = str(node, "note", where, false);
        if (node.has("verified")) {
            if (node["verified"].t() == type::True)
                source.verified = true;
            else if (node["verified"].t() != type::False)
                error(where, "\"verified\" must be a boolean");
        }
        return source;
    }

    PropertyDef property(const std::string& resourceType, const std::string& path, const rvalue& node)
    {
        const std::string where = resourceType + "." + path;
        PropertyDef property;
        property.resourceType = resourceType;
        property.path = path;
        if (node.t() != type::Object) {
            error(where, "property definition must be an object");
            return property;
        }
        checkObjectKeys(node, {"checklist", "requirement", "type", "enum", "nullable", "unit", "refresh",
                               "status", "verification", "sources", "notes"},
                        where);

        property.checklist = str(node, "checklist", where);
        const std::string requirement = str(node, "requirement", where);
        if (kRequirements.count(requirement))
            property.requirement = kRequirements.at(requirement);
        else if (!requirement.empty())
            error(where, "requirement must be Required, Conditional, Stretch or Supplementary, not \"" + requirement + "\"");

        const std::string typeName = str(node, "type", where);
        if (kTypes.count(typeName))
            property.type = kTypes.at(typeName);
        else if (!typeName.empty())
            error(where, "unsupported data type \"" + typeName + "\"");
        property.enumValues = strList(node, "enum", where);
        if (property.type == ValueType::Enum && property.enumValues.empty())
            error(where, "enum properties must list their allowed values in \"enum\"");

        if (!node.has("nullable") || (node["nullable"].t() != type::True && node["nullable"].t() != type::False))
            error(where, "\"nullable\" (boolean, from the DMTF schema) is required");
        else
            property.nullable = node["nullable"].t() == type::True;

        property.unit = str(node, "unit", where, false);
        property.refresh = str(node, "refresh", where);
        if (!property.refresh.empty() && !refreshIntervals_.count(property.refresh))
            error(where, "unknown refresh class \"" + property.refresh + "\"");

        const std::string status = str(node, "status", where);
        if (status == "implemented")
            property.status = PropertyStatus::Implemented;
        else if (status == "pending")
            property.status = PropertyStatus::Pending;
        else if (!status.empty())
            error(where, "status must be implemented or pending, not \"" + status + "\"");

        if (node.has("verification")) {
            for (const auto& entry : node["verification"]) {
                const std::string state = entry.t() == type::String ? std::string(entry.s()) : std::string();
                if (!kVerificationStates.count(state))
                    error(where, "verification." + std::string(entry.key()) + " must be verified, absent, fixture or untested");
                property.verification[std::string(entry.key())] = state;
            }
        }

        if (!node.has("sources") || node["sources"].t() != type::List) {
            error(where, "\"sources\" must be a list");
        } else {
            std::size_t index = 0;
            for (const auto& item : node["sources"])
                property.sources.push_back(source(item, property, where + ".sources[" + std::to_string(index++) + "]"));
        }
        if (property.status == PropertyStatus::Implemented && property.type == ValueType::Object)
            error(where, "object-valued properties are not supported by the engine yet; keep them pending");
        if (property.status == PropertyStatus::Implemented && property.sources.empty())
            error(where, "implemented property has no sources");
        property.notes = str(node, "notes", where, false);
        if (property.status == PropertyStatus::Pending && property.notes.empty())
            warning(where, "pending property should explain what is missing in \"notes\"");
        return property;
    }

    void parse(const rvalue& root)
    {
        if (!root) {
            error("telemetry.json", "not valid JSON");
            return;
        }
        if (root.t() != type::Object) {
            error("telemetry.json", "top level must be an object");
            return;
        }
        checkObjectKeys(root, {"$comment", "formatVersion", "refreshIntervals", "resources"}, "telemetry.json");
        if (!root.has("formatVersion") || root["formatVersion"].t() != type::Number || root["formatVersion"].i() != 1)
            error("telemetry.json", "formatVersion must be 1");
        if (root.has("refreshIntervals")) {
            for (const auto& entry : root["refreshIntervals"]) {
                if (entry.t() != type::Number || entry.nt() == crow::json::num_type::Floating_point || entry.i() < 0)
                    error("refreshIntervals." + std::string(entry.key()), "must be a non-negative whole number of seconds");
                else
                    refreshIntervals_[std::string(entry.key())] = static_cast<unsigned>(entry.u());
            }
        }
        if (!root.has("resources") || root["resources"].t() != type::Object) {
            error("telemetry.json", "\"resources\" object is required");
            return;
        }
        std::set<std::string> seenTypes;
        for (const auto& resource : root["resources"]) {
            const std::string resourceType = std::string(resource.key());
            if (!seenTypes.insert(resourceType).second) {
                error(resourceType, "resource type listed twice");
                continue;
            }
            if (!vocabulary_.resourceContexts.count(resourceType))
                error(resourceType, "not a resource type defined in resources.json");
            if (resource.t() != type::Object) {
                error(resourceType, "must be an object of properties");
                continue;
            }
            std::set<std::string> seenPaths;
            for (const auto& prop : resource) {
                if (!seenPaths.insert(std::string(prop.key())).second) {
                    error(resourceType + "." + std::string(prop.key()), "duplicate property mapping");
                    continue;
                }
                byResource_[resourceType].push_back(property(resourceType, std::string(prop.key()), prop));
            }
        }
    }

    std::map<std::string, std::vector<PropertyDef>> byResource_;
    std::map<std::string, unsigned> refreshIntervals_;

private:
    const RegistryVocabulary& vocabulary_;
    RegistryDiagnostics& diag_;
};

}  // namespace

TelemetryRegistry TelemetryRegistry::loadString(const std::string& json, const RegistryVocabulary& vocabulary,
                                                RegistryDiagnostics& diagnostics)
{
    Parser parser(vocabulary, diagnostics);
    try {
        parser.parse(crow::json::load(json));
    } catch (const std::exception& error) {
        diagnostics.errors.push_back(std::string("telemetry.json: ") + error.what());
    }
    TelemetryRegistry registry;
    if (diagnostics.ok()) {
        registry.byResource_ = std::move(parser.byResource_);
        registry.refreshIntervals_ = std::move(parser.refreshIntervals_);
    }
    return registry;
}

TelemetryRegistry TelemetryRegistry::loadFile(const std::string& file, const RegistryVocabulary& vocabulary,
                                              RegistryDiagnostics& diagnostics)
{
    std::ifstream in(file);
    if (!in) {
        diagnostics.errors.push_back(file + ": cannot open");
        return {};
    }
    std::stringstream buffer;
    buffer << in.rdbuf();
    return loadString(buffer.str(), vocabulary, diagnostics);
}

const std::vector<PropertyDef>& TelemetryRegistry::properties(const std::string& resourceType) const
{
    static const std::vector<PropertyDef> none;
    const auto it = byResource_.find(resourceType);
    return it == byResource_.end() ? none : it->second;
}

const PropertyDef* TelemetryRegistry::find(const std::string& resourceType, const std::string& path) const
{
    for (const auto& property : properties(resourceType))
        if (property.path == path)
            return &property;
    return nullptr;
}

std::vector<std::string> TelemetryRegistry::resourceTypes() const
{
    std::vector<std::string> types;
    for (const auto& entry : byResource_)
        types.push_back(entry.first);
    return types;
}

}  // namespace hwtel
