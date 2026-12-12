// Tests for registry loading/validation and the generic collection engine,
// run against the shipped config/*.json and the fixture filesystems.

#include "TestFramework.h"
#include "TestUtil.h"

#include "app/Configuration.h"
#include "platform/CommandRunner.h"
#include "telemetry/TelemetryEngine.h"

#include <cmath>
#include <fstream>
#include <sstream>

using namespace hwtel;

namespace {

const std::string kSource = HWTEL_SOURCE_DIR;
const std::set<std::string> kDiscovery = {"singleton", "per_parent", "processors", "memory_modules", "drives",
                                          "network_interfaces", "network_adapters", "network_ports", "sensors"};

const Configuration& shippedConfig()
{
    static const Configuration config = [] {
        RegistryDiagnostics diag;
        auto loaded = loadConfiguration(kSource + "/config", kDiscovery, diag);
        for (const auto& error : diag.errors)
            std::cerr << "config error: " << error << "\n";
        if (!loaded)
            throw std::runtime_error("shipped configuration does not load");
        return *loaded;
    }();
    return config;
}

// A platform bound to one fixture root.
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

std::map<std::string, CollectionResult> collectAll(const TelemetryEngine& engine, const ResourceContext& context)
{
    std::map<std::string, CollectionResult> out;
    for (auto& entry : engine.collect(context))
        out[entry.def->path] = entry.result;
    return out;
}

template <typename T>
T get(const std::map<std::string, CollectionResult>& results, const std::string& path)
{
    const auto it = results.find(path);
    if (it == results.end() || !it->second.ok()) {
        ::testing::fail(__FILE__, __LINE__, path + " not available: " +
                        (it == results.end() ? std::string("missing") : it->second.diagnostic));
        return T{};
    }
    return std::get<T>(it->second.value);
}

RegistryVocabulary testVocabulary()
{
    RegistryVocabulary vocabulary;
    for (const auto& name : TransformRegistry::builtin().names())
        vocabulary.transforms.insert(name);
    vocabulary.functions = FunctionRegistry::builtin().names();
    vocabulary.commands = {"vcgencmd"};
    vocabulary.resourceContexts = {{"ComputerSystem", {}}, {"EthernetInterface", {"interface"}}};
    return vocabulary;
}

// Wrap one property definition in a minimal registry document.
std::string registryWith(const std::string& resource, const std::string& properties)
{
    return R"({"formatVersion": 1, "refreshIntervals": {"inventory": 0, "network": 2},
               "resources": {")" + resource + R"(": {)" + properties + "}}}";
}

RegistryDiagnostics validate(const std::string& json)
{
    RegistryDiagnostics diag;
    TelemetryRegistry::loadString(json, testVocabulary(), diag);
    return diag;
}

bool mentions(const RegistryDiagnostics& diag, const std::string& text)
{
    for (const auto& error : diag.errors)
        if (error.find(text) != std::string::npos)
            return true;
    return false;
}

const char* kValidProperty = R"("Model": {"checklist": "4.1", "requirement": "Required", "type": "string",
    "nullable": true, "refresh": "inventory", "status": "implemented",
    "sources": [{"reader": "file", "path": "/x"}]})";

}  // namespace

// ---- configuration --------------------------------------------------------

TEST(shipped_configuration_is_valid)
{
    const Configuration& config = shippedConfig();
    CHECK(config.resources.find("ComputerSystem") != nullptr);
    CHECK(config.telemetry.find("ComputerSystem", "LastResetTime") != nullptr);
    CHECK_EQ(config.resources.find("Processor")->odataType(), std::string("#Processor.v1_24_0.Processor"));
    CHECK_EQ(config.resources.find("ComputerSystem")->collectionOdataType(),
             std::string("#ComputerSystemCollection.ComputerSystemCollection"));
}

TEST(registry_covers_every_checklist_section)
{
    std::set<std::string> sections;
    for (const auto& type : shippedConfig().telemetry.resourceTypes())
        for (const auto& property : shippedConfig().telemetry.properties(type))
            sections.insert(property.checklist);
    for (const char* section : {"3", "4.1", "4.2", "5.1", "5.2", "6.1", "6.2", "7.1", "7.2", "7.3", "8.1", "8.2", "9.1"})
        CHECK(sections.count(section) == 1);
}

TEST(config_directory_search_prefers_explicit_choice)
{
    const auto path = configSearchPath("/nonexistent");
    CHECK_EQ(path.size(), std::size_t(1));
    CHECK(!findConfigDirectory("/nonexistent").has_value());
    CHECK(findConfigDirectory(kSource + "/config").has_value());
}

// ---- validation diagnostics -------------------------------------------------

TEST(valid_minimal_registry_loads)
{
    const auto diag = validate(registryWith("ComputerSystem", kValidProperty));
    CHECK(diag.ok());
}

TEST(validation_rejects_malformed_definitions)
{
    CHECK(mentions(validate("{not json"), "not valid JSON"));
    CHECK(mentions(validate(registryWith("ComputerSystem", R"("Model": {"checklist": "4.1", "requirement": "Required",
        "type": "string", "nullable": true, "refresh": "inventory", "status": "implemented",
        "sources": [{"reader": "telepathy", "path": "/x"}]})")), "unknown reader"));
    CHECK(mentions(validate(registryWith("ComputerSystem", R"("Model": {"checklist": "4.1", "requirement": "Required",
        "type": "string", "nullable": true, "refresh": "inventory", "status": "implemented",
        "sources": [{"reader": "file", "path": "/x", "transform": "kelvin_to_furlongs"}]})")), "unknown transform"));
    CHECK(mentions(validate(registryWith("ComputerSystem", R"("Model": {"checklist": "4.1", "requirement": "Required",
        "type": "complex", "nullable": true, "refresh": "inventory", "status": "implemented",
        "sources": [{"reader": "file", "path": "/x"}]})")), "unsupported data type"));
    CHECK(mentions(validate(registryWith("ComputerSystem", std::string(kValidProperty) + "," + kValidProperty)),
                   "duplicate"));
    CHECK(mentions(validate(registryWith("ComputerSystem", R"("Model": {"checklist": "4.1", "requirement": "Required",
        "type": "string", "nullable": true, "refresh": "inventory", "status": "implemented",
        "sources": [{"reader": "file", "path": "/sys/class/net/{interface}/address"}]})")), "placeholder {interface}"));
    CHECK(mentions(validate(registryWith("ComputerSystem", R"("Model": {"checklist": "4.1", "requirement": "Required",
        "type": "string", "nullable": true, "refresh": "inventory", "status": "implemented",
        "sources": [{"reader": "command", "command": "sh", "args": ["-c", "reboot"]}]})")), "not on the allowlist"));
    CHECK(mentions(validate(registryWith("ComputerSystem", R"("Model": {"checklist": "4.1", "requirement": "Required",
        "type": "string", "refresh": "inventory", "status": "implemented",
        "sources": [{"reader": "file", "path": "/x"}]})")), "nullable"));
    CHECK(mentions(validate(registryWith("ComputerSystem", R"("Model": {"checklist": "4.1", "requirement": "Required",
        "type": "string", "nullable": true, "refresh": "hourly", "status": "implemented",
        "sources": [{"reader": "file", "path": "/x"}]})")), "unknown refresh class"));
    CHECK(mentions(validate(registryWith("NoSuchResource", kValidProperty)), "not a resource type"));
    CHECK(mentions(validate(registryWith("ComputerSystem", R"("Model": {"checklist": "4.1", "requirement": "Required",
        "type": "string", "nullable": true, "refresh": "inventory", "status": "implemented",
        "sources": [{"reader": "function", "function": "read_minds"}]})")), "unknown function"));
}

TEST(placeholders_are_found_in_order)
{
    const auto names = placeholdersIn("/sys/block/{device}/queue/{attr}");
    CHECK_EQ(names.size(), std::size_t(2));
    CHECK_EQ(names[1], std::string("attr"));
    ResourceContext context{"Drive", "sda", {{"device", "sda"}, {"attr", "rotational"}}};
    CHECK_EQ(*TelemetryEngine::expand("/sys/block/{device}/queue/{attr}", context),
             std::string("/sys/block/sda/queue/rotational"));
    CHECK(!TelemetryEngine::expand("/sys/block/{missing}", context));
    ResourceContext hostile{"Drive", "x", {{"device", "../../etc"}}};
    CHECK(!TelemetryEngine::expand("/sys/block/{device}/size", hostile));
}

// ---- engine against fixtures --------------------------------------------------

TEST(raspberry_pi_system_and_chassis)
{
    FixturePlatform pi(kSource + "/tests/fixtures/raspberry_pi");
    TelemetryEngine engine(shippedConfig().telemetry, pi.platform);

    const auto system = collectAll(engine, {"ComputerSystem", "1", {}});
    CHECK_EQ(get<std::string>(system, "Manufacturer"), std::string("Raspberry Pi"));
    CHECK_EQ(get<std::string>(system, "Model"), std::string("Raspberry Pi 3 Model B Rev 1.2"));
    CHECK_EQ(get<std::string>(system, "SerialNumber"), std::string("00000000a1b2c3d4"));
    CHECK_EQ(get<std::string>(system, "HostName"), std::string("lemon01"));
    CHECK_EQ(get<std::string>(system, "UUID"), std::string("3f2b8c1e-5d4a-4e6b-9c7d-1a2b3c4d5e6f"));
    CHECK_EQ(get<std::string>(system, "LastResetTime"), std::string("2026-10-29T04:14:49Z"));
    CHECK(std::abs(get<double>(system, "MemorySummary.TotalSystemMemoryGiB") - 926764.0 / 1048576.0) < 1e-12);
    // No DMI on the Pi: BIOS version is unsupported (omitted), not "" or "0".
    CHECK_EQ(system.at("BiosVersion").availability, Availability::Unsupported);

    const auto chassis = collectAll(engine, {"Chassis", "1", {}});
    CHECK_EQ(get<std::string>(chassis, "ChassisType"), std::string("Card"));
    CHECK_EQ(get<std::string>(chassis, "Manufacturer"), std::string("Raspberry Pi"));
    CHECK_EQ(get<std::string>(chassis, "SerialNumber"), std::string("00000000a1b2c3d4"));
}

TEST(x86_system_and_chassis_use_dmi_first)
{
    FixturePlatform nuc(kSource + "/tests/fixtures/intel_nuc");
    TelemetryEngine engine(shippedConfig().telemetry, nuc.platform);

    const auto system = collectAll(engine, {"ComputerSystem", "1", {}});
    CHECK_EQ(get<std::string>(system, "Manufacturer"), std::string("Intel(R) Client Systems"));
    CHECK_EQ(get<std::string>(system, "Model"), std::string("NUC8i5BEH"));
    CHECK_EQ(get<std::string>(system, "BiosVersion"), std::string("BECFL357.86A.0089.2021.0517.1515"));
    CHECK_EQ(get<std::string>(system, "UUID"), std::string("8a3c4d5e-6f70-4a81-92b3-c4d5e6f70819"));

    const auto chassis = collectAll(engine, {"Chassis", "1", {}});
    CHECK_EQ(get<std::string>(chassis, "ChassisType"), std::string("StandAlone"));
    CHECK_EQ(get<std::string>(chassis, "Model"), std::string("NUC8i5BEH"));
    // chassis_serial holds an OEM placeholder: not reported, and no other source.
    CHECK_EQ(chassis.at("SerialNumber").availability, Availability::Unsupported);
}

TEST(service_uuid_is_derived_stably_from_system_uuid)
{
    FixturePlatform pi(kSource + "/tests/fixtures/raspberry_pi");
    TelemetryEngine first(shippedConfig().telemetry, pi.platform);
    TelemetryEngine second(shippedConfig().telemetry, pi.platform);
    const auto a = first.collectProperty({"ServiceRoot", "RootService", {}}, "UUID");
    const auto b = second.collectProperty({"ServiceRoot", "RootService", {}}, "UUID");
    CHECK(a.ok());
    CHECK_EQ(std::get<std::string>(a.value), std::get<std::string>(b.value));
    CHECK(std::get<std::string>(a.value) != "3f2b8c1e-5d4a-4e6b-9c7d-1a2b3c4d5e6f");
    CHECK_EQ(std::get<std::string>(a.value)[14], '5');  // UUID version 5
}

TEST(processor_properties_from_topology)
{
    FixturePlatform pi(kSource + "/tests/fixtures/raspberry_pi");
    TelemetryEngine piEngine(shippedConfig().telemetry, pi.platform);
    const ResourceContext piCpu{"Processor", "CPU0", {{"package", "0"}, {"cpus", "0-3"}, {"firstCpu", "cpu0"}}};
    const auto p = collectAll(piEngine, piCpu);
    CHECK_EQ(get<std::string>(p, "Manufacturer"), std::string("ARM Limited"));
    CHECK_EQ(get<std::string>(p, "Model"), std::string("Cortex-A53"));
    CHECK_EQ(get<std::string>(p, "ProcessorArchitecture"), std::string("ARM"));
    CHECK_EQ(get<std::string>(p, "InstructionSet"), std::string("ARM-A64"));
    CHECK_EQ(get<std::uint64_t>(p, "TotalCores"), std::uint64_t(4));
    CHECK_EQ(get<std::uint64_t>(p, "TotalThreads"), std::uint64_t(4));
    CHECK_EQ(get<std::uint64_t>(p, "MaxSpeedMHz"), std::uint64_t(1200));
    CHECK_EQ(get<bool>(p, "Throttled"), false);
    CHECK(get<StringList>(p, "ThrottleCauses").empty());

    FixturePlatform nuc(kSource + "/tests/fixtures/intel_nuc");
    TelemetryEngine nucEngine(shippedConfig().telemetry, nuc.platform);
    const ResourceContext nucCpu{"Processor", "CPU0", {{"package", "0"}, {"cpus", "0-7"}, {"firstCpu", "cpu0"}}};
    const auto x = collectAll(nucEngine, nucCpu);
    CHECK_EQ(get<std::string>(x, "Manufacturer"), std::string("Intel(R) Corporation"));
    CHECK_EQ(get<std::string>(x, "Model"), std::string("Intel(R) Core(TM) i5-8259U CPU @ 2.30GHz"));
    CHECK_EQ(get<std::string>(x, "InstructionSet"), std::string("x86-64"));
    CHECK_EQ(get<std::uint64_t>(x, "TotalCores"), std::uint64_t(4));
    CHECK_EQ(get<std::uint64_t>(x, "TotalThreads"), std::uint64_t(8));
    CHECK_EQ(get<std::uint64_t>(x, "MaxSpeedMHz"), std::uint64_t(3800));
    // vcgencmd does not exist on x86: throttle flags are unsupported (omitted).
    CHECK_EQ(x.at("Throttled").availability, Availability::Unsupported);

    const auto metrics = collectAll(nucEngine, {"ProcessorMetrics", "ProcessorMetrics", nucCpu.vars});
    CHECK_EQ(get<std::uint64_t>(metrics, "OperatingSpeedMHz"), std::uint64_t(2900));
    CHECK_EQ(get<std::string>(metrics, "ThermalLimitThrottleDuration"), std::string("PT12.345S"));
    const auto piMetrics = collectAll(piEngine, {"ProcessorMetrics", "ProcessorMetrics", piCpu.vars});
    CHECK_EQ(piMetrics.at("ThermalLimitThrottleDuration").availability, Availability::Unsupported);
}

TEST(fallback_order_and_failure_ranking)
{
    testutil::TempTree tree;
    tree.write("/sys/class/dmi/id/product_serial", "SECRET\n");
    tree.write("/sys/firmware/devicetree/base/serial-number", std::string("BOARD1\0", 7));
    FixturePlatform host(tree.root());
    TelemetryEngine engine(shippedConfig().telemetry, host.platform);
    const ResourceContext system{"ComputerSystem", "1", {}};

    // First source wins when it is readable.
    CHECK_EQ(std::get<std::string>(engine.collectProperty(system, "SerialNumber").value), std::string("SECRET"));

    if (!testutil::runningAsRoot()) {
        // Root-only DMI file: fall back to the next source rather than fail.
        tree.chmod("/sys/class/dmi/id/product_serial", 0000);
        engine.clearCache();
        CHECK_EQ(std::get<std::string>(engine.collectProperty(system, "SerialNumber").value), std::string("BOARD1"));
        // With no fallback the property is supported but unreadable: null, not omitted.
        ::unlink((tree.root() + "/sys/firmware/devicetree/base/serial-number").c_str());
        engine.clearCache();
        CHECK_EQ(engine.collectProperty(system, "SerialNumber").availability, Availability::PermissionDenied);
    }
}

TEST(transient_failure_after_success_is_unavailable_not_unsupported)
{
    testutil::TempTree tree;
    tree.write("/proc/sys/kernel/hostname", "edge01\n");
    FixturePlatform host(tree.root());
    TelemetryEngine engine(shippedConfig().telemetry, host.platform);
    const ResourceContext system{"ComputerSystem", "1", {}};
    CHECK(engine.collectProperty(system, "HostName").ok());
    ::unlink((tree.root() + "/proc/sys/kernel/hostname").c_str());
    engine.clearCache();
    CHECK_EQ(engine.collectProperty(system, "HostName").availability, Availability::Unavailable);

    // A fresh engine has never seen it: genuinely unsupported.
    TelemetryEngine fresh(shippedConfig().telemetry, host.platform);
    CHECK_EQ(fresh.collectProperty(system, "HostName").availability, Availability::Unsupported);
}

TEST(runtime_values_are_cached_for_their_refresh_interval)
{
    testutil::TempTree tree;
    tree.write("/proc/sys/kernel/hostname", "before\n");
    FixturePlatform host(tree.root());
    TelemetryEngine engine(shippedConfig().telemetry, host.platform);
    const ResourceContext system{"ComputerSystem", "1", {}};
    CHECK_EQ(std::get<std::string>(engine.collectProperty(system, "HostName").value), std::string("before"));
    tree.write("/proc/sys/kernel/hostname", "after\n");
    // "network" refresh class is 2 s: still the cached value...
    CHECK_EQ(std::get<std::string>(engine.collectProperty(system, "HostName").value), std::string("before"));
    // ...until the cache is dropped.
    engine.clearCache();
    CHECK_EQ(std::get<std::string>(engine.collectProperty(system, "HostName").value), std::string("after"));
}

TEST(declared_type_is_enforced)
{
    RegistryDiagnostics diag;
    const auto registry = TelemetryRegistry::loadString(registryWith("ComputerSystem", R"(
        "Count": {"checklist": "-", "requirement": "Stretch", "type": "integer", "nullable": true,
                  "refresh": "inventory", "status": "implemented",
                  "sources": [{"reader": "file", "path": "/value", "transform": "text"}]})"),
        testVocabulary(), diag);
    CHECK(diag.ok());
    testutil::TempTree tree;
    tree.write("/value", "seven\n");
    FixturePlatform host(tree.root());
    TelemetryEngine engine(registry, host.platform);
    CHECK_EQ(engine.collectProperty({"ComputerSystem", "1", {}}, "Count").availability, Availability::InvalidData);
}

// The success criterion: a new property that uses existing readers and
// transforms needs only a registry entry - no collector, model or handler.
TEST(new_property_needs_only_a_registry_entry)
{
    RegistryDiagnostics diag;
    const auto registry = TelemetryRegistry::loadString(registryWith("EthernetInterface", R"(
        "MTUSize": {"checklist": "-", "requirement": "Stretch", "type": "integer", "nullable": true,
                    "refresh": "network", "status": "implemented",
                    "sources": [{"reader": "file", "path": "/sys/class/net/{interface}/mtu", "transform": "u64"}]})"),
        testVocabulary(), diag);
    CHECK(diag.ok());
    testutil::TempTree tree;
    tree.write("/sys/class/net/eth0/mtu", "1500\n");
    tree.write("/sys/class/net/eth1/mtu", "9000\n");
    FixturePlatform host(tree.root());
    TelemetryEngine engine(registry, host.platform);
    const auto eth0 = engine.collectProperty({"EthernetInterface", "eth0", {{"interface", "eth0"}}}, "MTUSize");
    const auto eth1 = engine.collectProperty({"EthernetInterface", "eth1", {{"interface", "eth1"}}}, "MTUSize");
    CHECK_EQ(std::get<std::uint64_t>(eth0.value), std::uint64_t(1500));
    CHECK_EQ(std::get<std::uint64_t>(eth1.value), std::uint64_t(9000));
}

TEST(pending_properties_are_never_collected)
{
    FixturePlatform pi(kSource + "/tests/fixtures/raspberry_pi");
    TelemetryEngine engine(shippedConfig().telemetry, pi.platform);
    const auto result = engine.collectProperty({"ProcessorMetrics", "ProcessorMetrics", {}}, "PowerLimitThrottleDuration");
    CHECK_EQ(result.availability, Availability::Unsupported);
    for (const auto& entry : engine.collect({"ProcessorMetrics", "ProcessorMetrics", {{"cpus", "0-3"}, {"firstCpu", "cpu0"}}}))
        CHECK(entry.def->status == PropertyStatus::Implemented);
}

TEST_MAIN()
