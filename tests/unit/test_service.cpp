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
    CHECK(!system.body.contains("EthernetInterfaces"));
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
    CHECK_EQ(service.get("/redfish/v1/Chassis/1/Sensors").status, 404);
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
