#include "discovery/Discovery.h"

#include <algorithm>
#include <cctype>
#include <optional>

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

// ---- shared helpers -----------------------------------------------------------

namespace {

std::optional<std::string> readTrimmed(const FileSystem& fs, const std::string& path)
{
    const auto result = readText(fs, path);
    if (!result.ok())
        return std::nullopt;
    return std::get<std::string>(result.value);
}

// Directory entries "<prefix><number>", ordered by number.
std::vector<std::pair<unsigned, std::string>> numbered(const FileSystem& fs, const std::string& dir,
                                                       const std::string& prefix)
{
    std::vector<std::pair<unsigned, std::string>> out;
    for (const auto& name : listDirectory(fs, dir, prefix))
        if (const auto number = parseU64(name.substr(prefix.size())))
            out.emplace_back(static_cast<unsigned>(*number), name);
    std::sort(out.begin(), out.end());
    return out;
}

std::string basename(const std::string& path)
{
    const auto slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

// Make an Id from hardware-derived text: characters outside [A-Za-z0-9_.-]
// become '_'.
std::string sanitizeId(const std::string& text)
{
    std::string id;
    for (unsigned char c : text)
        id += (std::isalnum(c) || c == '_' || c == '-' || c == '.') ? static_cast<char>(c) : '_';
    if (id.size() > 64)
        id.resize(64);
    return id;
}

// Give colliding Ids a distinguishing suffix (the source's own name).
void resolveDuplicateIds(std::vector<DiscoveredInstance>& instances, const std::vector<std::string>& suffixes)
{
    std::map<std::string, int> counts;
    for (const auto& instance : instances)
        ++counts[instance.id];
    for (std::size_t i = 0; i < instances.size(); ++i)
        if (counts[instances[i].id] > 1)
            instances[i].id = sanitizeId(instances[i].id + "_" + suffixes[i]);
}

}  // namespace

// ---- temperature sensors ------------------------------------------------------

std::vector<DiscoveredInstance> discoverTemperatureSensors(const Platform& platform)
{
    const FileSystem& fs = platform.fs;
    std::vector<DiscoveredInstance> sensors;
    std::vector<std::string> suffixes;

    // Thermal zones.  Known zone types get a descriptive Id and context; the
    // rest keep their kernel type name and no PhysicalContext (no guessing).
    struct KnownZone {
        const char* type;
        const char* id;
        const char* name;
        const char* context;
    };
    static const KnownZone known[] = {
        // bcm2835_thermal (Raspberry Pi): the SoC die sensor, which also holds the CPU cores.
        {"cpu-thermal", "SoC_Temp", "SoC Temperature", "CPU"},
        // x86_pkg_temp_thermal: one zone per CPU package.
        {"x86_pkg_temp", "CPU_Package_Temp", "CPU Package Temperature", "CPU"},
        {"acpitz", "ACPI_Zone_Temp", "ACPI Thermal Zone Temperature", ""},
    };
    std::set<std::string> zoneHwmonNames;
    for (const auto& [number, zone] : numbered(fs, "/sys/class/thermal", "thermal_zone")) {
        const std::string dir = "/sys/class/thermal/" + zone;
        const auto type = readTrimmed(fs, dir + "/type");
        if (!type || !fs.exists(dir + "/temp"))
            continue;
        // The thermal core registers a hwmon device for most zones, named after
        // the zone type with '-' replaced by '_'.  It reports the same reading.
        std::string hwmonName = *type;
        std::replace(hwmonName.begin(), hwmonName.end(), '-', '_');
        zoneHwmonNames.insert(hwmonName);

        DiscoveredInstance sensor;
        std::string context;
        sensor.id = sanitizeId(*type + "_Temp");
        sensor.name = *type + " temperature";
        for (const auto& entry : known)
            if (*type == entry.type) {
                sensor.id = entry.id;
                sensor.name = entry.name;
                context = entry.context;
            }
        sensor.vars = {{"sensorPath", dir}, {"sensor", "temp"}, {"kind", "temperature"}};
        if (!context.empty())
            sensor.vars["physicalContext"] = context;
        // Trip points: the first passive/hot trip is the caution threshold,
        // the critical trip the critical threshold.
        std::set<unsigned> trips;  // trip_point_<N>_type / trip_point_<N>_temp
        for (const auto& entry : listDirectory(fs, dir, "trip_point_")) {
            const std::string rest = entry.substr(11);
            if (const auto number = parseU64(rest.substr(0, rest.find('_'))))
                trips.insert(static_cast<unsigned>(*number));
        }
        for (unsigned trip : trips) {
            const std::string base = dir + "/trip_point_" + std::to_string(trip);
            const auto tripType = readTrimmed(fs, base + "_type");
            const auto tripTemp = readTrimmed(fs, base + "_temp");
            const auto tripValue = tripTemp ? parseI64(*tripTemp) : std::nullopt;
            // A trip temperature of 0 (or below) means "not configured", e.g.
            // the passive trip of x86_pkg_temp zones.
            if (!tripType || !tripValue || *tripValue <= 0)
                continue;
            if ((*tripType == "passive" || *tripType == "hot") && !sensor.vars.count("cautionFile"))
                sensor.vars["cautionFile"] = base + "_temp";
            else if (*tripType == "critical" && !sensor.vars.count("criticalFile"))
                sensor.vars["criticalFile"] = base + "_temp";
        }
        sensors.push_back(std::move(sensor));
        suffixes.push_back(zone);
    }

    // hwmon temperature channels, except thermal-zone duplicates.
    for (const auto& [number, hwmon] : numbered(fs, "/sys/class/hwmon", "hwmon")) {
        (void)number;
        const std::string dir = "/sys/class/hwmon/" + hwmon;
        const auto name = readTrimmed(fs, dir + "/name");
        if (!name || zoneHwmonNames.count(*name))
            continue;
        std::string context;
        if (*name == "coretemp" || *name == "k10temp" || *name == "zenpower")
            context = "CPU";
        else if (*name == "nvme" || *name == "drivetemp")
            context = "StorageDevice";

        std::vector<unsigned> channels;
        for (const auto& entry : listDirectory(fs, dir, "temp")) {
            const auto underscore = entry.find('_');
            if (underscore == std::string::npos || entry.substr(underscore) != "_input")
                continue;
            if (const auto channel = parseU64(entry.substr(4, underscore - 4)))
                channels.push_back(static_cast<unsigned>(*channel));
        }
        std::sort(channels.begin(), channels.end());
        for (unsigned channel : channels) {
            const std::string prefix = dir + "/temp" + std::to_string(channel);
            const auto label = readTrimmed(fs, prefix + "_label");
            DiscoveredInstance sensor;
            sensor.id = sanitizeId(*name + "_" + (label ? *label : "temp" + std::to_string(channel)));
            sensor.name = *name + " " + (label ? *label : "temp" + std::to_string(channel)) + " temperature";
            sensor.vars = {{"sensorPath", dir},
                           {"sensor", "temp" + std::to_string(channel) + "_input"},
                           {"kind", "temperature"}};
            if (!context.empty())
                sensor.vars["physicalContext"] = context;
            if (fs.exists(prefix + "_max"))
                sensor.vars["cautionFile"] = prefix + "_max";
            if (fs.exists(prefix + "_crit"))
                sensor.vars["criticalFile"] = prefix + "_crit";
            sensors.push_back(std::move(sensor));
            suffixes.push_back(hwmon);
        }
    }
    resolveDuplicateIds(sensors, suffixes);
    return sensors;
}

// ---- network ------------------------------------------------------------------

namespace {

struct PhysicalInterface {
    std::string name;
    std::string devicePath;  // canonical path of the backing device
    bool wireless = false;
};

// Interfaces backed by a device (excludes lo, bridges, veth, tunnels, ...).
std::vector<PhysicalInterface> physicalInterfaces(const FileSystem& fs)
{
    std::vector<PhysicalInterface> out;
    auto names = listDirectory(fs, "/sys/class/net");
    std::sort(names.begin(), names.end());
    for (const auto& name : names) {
        const std::string dir = "/sys/class/net/" + name;
        const auto device = fs.canonical(dir + "/device");
        if (!device || !isValidResourceId(name))
            continue;
        out.push_back({name, *device, fs.exists(dir + "/wireless") || fs.exists(dir + "/phy80211")});
    }
    return out;
}

DiscoveredInstance interfaceInstance(const PhysicalInterface& iface)
{
    DiscoveredInstance instance;
    instance.id = iface.name;
    instance.name = iface.name;
    instance.vars = {{"interface", iface.name}, {"wireless", iface.wireless ? "true" : "false"}};
    return instance;
}

}  // namespace

std::vector<DiscoveredInstance> discoverNetworkInterfaces(const Platform& platform)
{
    std::vector<DiscoveredInstance> out;
    for (const auto& iface : physicalInterfaces(platform.fs))
        out.push_back(interfaceInstance(iface));
    return out;
}

std::vector<DiscoveredInstance> discoverNetworkAdapters(const Platform& platform)
{
    // One adapter per backing device; a multi-port NIC exposes one device per
    // PCI function, so ports of one function are grouped together.
    std::map<std::string, std::vector<std::string>> adapters;
    for (const auto& iface : physicalInterfaces(platform.fs))
        adapters[iface.devicePath].push_back(iface.name);
    std::vector<DiscoveredInstance> out;
    for (const auto& [path, ports] : adapters) {
        DiscoveredInstance adapter;
        // The device's bus address (e.g. PCI "0000:00:1f.6"), stable per slot.
        adapter.id = sanitizeId(basename(path));
        std::string list;
        for (const auto& port : ports)
            list += (list.empty() ? "" : ", ") + port;
        adapter.name = "Network Adapter (" + list + ")";
        adapter.vars = {{"adapterPath", path}};
        out.push_back(std::move(adapter));
    }
    std::vector<std::string> suffixes;
    for (const auto& adapter : out)
        suffixes.push_back(adapter.name);
    resolveDuplicateIds(out, suffixes);
    return out;
}

std::vector<DiscoveredInstance> discoverNetworkPorts(const Platform& platform, const std::string& adapterPath)
{
    std::vector<DiscoveredInstance> out;
    for (const auto& iface : physicalInterfaces(platform.fs))
        if (iface.devicePath == adapterPath)
            out.push_back(interfaceInstance(iface));
    return out;
}

// ---- drives -------------------------------------------------------------------

std::vector<DiscoveredInstance> discoverDrives(const Platform& platform)
{
    const FileSystem& fs = platform.fs;
    std::vector<DiscoveredInstance> out;
    auto names = listDirectory(fs, "/sys/block");
    std::sort(names.begin(), names.end());
    for (const auto& name : names) {
        // Virtual block devices have no backing device; skip them explicitly too.
        static const char* const virtualPrefixes[] = {"loop", "zram", "ram", "dm-", "md", "nbd", "sr"};
        if (std::any_of(std::begin(virtualPrefixes), std::end(virtualPrefixes),
                        [&](const char* prefix) { return startsWith(name, prefix); }))
            continue;
        const std::string dir = "/sys/block/" + name;
        const auto device = fs.canonical(dir + "/device");
        if (!device || !isValidResourceId(name))
            continue;

        DiscoveredInstance drive;
        drive.id = name;
        drive.name = name;
        drive.vars = {{"device", name}, {"devicePath", dir}};
        if (startsWith(name, "nvme")) {
            drive.vars["protocol"] = "NVMe";
            // nvme0n1 -> controller nvme0
            const auto n = name.find('n', 4);
            if (n != std::string::npos)
                drive.vars["nvmeController"] = name.substr(0, n);
        } else if (startsWith(name, "mmcblk")) {
            // MMC devices report "MMC" (eMMC) or "SD"; Redfish has no SD protocol.
            const auto type = readTrimmed(fs, dir + "/device/type");
            if (type && *type == "MMC")
                drive.vars["protocol"] = "eMMC";
        } else if (startsWith(name, "sd")) {
            if (device->find("/usb") != std::string::npos)
                drive.vars["protocol"] = "USB";
            else if (device->find("/ata") != std::string::npos)
                drive.vars["protocol"] = "SATA";
        }
        out.push_back(std::move(drive));
    }
    return out;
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
    registry.add("sensors", [](const DiscoveryRequest& request) {
        return discoverTemperatureSensors(request.platform);
    });
    registry.add("network_interfaces", [](const DiscoveryRequest& request) {
        return discoverNetworkInterfaces(request.platform);
    });
    registry.add("network_adapters", [](const DiscoveryRequest& request) {
        return discoverNetworkAdapters(request.platform);
    });
    registry.add("network_ports", [](const DiscoveryRequest& request) {
        const auto it = request.parentVars.find("adapterPath");
        return discoverNetworkPorts(request.platform, it == request.parentVars.end() ? "" : it->second);
    });
    registry.add("drives", [](const DiscoveryRequest& request) {
        return discoverDrives(request.platform);
    });
    // Memory modules need SMBIOS type 17 records, which no supported
    // platform has been verified to provide; nothing is discovered.
    registry.add("memory_modules", [](const DiscoveryRequest&) { return std::vector<DiscoveredInstance>{}; });
    return registry;
}

}  // namespace

const DiscoveryRegistry& DiscoveryRegistry::builtin()
{
    static const DiscoveryRegistry registry = makeBuiltin();
    return registry;
}

}  // namespace hwtel
