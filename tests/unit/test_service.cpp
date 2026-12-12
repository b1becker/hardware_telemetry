// Tests for discovery, the resource tree and Redfish response building,
// run against the shipped configuration and fixture filesystems (no sockets).

#include "TestFramework.h"
#include "TestUtil.h"

#include "app/Configuration.h"
#include "discovery/Discovery.h"
#include "platform/CommandRunner.h"
#include "redfish/ResourceService.h"
#include "telemetry/Health.h"

#include <fstream>

using namespace hwtel;
using testutil::TempTree;

namespace {

const std::string kSource = HWTEL_SOURCE_DIR;

const Configuration& shippedConfig()
{
    static const Configuration config = [] {
        RegistryDiagnostics diag;
        auto loaded = loadConfiguration(kSource + "/config", DiscoveryRegistry::builtin().names(), diag);
        for (const auto& error : diag.errors)
            std::cerr << "config error: " << error << "\n";
        if (!loaded)
            throw std::runtime_error("shipped configuration does not load");
        return *loaded;
    }();
    return config;
}

struct FixturePlatform {
    explicit FixturePlatform(const std::string& root)
        : fs(root), commands(fs, defaultCommandAllowlist()),
          platform{fs, commands,
                   [this]() -> std::optional<std::string> {
                       const auto r = readText(fs, "/.fixture/uname_machine");
                       return r.ok() ? std::optional<std::string>(std::get<std::string>(r.value)) : std::nullopt;
                   },
                   [] { return std::chrono::system_clock::now(); }}
    {
    }
    RootedFileSystem fs;
    FixtureCommandRunner commands;
    Platform platform;
};

std::string str(const Json& doc, const std::string& key)
{
    const Json* value = doc.find(key);
    if (!value)
        return "<absent>";
    if (const std::string* s = value->asString())
        return *s;
    return value->dump();
}

std::string at(const Json& doc, const std::string& dotted)
{
    const Json* current = &doc;
    std::size_t start = 0;
    while (true) {
        auto dot = dotted.find('.', start);
        if (dotted.compare(start, 9, "@odata.id") == 0)
            dot = std::string::npos;  // the key itself contains a dot
        const std::string key = dotted.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        if (dot == std::string::npos)
            return str(*current, key);
        current = current->find(key);
        if (!current)
            return "<absent>";
        start = dot + 1;
    }
}

}  // namespace

TEST(normalize_path)
{
    CHECK_EQ(normalizePath("/redfish/v1/"), std::string("/redfish/v1"));
    CHECK_EQ(normalizePath("/redfish//v1///Systems/"), std::string("/redfish/v1/Systems"));
    CHECK_EQ(normalizePath("/"), std::string("/"));
}

TEST(resource_ids)
{
    CHECK(isValidResourceId("CPU0"));
    CHECK(isValidResourceId("eth0"));
    CHECK(!isValidResourceId(""));
    CHECK(!isValidResourceId(".."));
    CHECK(!isValidResourceId("a/b"));
    CHECK(!isValidResourceId("a b"));
}

TEST(pi_processors_are_physical_packages)
{
    FixturePlatform pi(kSource + "/tests/fixtures/raspberry_pi");
    const auto processors = discoverProcessors(pi.platform);
    CHECK_EQ(processors.size(), std::size_t(1));
    CHECK_EQ(processors[0].id, std::string("CPU0"));
    CHECK_EQ(processors[0].vars.at("firstCpu"), std::string("cpu0"));
    CHECK_EQ(processors[0].aliases.size(), std::size_t(4));
}

TEST(two_socket_processors)
{
    // Package 0: cpu0, cpu1.  Package 1: cpu2 (offline), cpu3.
    TempTree tree;
    tree.write("/sys/devices/system/cpu/present", "0-3\n");
    const char* packages[] = {"0", "0", "1", "1"};
    for (int cpu = 0; cpu < 4; ++cpu) {
        const std::string dir = "/sys/devices/system/cpu/cpu" + std::to_string(cpu);
        if (cpu != 2)
            tree.write(dir + "/topology/physical_package_id", std::string(packages[cpu]) + "\n");
        if (cpu > 0)
            tree.write(dir + "/online", cpu == 2 ? "0\n" : "1\n");
    }
    FixturePlatform host(tree.root());
    const auto processors = discoverProcessors(host.platform);
    CHECK_EQ(processors.size(), std::size_t(2));
    CHECK_EQ(processors[0].id, std::string("CPU0"));
    CHECK_EQ(processors[0].vars.at("cpus"), std::string("0,1"));
    // cpu2 is offline and hides its topology: with two packages its package
    // cannot be determined, so it is not attributed to either.
    CHECK_EQ(processors[1].id, std::string("CPU1"));
    CHECK_EQ(processors[1].vars.at("cpus"), std::string("3"));
    CHECK_EQ(processors[1].vars.at("firstCpu"), std::string("cpu3"));
    CHECK_EQ(processors[1].state, std::string("Enabled"));

    ResourceService service(shippedConfig(), host.platform);
    const HttpResult moved = service.get("/redfish/v1/Systems/1/Processors/3");
    CHECK_EQ(moved.status, 301);
    CHECK_EQ(moved.headers[0].second, std::string("/redfish/v1/Systems/1/Processors/CPU1"));
    CHECK_EQ(service.get("/redfish/v1/Systems/1/Processors/2").status, 404);
}

TEST(offline_first_cpu_is_not_representative)
{
    // One package; cpu0 reports offline, so per-package files come from cpu1.
    TempTree tree;
    tree.write("/sys/devices/system/cpu/present", "0-1\n");
    tree.write("/sys/devices/system/cpu/cpu0/online", "0\n");
    tree.write("/sys/devices/system/cpu/cpu1/online", "1\n");
    tree.write("/sys/devices/system/cpu/cpu1/topology/physical_package_id", "0\n");
    FixturePlatform host(tree.root());
    const auto processors = discoverProcessors(host.platform);
    CHECK_EQ(processors.size(), std::size_t(1));
    CHECK_EQ(processors[0].vars.at("cpus"), std::string("0,1"));
    CHECK_EQ(processors[0].vars.at("firstCpu"), std::string("cpu1"));
}

TEST(all_offline_package_is_disabled)
{
    TempTree tree;
    tree.write("/sys/devices/system/cpu/present", "0-1\n");
    tree.write("/sys/devices/system/cpu/cpu0/topology/physical_package_id", "0\n");
    tree.write("/sys/devices/system/cpu/cpu1/topology/physical_package_id", "1\n");
    tree.write("/sys/devices/system/cpu/cpu1/online", "0\n");
    FixturePlatform host(tree.root());
    const auto processors = discoverProcessors(host.platform);
    CHECK_EQ(processors.size(), std::size_t(2));
    CHECK_EQ(processors[0].state, std::string("Enabled"));
    CHECK_EQ(processors[1].state, std::string("Disabled"));
}

TEST(service_root)
{
    FixturePlatform pi(kSource + "/tests/fixtures/raspberry_pi");
    ResourceService service(shippedConfig(), pi.platform);
    const HttpResult root = service.get("/redfish/v1/");
    CHECK_EQ(root.status, 200);
    CHECK_EQ(str(root.body, "@odata.id"), std::string("/redfish/v1"));
    CHECK_EQ(str(root.body, "@odata.type"), std::string("#ServiceRoot.v1_22_0.ServiceRoot"));
    CHECK_EQ(str(root.body, "RedfishVersion"), std::string("1.6.0"));
    CHECK_EQ(at(root.body, "Systems.@odata.id"), std::string("/redfish/v1/Systems"));
    CHECK_EQ(at(root.body, "Chassis.@odata.id"), std::string("/redfish/v1/Chassis"));
    CHECK(root.body.contains("UUID"));
    CHECK(root.body.contains("Links"));
    // Not implemented, so never linked.
    CHECK(!root.body.contains("SessionService"));
    CHECK(!root.body.contains("AccountService"));

    const HttpResult version = service.get("/redfish");
    CHECK_EQ(str(version.body, "v1"), std::string("/redfish/v1/"));
}

TEST(pi_system_and_collections)
{
    FixturePlatform pi(kSource + "/tests/fixtures/raspberry_pi");
    ResourceService service(shippedConfig(), pi.platform);

    const HttpResult systems = service.get("/redfish/v1/Systems");
    CHECK_EQ(systems.status, 200);
    CHECK_EQ(str(systems.body, "Members@odata.count"), std::string("1"));
    CHECK_EQ(systems.body.find("Members")->dump(), std::string("[{\"@odata.id\":\"/redfish/v1/Systems/1\"}]"));

    const HttpResult system = service.get("/redfish/v1/Systems/1");
    CHECK_EQ(system.status, 200);
    CHECK_EQ(str(system.body, "Id"), std::string("1"));
    CHECK_EQ(str(system.body, "UUID"), std::string("3f2b8c1e-5d4a-4e6b-9c7d-1a2b3c4d5e6f"));
    CHECK_EQ(str(system.body, "HostName"), std::string("lemon01"));
    CHECK_EQ(str(system.body, "LastResetTime"), std::string("2026-10-29T04:14:49Z"));
    CHECK_EQ(at(system.body, "Processors.@odata.id"), std::string("/redfish/v1/Systems/1/Processors"));
    CHECK_EQ(at(system.body, "Status.State"), std::string("Enabled"));
    // No health rule has evidence for a ComputerSystem here: Health is omitted.
    CHECK_EQ(at(system.body, "Status.Health"), std::string("<absent>"));
    CHECK_EQ(system.body.find("Links")->dump(),
             std::string("{\"Chassis\":[{\"@odata.id\":\"/redfish/v1/Chassis/1\"}]}"));
    // Unimplemented resource types are not linked.
    CHECK(!system.body.contains("Memory"));
    CHECK(!system.body.contains("Storage"));
    CHECK_EQ(at(system.body, "EthernetInterfaces.@odata.id"),
             std::string("/redfish/v1/Systems/1/EthernetInterfaces"));
    // The Pi has no DMI, so BiosVersion is unsupported and omitted.
    CHECK(!system.body.contains("BiosVersion"));

    const HttpResult chassis = service.get("/redfish/v1/Chassis/1");
    CHECK_EQ(str(chassis.body, "ChassisType"), std::string("Card"));
    CHECK_EQ(chassis.body.find("Links")->dump(),
             std::string("{\"ComputerSystems\":[{\"@odata.id\":\"/redfish/v1/Systems/1\"}]}"));
}

TEST(pi_processor_and_metrics)
{
    FixturePlatform pi(kSource + "/tests/fixtures/raspberry_pi");
    ResourceService service(shippedConfig(), pi.platform);

    const HttpResult processors = service.get("/redfish/v1/Systems/1/Processors");
    CHECK_EQ(processors.body.find("Members")->dump(),
             std::string("[{\"@odata.id\":\"/redfish/v1/Systems/1/Processors/CPU0\"}]"));

    const HttpResult cpu = service.get("/redfish/v1/Systems/1/Processors/CPU0");
    CHECK_EQ(cpu.status, 200);
    CHECK_EQ(str(cpu.body, "@odata.type"), std::string("#Processor.v1_24_0.Processor"));
    CHECK_EQ(str(cpu.body, "TotalCores"), std::string("4"));
    CHECK_EQ(str(cpu.body, "TotalThreads"), std::string("4"));
    CHECK_EQ(str(cpu.body, "Throttled"), std::string("false"));
    CHECK_EQ(at(cpu.body, "Metrics.@odata.id"),
             std::string("/redfish/v1/Systems/1/Processors/CPU0/ProcessorMetrics"));

    const HttpResult metrics = service.get("/redfish/v1/Systems/1/Processors/CPU0/ProcessorMetrics");
    CHECK_EQ(metrics.status, 200);
    CHECK_EQ(str(metrics.body, "Id"), std::string("ProcessorMetrics"));
    CHECK_EQ(str(metrics.body, "@odata.type"), std::string("#ProcessorMetrics.v1_7_1.ProcessorMetrics"));
}

TEST(legacy_processor_ids_redirect)
{
    FixturePlatform pi(kSource + "/tests/fixtures/raspberry_pi");
    ResourceService service(shippedConfig(), pi.platform);
    for (const std::string old : {"0", "1", "2", "3"}) {
        const HttpResult result = service.get("/redfish/v1/Systems/1/Processors/" + old);
        CHECK_EQ(result.status, 301);
        CHECK_EQ(result.headers.size(), std::size_t(1));
        CHECK_EQ(result.headers[0].second, std::string("/redfish/v1/Systems/1/Processors/CPU0"));
    }
    CHECK_EQ(service.get("/redfish/v1/Systems/1/Processors/4").status, 404);
}

TEST(errors_use_redfish_format)
{
    FixturePlatform pi(kSource + "/tests/fixtures/raspberry_pi");
    ResourceService service(shippedConfig(), pi.platform);
    const HttpResult missing = service.get("/redfish/v1/Systems/999");
    CHECK_EQ(missing.status, 404);
    CHECK_EQ(at(missing.body, "error.code"), std::string("Base.1.0.ResourceMissingAtURI"));
    const Json* info = missing.body.find("error")->find("@Message.ExtendedInfo");
    CHECK(info && info->isArray() && info->size() == 1);
    // Unimplemented collections are not served.
    CHECK_EQ(service.get("/redfish/v1/Systems/1/Memory").status, 404);
    CHECK_EQ(service.get("/redfish/v1/Chassis/1/Sensors/NoSuchSensor").status, 404);
}

TEST(nuc_multi_thread_package)
{
    FixturePlatform nuc(kSource + "/tests/fixtures/intel_nuc");
    ResourceService service(shippedConfig(), nuc.platform);
    const HttpResult cpu = service.get("/redfish/v1/Systems/1/Processors/CPU0");
    CHECK_EQ(cpu.status, 200);
    CHECK_EQ(str(cpu.body, "Manufacturer"), std::string("Intel(R) Corporation"));
    CHECK_EQ(str(cpu.body, "TotalCores"), std::string("4"));
    CHECK_EQ(str(cpu.body, "TotalThreads"), std::string("8"));
    const HttpResult chassis = service.get("/redfish/v1/Chassis/1");
    CHECK_EQ(str(chassis.body, "ChassisType"), std::string("StandAlone"));
    // Placeholder serial ("To Be Filled By O.E.M." style) is omitted, not shown.
    CHECK(!chassis.body.contains("SerialNumber"));
    const HttpResult system = service.get("/redfish/v1/Systems/1");
    CHECK_EQ(str(system.body, "Manufacturer"), std::string("Intel(R) Client Systems"));
}

TEST(empty_host_serves_empty_collections)
{
    // A host where nothing can be read: no fabricated values or members.
    TempTree tree;
    FixturePlatform host(tree.root());
    ResourceService service(shippedConfig(), host.platform);
    const HttpResult system = service.get("/redfish/v1/Systems/1");
    CHECK_EQ(system.status, 200);
    CHECK(!system.body.contains("Manufacturer"));
    CHECK(!system.body.contains("UUID"));
    const HttpResult processors = service.get("/redfish/v1/Systems/1/Processors");
    CHECK_EQ(processors.status, 200);
    CHECK_EQ(processors.body.find("Members")->dump(), std::string("[]"));
    CHECK_EQ(str(processors.body, "Members@odata.count"), std::string("0"));
}

TEST(failed_nullable_property_is_null)
{
    // HostName is supported (file exists) but unreadable data -> null, not "".
    TempTree tree;
    tree.write("/proc/sys/kernel/hostname", "\n");
    FixturePlatform host(tree.root());
    ResourceService service(shippedConfig(), host.platform);
    const HttpResult system = service.get("/redfish/v1/Systems/1");
    CHECK(system.body.contains("HostName"));
    CHECK(system.body.find("HostName")->isNull());
}

TEST(pi_sensors_skip_thermal_hwmon_duplicate)
{
    FixturePlatform pi(kSource + "/tests/fixtures/raspberry_pi");
    const auto sensors = discoverTemperatureSensors(pi.platform);
    // thermal_zone0 "cpu-thermal" and hwmon0 "cpu_thermal" are one sensor;
    // hwmon1 "rpi_volt" has no temperature channel.
    CHECK_EQ(sensors.size(), std::size_t(1));
    CHECK_EQ(sensors[0].id, std::string("SoC_Temp"));
    CHECK_EQ(sensors[0].vars.at("physicalContext"), std::string("CPU"));

    ResourceService service(shippedConfig(), pi.platform);
    const HttpResult sensor = service.get("/redfish/v1/Chassis/1/Sensors/SoC_Temp");
    CHECK_EQ(sensor.status, 200);
    CHECK_EQ(str(sensor.body, "Reading"), std::string("46.16"));
    CHECK_EQ(str(sensor.body, "ReadingUnits"), std::string("Cel"));
    // No thresholds on this device, so no Health (not an assumed "OK").
    CHECK_EQ(at(sensor.body, "Status.Health"), std::string("<absent>"));
    CHECK(!sensor.body.contains("Thresholds"));
}

TEST(port_metrics_are_per_port)
{
    // Regression: every PortMetrics resource has Id "Metrics"; values must
    // not be shared between ports through the telemetry cache.
    FixturePlatform pi(kSource + "/tests/fixtures/raspberry_pi");
    ResourceService service(shippedConfig(), pi.platform);
    const HttpResult wlan = service.get("/redfish/v1/Chassis/1/NetworkAdapters/mmc1_0001_1/Ports/wlan0/Metrics");
    const HttpResult eth = service.get("/redfish/v1/Chassis/1/NetworkAdapters/1-1.1_1.0/Ports/eth0/Metrics");
    CHECK_EQ(str(wlan.body, "RXBytes"), std::string("5178953"));
    CHECK_EQ(str(eth.body, "RXBytes"), std::string("452540"));
    CHECK_EQ(at(eth.body, "Networking.TXDiscards"), std::string("10"));
}

TEST(pi_network_interfaces)
{
    FixturePlatform pi(kSource + "/tests/fixtures/raspberry_pi");
    ResourceService service(shippedConfig(), pi.platform);
    const HttpResult list = service.get("/redfish/v1/Systems/1/EthernetInterfaces");
    // lo has no backing device and is not listed.
    CHECK_EQ(list.body.find("Members")->dump(),
             std::string("[{\"@odata.id\":\"/redfish/v1/Systems/1/EthernetInterfaces/eth0\"},"
                         "{\"@odata.id\":\"/redfish/v1/Systems/1/EthernetInterfaces/wlan0\"}]"));
    const HttpResult eth = service.get("/redfish/v1/Systems/1/EthernetInterfaces/eth0");
    CHECK_EQ(str(eth.body, "LinkStatus"), std::string("NoLink"));
    // Link down: speed reads -1 and duplex "unknown" -> null, not 0 / false.
    CHECK(eth.body.find("SpeedMbps") && eth.body.find("SpeedMbps")->isNull());
    CHECK(eth.body.find("FullDuplex") && eth.body.find("FullDuplex")->isNull());
    CHECK_EQ(str(eth.body, "PermanentMACAddress"), std::string("b8:27:eb:00:00:01"));
    const HttpResult wlan = service.get("/redfish/v1/Systems/1/EthernetInterfaces/wlan0");
    CHECK_EQ(str(wlan.body, "LinkStatus"), std::string("LinkUp"));
    CHECK(!wlan.body.contains("SpeedMbps"));  // no wired speed for Wi-Fi
}

TEST(drives_exclude_virtual_devices)
{
    FixturePlatform pi(kSource + "/tests/fixtures/raspberry_pi");
    const auto drives = discoverDrives(pi.platform);
    CHECK_EQ(drives.size(), std::size_t(1));  // zram0 and loop0 excluded
    CHECK_EQ(drives[0].id, std::string("mmcblk0"));
    CHECK(!drives[0].vars.count("protocol"));  // SD card: no Redfish protocol value

    ResourceService service(shippedConfig(), pi.platform);
    const HttpResult drive = service.get("/redfish/v1/Chassis/1/Drives/mmcblk0");
    CHECK_EQ(str(drive.body, "CapacityBytes"), std::string("63864569856"));
    CHECK_EQ(str(drive.body, "MediaType"), std::string("SSD"));
    CHECK(!drive.body.contains("Model"));
    CHECK(!drive.body.contains("Protocol"));
    const HttpResult metrics = service.get("/redfish/v1/Chassis/1/Drives/mmcblk0/Metrics");
    CHECK_EQ(str(metrics.body, "ReadIOKiBytes"), std::string("442173"));
    CHECK_EQ(str(metrics.body, "WriteIOKiBytes"), std::string("7020"));
}

TEST(nuc_sensors_and_drive)
{
    FixturePlatform nuc(kSource + "/tests/fixtures/intel_nuc");
    const auto sensors = discoverTemperatureSensors(nuc.platform);
    std::vector<std::string> ids;
    for (const auto& sensor : sensors)
        ids.push_back(sensor.id);
    // acpitz hwmon duplicates the acpitz zone and is skipped.
    const std::vector<std::string> expected = {"ACPI_Zone_Temp", "CPU_Package_Temp", "coretemp_Package_id_0",
                                               "coretemp_Core_0", "coretemp_Core_1", "coretemp_Core_2",
                                               "coretemp_Core_3", "nvme_Composite"};
    CHECK(ids == expected);
    // x86_pkg_temp's passive trip at 0 means "not configured": no threshold.
    CHECK(!sensors[1].vars.count("cautionFile"));
    CHECK_EQ(sensors[0].vars.at("criticalFile"), std::string("/sys/class/thermal/thermal_zone0/trip_point_0_temp"));

    ResourceService service(shippedConfig(), nuc.platform);
    const HttpResult composite = service.get("/redfish/v1/Chassis/1/Sensors/nvme_Composite");
    CHECK_EQ(at(composite.body, "Status.Health"), std::string("OK"));
    CHECK_EQ(str(composite.body, "PhysicalContext"), std::string("StorageDevice"));
    const HttpResult chassis = service.get("/redfish/v1/Chassis/1");
    CHECK_EQ(at(chassis.body, "Status.HealthRollup"), std::string("OK"));
    const HttpResult drive = service.get("/redfish/v1/Chassis/1/Drives/nvme0n1");
    CHECK_EQ(str(drive.body, "Protocol"), std::string("NVMe"));
    CHECK_EQ(str(drive.body, "Revision"), std::string("SYN00001"));
    CHECK(!drive.body.contains("Manufacturer"));  // NVMe sysfs has no vendor name
}

TEST(sensor_threshold_health_from_files)
{
    TempTree tree;
    tree.write("/sys/class/hwmon/hwmon0/name", "coretemp\n");
    tree.write("/sys/class/hwmon/hwmon0/temp1_input", "91000\n");
    tree.write("/sys/class/hwmon/hwmon0/temp1_max", "85000\n");
    tree.write("/sys/class/hwmon/hwmon0/temp1_crit", "100000\n");
    FixturePlatform host(tree.root());
    ResourceService service(shippedConfig(), host.platform);
    const HttpResult sensor = service.get("/redfish/v1/Chassis/1/Sensors/coretemp_temp1");
    CHECK_EQ(sensor.status, 200);
    CHECK_EQ(at(sensor.body, "Status.Health"), std::string("Warning"));
    CHECK_EQ(at(service.get("/redfish/v1/Chassis/1").body, "Status.HealthRollup"), std::string("Warning"));
}

TEST(duplicate_sensor_ids_are_disambiguated)
{
    // Two coretemp devices (two sockets) both label a channel "Core 0".
    TempTree tree;
    for (const char* hwmon : {"hwmon0", "hwmon1"}) {
        const std::string dir = std::string("/sys/class/hwmon/") + hwmon;
        tree.write(dir + "/name", "coretemp\n");
        tree.write(dir + "/temp2_label", "Core 0\n");
        tree.write(dir + "/temp2_input", "40000\n");
    }
    FixturePlatform host(tree.root());
    const auto sensors = discoverTemperatureSensors(host.platform);
    CHECK_EQ(sensors.size(), std::size_t(2));
    CHECK_EQ(sensors[0].id, std::string("coretemp_Core_0_hwmon0"));
    CHECK_EQ(sensors[1].id, std::string("coretemp_Core_0_hwmon1"));
}

TEST(health_rules)
{
    PropertyMap sensor;
    sensor["Reading"] = CollectionResult::available(Value(75.0), "t");
    sensor["Thresholds.UpperCaution.Reading"] = CollectionResult::available(Value(70.0), "t");
    sensor["Thresholds.UpperCritical.Reading"] = CollectionResult::available(Value(90.0), "t");
    CHECK(evaluateHealth("Sensor", HealthInputs{sensor, {}}) == Health::Warning);
    sensor["Reading"] = CollectionResult::available(Value(95.0), "t");
    CHECK(evaluateHealth("Sensor", HealthInputs{sensor, {}}) == Health::Critical);
    sensor["Reading"] = CollectionResult::available(Value(40.0), "t");
    CHECK(evaluateHealth("Sensor", HealthInputs{sensor, {}}) == Health::OK);

    PropertyMap noThresholds;
    noThresholds["Reading"] = CollectionResult::available(Value(40.0), "t");
    CHECK(!evaluateHealth("Sensor", HealthInputs{noThresholds, {}}).has_value());
    CHECK(!evaluateHealth("Processor", HealthInputs{noThresholds, {}}).has_value());

    CHECK(worst({std::nullopt, Health::OK, Health::Warning}) == Health::Warning);
    CHECK(!worst({std::nullopt, std::nullopt}).has_value());
}

TEST_MAIN()
