#pragma once

// In-memory form of config/telemetry.json: for each Redfish resource type, the
// properties to collect and their ordered candidate Linux sources.
//
// The registry is validated when it is loaded.  Validation errors (unknown
// reader, transform, function or command; unknown placeholder; duplicate
// property; bad type) prevent the daemon from starting, with a message that
// names the offending entry.

#include "telemetry/CollectionResult.h"

#include <map>
#include <set>
#include <string>
#include <vector>

namespace hwtel {

enum class Requirement { Required, Conditional, Stretch, Supplementary };
enum class ValueType { String, Integer, Number, Boolean, StringArray, Enum, DateTime, Duration, Object };
enum class PropertyStatus { Implemented, Pending };
enum class ReaderKind { File, KeyValue, Field, Command, Function, Constant, Context };

const char* toString(Requirement value);
const char* toString(ValueType value);
const char* toString(PropertyStatus value);
const char* toString(ReaderKind value);

// When a source applies.  All listed conditions must hold.
struct SourceCondition {
    std::vector<std::string> pathExists;   // placeholders allowed
    std::vector<std::string> pathMissing;  // placeholders allowed
    std::map<std::string, std::string> contextEquals;
    bool empty() const { return pathExists.empty() && pathMissing.empty() && contextEquals.empty(); }
};

struct SourceDef {
    ReaderKind reader = ReaderKind::File;
    std::string path;                    // File, KeyValue, Field
    std::string key;                     // KeyValue key; Context variable name
    std::string separator = ":";         // KeyValue
    std::size_t index = 0;               // Field
    std::string command;                 // Command (allowlisted name)
    std::vector<std::string> args;       // Command arguments
    std::string function;                // Function
    Value constant;                      // Constant
    std::vector<std::string> transforms; // applied in order
    SourceCondition when;
    std::string note;                    // semantics / limitations of this source
    bool verified = false;               // observed on real target hardware
};

struct PropertyDef {
    std::string resourceType;  // e.g. "ComputerSystem"
    std::string path;          // Redfish property path, dotted for nesting
    std::string checklist;     // checklist section, e.g. "4.1"
    Requirement requirement = Requirement::Required;
    ValueType type = ValueType::String;
    std::vector<std::string> enumValues;
    bool nullable = true;      // may be null when temporarily unavailable
    std::string unit;
    std::string refresh;       // refresh class name, e.g. "inventory"
    PropertyStatus status = PropertyStatus::Pending;
    std::map<std::string, std::string> verification;  // platform -> state
    std::vector<SourceDef> sources;
    std::string notes;
};

// Names the registry may refer to; supplied by the daemon so the registry
// can be validated without depending on the engine.
struct RegistryVocabulary {
    std::set<std::string> transforms;
    std::set<std::string> functions;
    std::set<std::string> commands;
    // resource type -> context variables its discovery provides
    std::map<std::string, std::set<std::string>> resourceContexts;
};

struct RegistryDiagnostics {
    std::vector<std::string> errors;
    std::vector<std::string> warnings;
    bool ok() const { return errors.empty(); }
};

class TelemetryRegistry {
public:
    // Parse and validate.  On failure the returned registry is empty and
    // diagnostics.errors explains why.
    static TelemetryRegistry loadFile(const std::string& file, const RegistryVocabulary& vocabulary,
                                      RegistryDiagnostics& diagnostics);
    static TelemetryRegistry loadString(const std::string& json, const RegistryVocabulary& vocabulary,
                                        RegistryDiagnostics& diagnostics);

    const std::vector<PropertyDef>& properties(const std::string& resourceType) const;
    const PropertyDef* find(const std::string& resourceType, const std::string& path) const;
    std::vector<std::string> resourceTypes() const;

    // Refresh class -> seconds (0 = collect once and keep while available).
    const std::map<std::string, unsigned>& refreshIntervals() const { return refreshIntervals_; }

private:
    std::map<std::string, std::vector<PropertyDef>> byResource_;
    std::map<std::string, unsigned> refreshIntervals_;
};

// "{cpu}" style placeholders in a template, in order of appearance.
std::vector<std::string> placeholdersIn(const std::string& text);

}  // namespace hwtel
