#include "telemetry/CollectionResult.h"

#include <sstream>

namespace hwtel {

const char* toString(Availability availability)
{
    switch (availability) {
    case Availability::Available: return "Available";
    case Availability::Unsupported: return "Unsupported";
    case Availability::Unavailable: return "Unavailable";
    case Availability::PermissionDenied: return "PermissionDenied";
    case Availability::InvalidData: return "InvalidData";
    }
    return "Unknown";
}

CollectionResult CollectionResult::available(Value value, std::string source)
{
    CollectionResult result;
    result.availability = Availability::Available;
    result.value = std::move(value);
    result.source = std::move(source);
    result.timestamp = std::chrono::system_clock::now();
    return result;
}

namespace {
CollectionResult make(Availability availability, std::string diagnostic)
{
    CollectionResult result;
    result.availability = availability;
    result.diagnostic = std::move(diagnostic);
    result.timestamp = std::chrono::system_clock::now();
    return result;
}
}  // namespace

CollectionResult CollectionResult::unsupported(std::string diagnostic)
{
    return make(Availability::Unsupported, std::move(diagnostic));
}

CollectionResult CollectionResult::unavailable(std::string diagnostic)
{
    return make(Availability::Unavailable, std::move(diagnostic));
}

CollectionResult CollectionResult::permissionDenied(std::string diagnostic)
{
    return make(Availability::PermissionDenied, std::move(diagnostic));
}

CollectionResult CollectionResult::invalid(std::string diagnostic)
{
    return make(Availability::InvalidData, std::move(diagnostic));
}

CollectionResult CollectionResult::withValue(Value newValue) const
{
    CollectionResult copy = *this;
    copy.value = std::move(newValue);
    return copy;
}

CollectionResult CollectionResult::failed(Availability newAvailability, std::string why) const
{
    CollectionResult copy = *this;
    copy.availability = newAvailability;
    copy.value = std::monostate{};
    copy.diagnostic = source.empty() ? std::move(why) : source + ": " + why;
    return copy;
}

int failureRank(Availability availability)
{
    switch (availability) {
    case Availability::Unsupported: return 0;
    case Availability::Unavailable: return 1;
    case Availability::InvalidData: return 2;
    case Availability::PermissionDenied: return 3;
    case Availability::Available: return 4;
    }
    return 0;
}

std::string describe(const Value& value)
{
    struct Visitor {
        std::string operator()(std::monostate) const { return "<none>"; }
        std::string operator()(bool v) const { return v ? "true" : "false"; }
        std::string operator()(std::int64_t v) const { return std::to_string(v); }
        std::string operator()(std::uint64_t v) const { return std::to_string(v); }
        std::string operator()(double v) const
        {
            std::ostringstream out;
            out << v;
            return out.str();
        }
        std::string operator()(const std::string& v) const { return '"' + v + '"'; }
        std::string operator()(const StringList& v) const
        {
            std::string out = "[";
            for (std::size_t i = 0; i < v.size(); ++i)
                out += (i ? "," : "") + ('"' + v[i] + '"');
            return out + "]";
        }
    };
    return std::visit(Visitor{}, value);
}

}  // namespace hwtel
