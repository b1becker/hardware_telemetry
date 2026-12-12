#pragma once

// The outcome of collecting one telemetry property from one resource.
//
// Availability semantics follow checklist section 11:
//   Available         -> value is exposed
//   Unsupported       -> the hardware has no such source: property is omitted
//   Unavailable       -> supported, but the read failed right now: null
//   PermissionDenied  -> source exists but the daemon may not read it: null
//   InvalidData       -> source exists but its content is malformed: null
// Missing data is never converted into 0, "" or "OK".

#include <chrono>
#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace hwtel {

using StringList = std::vector<std::string>;

// std::monostate is "no value"; it never accompanies Availability::Available.
using Value = std::variant<std::monostate, bool, std::int64_t, std::uint64_t,
                           double, std::string, StringList>;

enum class Availability {
    Available,
    Unsupported,
    Unavailable,
    PermissionDenied,
    InvalidData,
};

const char* toString(Availability availability);

struct CollectionResult {
    Availability availability = Availability::Unsupported;
    Value value;
    std::string source;      // where the value came from, e.g. "file:/proc/stat"
    std::chrono::system_clock::time_point timestamp{};
    std::string diagnostic;  // why a value is missing, for logs and tests

    bool ok() const { return availability == Availability::Available; }

    static CollectionResult available(Value value, std::string source = {});
    static CollectionResult unsupported(std::string diagnostic = {});
    static CollectionResult unavailable(std::string diagnostic);
    static CollectionResult permissionDenied(std::string diagnostic);
    static CollectionResult invalid(std::string diagnostic);

    // Same availability/source/timestamp, new value (used by transforms).
    CollectionResult withValue(Value newValue) const;
    // Same source/timestamp, failed with a new availability and diagnostic.
    CollectionResult failed(Availability newAvailability, std::string why) const;
};

// When several candidate sources all fail, report the failure that says the
// most about the hardware: a source that exists but cannot be read proves the
// property is supported, so it outranks "not found".
int failureRank(Availability availability);

// Readable rendering of a value for logs and diagnostics.
std::string describe(const Value& value);

}  // namespace hwtel
