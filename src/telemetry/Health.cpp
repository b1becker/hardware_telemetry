#include "telemetry/Health.h"

namespace hwtel {

const char* toString(Health health)
{
    switch (health) {
    case Health::OK: return "OK";
    case Health::Warning: return "Warning";
    case Health::Critical: return "Critical";
    }
    return "?";
}

namespace {

std::optional<double> number(const PropertyMap& map, const std::string& path)
{
    const auto it = map.find(path);
    if (it == map.end() || !it->second.ok())
        return std::nullopt;
    const Value& v = it->second.value;
    if (const auto* d = std::get_if<double>(&v))
        return *d;
    if (const auto* i = std::get_if<std::int64_t>(&v))
        return static_cast<double>(*i);
    if (const auto* u = std::get_if<std::uint64_t>(&v))
        return static_cast<double>(*u);
    return std::nullopt;
}

std::optional<Health> sensorHealth(const PropertyMap& own)
{
    const auto reading = number(own, "Reading");
    const auto caution = number(own, "Thresholds.UpperCaution.Reading");
    const auto critical = number(own, "Thresholds.UpperCritical.Reading");
    if (!reading || (!caution && !critical))
        return std::nullopt;
    if (critical && *reading >= *critical)
        return Health::Critical;
    if (caution && *reading >= *caution)
        return Health::Warning;
    return Health::OK;
}

std::optional<Health> driveHealth(const HealthInputs& inputs)
{
    const auto metrics = inputs.subresources.find("DriveMetrics");
    if (metrics == inputs.subresources.end() || !metrics->second)
        return std::nullopt;
    const auto used = number(*metrics->second, "NVMeSMART.PercentageUsed");
    if (used && *used >= 100)
        return Health::Warning;
    return std::nullopt;
}

std::optional<Health> memoryHealth(const HealthInputs& inputs)
{
    const auto metrics = inputs.subresources.find("MemoryMetrics");
    if (metrics == inputs.subresources.end() || !metrics->second)
        return std::nullopt;
    const auto errors = number(*metrics->second, "CurrentPeriod.UncorrectableECCErrorCount");
    if (errors && *errors > 0)
        return Health::Critical;
    return std::nullopt;
}

}  // namespace

std::optional<Health> evaluateHealth(const std::string& resourceType, const HealthInputs& inputs)
{
    if (resourceType == "Sensor")
        return sensorHealth(inputs.own);
    if (resourceType == "Drive")
        return driveHealth(inputs);
    if (resourceType == "Memory")
        return memoryHealth(inputs);
    return std::nullopt;
}

std::optional<Health> worst(const std::vector<std::optional<Health>>& values)
{
    std::optional<Health> result;
    for (const auto& value : values)
        if (value && (!result || static_cast<int>(*value) > static_cast<int>(*result)))
            result = value;
    return result;
}

}  // namespace hwtel
