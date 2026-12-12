// Named collection functions referenced from config/telemetry.json as
// {"reader": "function", "function": "<name>"}.
//
// These cover values that are not a single file read: CPU topology counts,
// lookups that need two source fields, derived identities and acquisition
// timestamps.  Each function reports availability the same way readers do.

#include "telemetry/TelemetryEngine.h"
#include "telemetry/Transforms.h"

#include "crow/TinySHA1.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <set>

namespace hwtel {
namespace {

// ---- CPU identification tables -------------------------------------------

// /proc/cpuinfo "CPU implementer" (MIDR_EL1.Implementer).
const std::map<std::uint64_t, std::string>& armImplementers()
{
    static const std::map<std::uint64_t, std::string> table = {
        {0x41, "ARM Limited"},          {0x42, "Broadcom Corporation"},
        {0x43, "Cavium Inc."},          {0x46, "Fujitsu Ltd."},
        {0x48, "HiSilicon Technologies"}, {0x4e, "NVIDIA Corporation"},
        {0x51, "Qualcomm Technologies"}, {0x61, "Apple Inc."},
        {0xc0, "Ampere Computing"},
    };
    return table;
}

// /proc/cpuinfo "CPU part" for implementer 0x41 (ARM Limited).
const std::map<std::uint64_t, std::string>& armCorePartNumbers()
{
    static const std::map<std::uint64_t, std::string> table = {
        {0xd03, "Cortex-A53"}, {0xd04, "Cortex-A35"}, {0xd05, "Cortex-A55"},
        {0xd07, "Cortex-A57"}, {0xd08, "Cortex-A72"}, {0xd09, "Cortex-A73"},
        {0xd0a, "Cortex-A75"}, {0xd0b, "Cortex-A76"}, {0xd0c, "Neoverse-N1"},
        {0xd0d, "Cortex-A77"}, {0xd41, "Cortex-A78"}, {0xd46, "Cortex-A510"},
        {0xd47, "Cortex-A710"},
    };
    return table;
}

CollectionResult cpuinfoHex(const Platform& platform, const std::string& key)
{
    CollectionResult raw = readKeyValue(platform.fs, "/proc/cpuinfo", key, ":");
    if (!raw.ok())
        return raw;
    const auto number = parseHex(std::get<std::string>(raw.value));
    if (!number)
        return raw.failed(Availability::InvalidData, key + " is not hexadecimal");
    return raw.withValue(*number);
}

CollectionResult armCpuManufacturer(const FunctionCall& call)
{
    const CollectionResult implementer = cpuinfoHex(call.platform, "CPU implementer");
    if (!implementer.ok())
        return implementer;
    const auto code = std::get<std::uint64_t>(implementer.value);
    const auto& table = armImplementers();
    const auto it = table.find(code);
    if (it == table.end())
        return implementer.failed(Availability::InvalidData, "unknown ARM implementer " + std::to_string(code));
    return implementer.withValue(it->second);
}

CollectionResult armCpuModel(const FunctionCall& call)
{
    const CollectionResult implementer = cpuinfoHex(call.platform, "CPU implementer");
    if (!implementer.ok())
        return implementer;
    const CollectionResult part = cpuinfoHex(call.platform, "CPU part");
    if (!part.ok())
        return part;
    if (std::get<std::uint64_t>(implementer.value) != 0x41)
        return part.failed(Availability::Unsupported, "part table only covers ARM Limited cores");
    const auto code = std::get<std::uint64_t>(part.value);
    const auto it = armCorePartNumbers().find(code);
    if (it == armCorePartNumbers().end()) {
        char hex[16];
        std::snprintf(hex, sizeof(hex), "0x%llx", static_cast<unsigned long long>(code));
        return part.failed(Availability::InvalidData, std::string("unknown ARM core part ") + hex);
    }
    return part.withValue(it->second);
}

CollectionResult unameMachine(const FunctionCall& call)
{
    if (!call.platform.unameMachine)
        return CollectionResult::unsupported("uname not available");
    const auto machine = call.platform.unameMachine();
    if (!machine || machine->empty())
        return CollectionResult::unavailable("uname machine unavailable");
    return CollectionResult::available(*machine, "uname:machine");
}

// ---- processor topology ----------------------------------------------------

// Logical CPU numbers that belong to the processor, from discovery ("0,1,2,3").
std::vector<unsigned> packageCpus(const FunctionCall& call)
{
    const auto cpus = parseCpuList(call.context.var("cpus"));
    return cpus ? *cpus : std::vector<unsigned>{};
}

std::string cpuDir(unsigned cpu)
{
    return "/sys/devices/system/cpu/cpu" + std::to_string(cpu);
}

CollectionResult totalThreads(const FunctionCall& call)
{
    const auto cpus = packageCpus(call);
    if (cpus.empty())
        return CollectionResult::unsupported("no logical CPUs in processor context");
    return CollectionResult::available(static_cast<std::uint64_t>(cpus.size()), "topology:cpus");
}

CollectionResult totalCores(const FunctionCall& call)
{
    const auto cpus = packageCpus(call);
    if (cpus.empty())
        return CollectionResult::unsupported("no logical CPUs in processor context");

    // Each distinct sibling set (logical CPUs sharing one core) is one core.
    std::set<std::string> cores;
    unsigned unknown = 0;
    bool smt = false;
    for (unsigned cpu : cpus) {
        CollectionResult siblings = readText(call.platform.fs, cpuDir(cpu) + "/topology/core_cpus_list");
        if (!siblings.ok())
            siblings = readText(call.platform.fs, cpuDir(cpu) + "/topology/thread_siblings_list");
        if (!siblings.ok()) {
            ++unknown;  // e.g. offline CPU whose topology directory is hidden
            continue;
        }
        const std::string list = std::get<std::string>(siblings.value);
        const auto members = parseCpuList(list);
        if (!members)
            return siblings.failed(Availability::InvalidData, "bad sibling list " + list);
        if (members->size() > 1)
            smt = true;
        cores.insert(list);
    }
    if (cores.empty())
        return CollectionResult::unsupported("no CPU topology information");
    if (unknown && smt)
        return CollectionResult::unavailable("topology unknown for " + std::to_string(unknown) +
                                             " CPUs on an SMT processor");
    // Without SMT every logical CPU is its own core, so CPUs whose topology
    // is hidden still count as one core each.
    return CollectionResult::available(static_cast<std::uint64_t>(cores.size() + unknown),
                                       "file:/sys/devices/system/cpu/cpu*/topology/core_cpus_list");
}

// Highest frequency file value among the package's CPUs, in MHz.
CollectionResult maxFrequencyMHz(const FunctionCall& call, const std::string& file, bool onlineOnly)
{
    const auto cpus = packageCpus(call);
    CollectionResult best = CollectionResult::unsupported("no " + file);
    std::optional<std::uint64_t> highest;
    for (unsigned cpu : cpus) {
        if (onlineOnly) {
            const auto online = readText(call.platform.fs, cpuDir(cpu) + "/online");
            if (online.ok() && std::get<std::string>(online.value) == "0")
                continue;
        }
        CollectionResult raw = readText(call.platform.fs, cpuDir(cpu) + "/cpufreq/" + file);
        if (raw.ok())
            raw = TransformRegistry::builtin().apply({"khz_to_mhz"}, raw);
        if (!raw.ok()) {
            if (failureRank(raw.availability) > failureRank(best.availability))
                best = raw;
            continue;
        }
        const auto mhz = std::get<std::uint64_t>(raw.value);
        if (!highest || mhz > *highest) {
            highest = mhz;
            best = raw;
        }
    }
    if (highest)
        best.source = "file:/sys/devices/system/cpu/cpu*/cpufreq/" + file + " (max over processor)";
    return best;
}

CollectionResult processorMaxSpeed(const FunctionCall& call)
{
    return maxFrequencyMHz(call, "cpuinfo_max_freq", false);
}

CollectionResult processorOperatingSpeed(const FunctionCall& call)
{
    return maxFrequencyMHz(call, "scaling_cur_freq", true);
}

// ---- identities and timestamps ----------------------------------------------

std::string uuidV5(const std::array<std::uint8_t, 16>& ns, const std::string& name)
{
    sha1::SHA1 sha;
    sha.processBytes(ns.data(), ns.size());
    sha.processBytes(name.data(), name.size());
    std::uint8_t digest[20];
    sha.getDigestBytes(digest);
    digest[6] = static_cast<std::uint8_t>((digest[6] & 0x0f) | 0x50);  // version 5
    digest[8] = static_cast<std::uint8_t>((digest[8] & 0x3f) | 0x80);  // RFC 4122 variant
    char out[37];
    std::snprintf(out, sizeof(out),
                  "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                  digest[0], digest[1], digest[2], digest[3], digest[4], digest[5], digest[6], digest[7],
                  digest[8], digest[9], digest[10], digest[11], digest[12], digest[13], digest[14], digest[15]);
    return out;
}

// The Redfish service UUID must be stable across restarts.  It is derived
// deterministically from the system UUID, so no state needs to be written.
CollectionResult derivedServiceUuid(const FunctionCall& call)
{
    static const std::array<std::uint8_t, 16> kNamespace = {
        0x6b, 0x1d, 0x2f, 0x4e, 0x93, 0x0a, 0x4c, 0x55, 0xa1, 0x7e, 0x3d, 0x20, 0x8f, 0x61, 0xc4, 0x02};
    const ResourceContext system{"ComputerSystem", "1", {}, {}};
    const CollectionResult systemUuid = call.engine.collectProperty(system, "UUID");
    if (!systemUuid.ok())
        return systemUuid.failed(systemUuid.availability, "system UUID unavailable");
    CollectionResult result = systemUuid.withValue(
        uuidV5(kNamespace, "hardware-telemetry-service:" + std::get<std::string>(systemUuid.value)));
    result.source = "uuid5(ComputerSystem.UUID)";
    return result;
}

std::string iso8601(std::chrono::system_clock::time_point time)
{
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(time.time_since_epoch()).count();
    return unixToIso8601(static_cast<std::int64_t>(seconds));
}

// Acquisition time of this resource's Reading property.
CollectionResult readingTime(const FunctionCall& call)
{
    const CollectionResult reading = call.sibling("Reading");
    if (!reading.ok())
        return reading.failed(reading.availability, "no reading");
    CollectionResult result = CollectionResult::available(iso8601(reading.timestamp), "acquisition time of Reading");
    result.timestamp = reading.timestamp;
    return result;
}

FunctionRegistry makeBuiltin()
{
    FunctionRegistry registry;
    registry.add("uname_machine", unameMachine);
    registry.add("arm_cpu_manufacturer", armCpuManufacturer);
    registry.add("arm_cpu_model", armCpuModel);
    registry.add("processor_total_cores", totalCores);
    registry.add("processor_total_threads", totalThreads);
    registry.add("processor_max_speed_mhz", processorMaxSpeed);
    registry.add("processor_operating_speed_mhz", processorOperatingSpeed);
    registry.add("derived_service_uuid", derivedServiceUuid);
    registry.add("reading_time", readingTime);
    return registry;
}

}  // namespace

const FunctionRegistry& FunctionRegistry::builtin()
{
    static const FunctionRegistry registry = makeBuiltin();
    return registry;
}

}  // namespace hwtel
