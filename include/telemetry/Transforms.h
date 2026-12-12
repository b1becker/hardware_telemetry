#pragma once

// Named normalization functions referenced from config/telemetry.json
// ("transform": "khz_to_mhz").  Each takes an Available result (usually a
// string from a reader) and returns a typed, normalized result.
//
// A transform may also decide that a source does not apply:
//   Unsupported -> try the next candidate source (e.g. a DMI placeholder
//                  string such as "To Be Filled By O.E.M.")
//   InvalidData -> the source exists but its content cannot be interpreted
//   Unavailable -> the source reports "unknown right now" (e.g. speed -1)

#include "telemetry/CollectionResult.h"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace hwtel {

using TransformFn = std::function<CollectionResult(const CollectionResult&)>;

class TransformRegistry {
public:
    // Registry pre-populated with every built-in transform.
    static const TransformRegistry& builtin();

    void add(const std::string& name, TransformFn fn, std::string description);
    bool contains(const std::string& name) const;
    const TransformFn* find(const std::string& name) const;
    std::vector<std::string> names() const;

    // Apply a chain of transforms in order; stops at the first failure.
    CollectionResult apply(const std::vector<std::string>& chain, CollectionResult input) const;

private:
    struct Entry {
        TransformFn fn;
        std::string description;
    };
    std::map<std::string, Entry> entries_;
};

// Individual conversions, exposed for unit tests and specialized collectors.
std::string unixToIso8601(std::int64_t seconds);
std::string millisecondsToIsoDuration(std::uint64_t milliseconds);
std::optional<std::string> smbiosChassisTypeToRedfish(std::uint64_t smbiosType);
std::optional<std::string> machineToProcessorArchitecture(const std::string& machine);
std::optional<std::string> machineToInstructionSet(const std::string& machine);

// Raspberry Pi firmware throttling flags (vcgencmd get_throttled).
struct PiThrottleState {
    bool throttled = false;
    StringList causes;  // Redfish ThrottleCause values
};
PiThrottleState decodePiThrottled(std::uint64_t flags);

}  // namespace hwtel
