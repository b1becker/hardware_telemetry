#include "discovery/Discovery.h"

#include <optional>

#include <algorithm>
#include <cctype>

namespace hwtel {

void DiscoveryRegistry::add(const std::string& name, DiscoveryFn fn)
{
    mechanisms_[name] = std::move(fn);
}

const DiscoveryFn* DiscoveryRegistry::find(const std::string& name) const
{
    const auto it = mechanisms_.find(name);
    return it == mechanisms_.end() ? nullptr : &it->second;
}

std::set<std::string> DiscoveryRegistry::names() const
{
    std::set<std::string> out;
    for (const auto& entry : mechanisms_)
        out.insert(entry.first);
    return out;
}

bool isValidResourceId(const std::string& id)
{
    return !id.empty() && id.size() <= 64 && id != "." && id != ".." &&
           std::all_of(id.begin(), id.end(), [](unsigned char c) {
               return std::isalnum(c) || c == '_' || c == '-' || c == '.';
           });
}

// ---- processors --------------------------------------------------------------

std::vector<DiscoveredInstance> discoverProcessors(const Platform& platform)
{
    // Logical CPUs that exist (online or not).  "present" is preferred; the
    // directory listing is the fallback for kernels without it.
    std::vector<unsigned> cpus;
    const auto present = readText(platform.fs, "/sys/devices/system/cpu/present");
    if (present.ok()) {
        if (const auto list = parseCpuList(std::get<std::string>(present.value)))
            cpus = *list;
    }
    if (cpus.empty()) {
        for (const auto& name : listDirectory(platform.fs, "/sys/devices/system/cpu", "cpu")) {
            if (const auto number = parseU64(name.substr(3)))
                cpus.push_back(static_cast<unsigned>(*number));
        }
        std::sort(cpus.begin(), cpus.end());
    }

    // Group logical CPUs into physical packages.  physical_package_id is the
    // kernel's stable socket/package number; it is -1 or missing on some ARM
    // systems, which have a single package.
    std::map<long long, std::vector<unsigned>> packages;
    std::vector<unsigned> unknown;
    for (unsigned cpu : cpus) {
        const auto id = readText(platform.fs, "/sys/devices/system/cpu/cpu" + std::to_string(cpu) +
                                                  "/topology/physical_package_id");
        const auto value = id.ok() ? parseI64(std::get<std::string>(id.value)) : std::nullopt;
        if (value && *value >= 0)
            packages[*value].push_back(cpu);
        else
            unknown.push_back(cpu);  // offline CPU with hidden topology, or -1
    }
    // CPUs without package information belong to the only package if there is
    // exactly one; otherwise their package cannot be determined.
    if (packages.size() <= 1)
        for (unsigned cpu : unknown)
            packages[packages.empty() ? 0 : packages.begin()->first].push_back(cpu);

    std::vector<DiscoveredInstance> instances;
    for (auto& [package, members] : packages) {
        std::sort(members.begin(), members.end());
        DiscoveredInstance instance;
        instance.id = "CPU" + std::to_string(package);
        instance.name = "Processor " + std::to_string(package);
        std::string list;
        std::optional<unsigned> firstOnline;
        for (unsigned cpu : members) {
            list += (list.empty() ? "" : ",") + std::to_string(cpu);
            // Former API: one resource per logical CPU, Id = CPU number.
            instance.aliases.push_back(std::to_string(cpu));
            const auto online = readText(platform.fs, "/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/online");
            // cpu0 often has no "online" file because it cannot be offlined.
            if (!firstOnline && (!online.ok() || std::get<std::string>(online.value) != "0"))
                firstOnline = cpu;
        }
        // Per-package files (cpufreq, thermal_throttle) are read through an
        // online CPU: an offline CPU hides its cpufreq and topology directories.
        const unsigned representative = firstOnline.value_or(members.front());
        instance.vars = {{"package", std::to_string(package)},
                         {"cpus", list},
                         {"firstCpu", "cpu" + std::to_string(representative)}};
        const bool anyOnline = firstOnline.has_value();
        instance.state = anyOnline ? "Enabled" : "Disabled";
        instances.push_back(std::move(instance));
    }
    return instances;
}

namespace {

std::vector<DiscoveredInstance> singleton(const DiscoveryRequest& request)
{
    DiscoveredInstance instance;
    instance.id = request.type.id;
    instance.name = request.type.name.empty() ? request.type.type : request.type.name;
    return {instance};
}

// One sub-resource per parent (e.g. ProcessorMetrics), inheriting its variables.
std::vector<DiscoveredInstance> perParent(const DiscoveryRequest& request)
{
    DiscoveredInstance instance;
    instance.id = request.type.id;
    instance.name = request.type.name.empty() ? request.type.type : request.type.name;
    instance.vars = request.parentVars;
    return {instance};
}

DiscoveryRegistry makeBuiltin()
{
    DiscoveryRegistry registry;
    registry.add("singleton", singleton);
    registry.add("per_parent", perParent);
    registry.add("processors", [](const DiscoveryRequest& request) {
        return discoverProcessors(request.platform);
    });
    // Mechanisms for resource types that are defined but not implemented yet.
    // They discover nothing, so even if enabled they could not serve data
    // that has not been verified.
    for (const char* pending : {"memory_modules", "drives", "network_interfaces", "network_adapters",
                                "network_ports", "sensors"})
        registry.add(pending, [](const DiscoveryRequest&) { return std::vector<DiscoveredInstance>{}; });
    return registry;
}

}  // namespace

const DiscoveryRegistry& DiscoveryRegistry::builtin()
{
    static const DiscoveryRegistry registry = makeBuiltin();
    return registry;
}

}  // namespace hwtel
