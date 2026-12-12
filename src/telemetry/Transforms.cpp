#include "telemetry/Transforms.h"

#include "platform/Readers.h"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <limits>

namespace hwtel {

// ---- standalone conversions ------------------------------------------------

std::string unixToIso8601(std::int64_t seconds)
{
    const std::time_t time = static_cast<std::time_t>(seconds);
    std::tm utc{};
    char buffer[32]{};
    if (!gmtime_r(&time, &utc) || !std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &utc))
        return {};
    return buffer;
}

std::string millisecondsToIsoDuration(std::uint64_t milliseconds)
{
    // ISO 8601 duration as used by Redfish, e.g. "PT12.345S".
    std::string out = "PT" + std::to_string(milliseconds / 1000);
    const std::uint64_t fraction = milliseconds % 1000;
    if (fraction) {
        std::string digits = std::to_string(fraction);
        digits.insert(0, 3 - digits.size(), '0');
        while (!digits.empty() && digits.back() == '0')
            digits.pop_back();
        out += "." + digits;
    }
    return out + "S";
}

std::optional<std::string> smbiosChassisTypeToRedfish(std::uint64_t type)
{
    // SMBIOS 3.x (DSP0134) table 17 -> Redfish Chassis.ChassisType.
    // Only mappings whose meaning is unambiguous are listed; type 2
    // ("Unknown") has no mapping and is therefore reported as unavailable.
    switch (type) {
    case 1:                                    // Other
        return "Other";
    case 3: case 4: case 5: case 6: case 7:    // Desktop .. Tower
    case 8: case 9: case 10: case 11:          // Portable .. Hand Held
    case 13: case 14: case 15: case 16:        // All in One .. Lunch Box
    case 17:                                   // Main Server Chassis
    case 24:                                   // Sealed-case PC
    case 30: case 31: case 32:                 // Tablet, Convertible, Detachable
    case 33: case 34: case 35: case 36:        // IoT Gateway, Embedded PC, Mini PC, Stick PC
        return "StandAlone";
    case 18: case 20:                          // Expansion / Bus Expansion Chassis
        return "Expansion";
    case 22:                                   // RAID Chassis
        return "StorageEnclosure";
    case 23:                                   // Rack Mount Chassis
        return "RackMount";
    case 25: case 29:                          // Multi-system chassis, Blade Enclosure
        return "Enclosure";
    case 28:                                   // Blade
        return "Blade";
    default:
        return std::nullopt;
    }
}

std::optional<std::string> machineToProcessorArchitecture(const std::string& machine)
{
    if (machine == "x86_64" || machine == "i386" || machine == "i486" || machine == "i586" || machine == "i686")
        return "x86";
    if (machine == "aarch64" || machine == "arm64" || startsWith(machine, "armv"))
        return "ARM";
    if (startsWith(machine, "riscv"))
        return "RISC-V";
    if (startsWith(machine, "mips"))
        return "MIPS";
    if (startsWith(machine, "ppc"))
        return "Power";
    if (machine == "ia64")
        return "IA-64";
    return std::nullopt;
}

std::optional<std::string> machineToInstructionSet(const std::string& machine)
{
    if (machine == "x86_64")
        return "x86-64";
    if (machine == "i386" || machine == "i486" || machine == "i586" || machine == "i686")
        return "x86";
    if (machine == "aarch64" || machine == "arm64")
        return "ARM-A64";
    if (startsWith(machine, "armv"))
        return "ARM-A32";
    if (machine == "riscv64")
        return "RV64";
    if (machine == "riscv32")
        return "RV32";
    if (machine == "mips64")
        return "MIPS64";
    if (machine == "mips")
        return "MIPS32";
    if (startsWith(machine, "ppc"))
        return "PowerISA";
    if (machine == "ia64")
        return "IA-64";
    return std::nullopt;
}

PiThrottleState decodePiThrottled(std::uint64_t flags)
{
    // Raspberry Pi firmware get_throttled bits (current state, bits 0-3):
    //   0 under-voltage detected      1 ARM frequency capped
    //   2 currently throttled         3 soft temperature limit active
    // Bits 16-19 report the same conditions "since boot" and do not describe
    // the current state, so they are ignored here.
    PiThrottleState state;
    state.throttled = (flags & 0x0E) != 0;
    if (!state.throttled)
        return state;
    if (flags & 0x01)
        state.causes.push_back("PowerLimit");
    if (flags & 0x08)
        state.causes.push_back("ThermalLimit");
    if (state.causes.empty())
        state.causes.push_back("Unknown");
    return state;
}

// ---- registry ------------------------------------------------------------

void TransformRegistry::add(const std::string& name, TransformFn fn, std::string description)
{
    entries_[name] = Entry{std::move(fn), std::move(description)};
}

bool TransformRegistry::contains(const std::string& name) const
{
    return entries_.count(name) != 0;
}

const TransformFn* TransformRegistry::find(const std::string& name) const
{
    const auto it = entries_.find(name);
    return it == entries_.end() ? nullptr : &it->second.fn;
}

std::vector<std::string> TransformRegistry::names() const
{
    std::vector<std::string> out;
    for (const auto& entry : entries_)
        out.push_back(entry.first);
    return out;
}

CollectionResult TransformRegistry::apply(const std::vector<std::string>& chain, CollectionResult input) const
{
    for (const auto& name : chain) {
        if (!input.ok())
            return input;
        const TransformFn* fn = find(name);
        if (!fn)
            return input.failed(Availability::InvalidData, "unknown transform " + name);
        input = (*fn)(input);
    }
    return input;
}

namespace {

// Text of an Available input, or nullopt if it is not a string.
std::optional<std::string> text(const CollectionResult& in)
{
    if (const auto* s = std::get_if<std::string>(&in.value))
        return *s;
    return std::nullopt;
}

CollectionResult notText(const CollectionResult& in)
{
    return in.failed(Availability::InvalidData, "expected text, got " + describe(in.value));
}

// Builds a transform that parses an unsigned integer and maps it.
template <typename Fn>
TransformFn unsignedTransform(Fn map)
{
    return [map](const CollectionResult& in) -> CollectionResult {
        std::optional<std::uint64_t> number;
        if (const auto* u = std::get_if<std::uint64_t>(&in.value))
            number = *u;
        else if (const auto s = text(in))
            number = parseU64(*s);
        if (!number)
            return in.failed(Availability::InvalidData, "not an unsigned integer: " + describe(in.value));
        return map(in, *number);
    };
}

template <typename Fn>
TransformFn signedTransform(Fn map)
{
    return [map](const CollectionResult& in) -> CollectionResult {
        std::optional<std::int64_t> number;
        if (const auto* i = std::get_if<std::int64_t>(&in.value))
            number = *i;
        else if (const auto s = text(in))
            number = parseI64(*s);
        if (!number)
            return in.failed(Availability::InvalidData, "not an integer: " + describe(in.value));
        return map(in, *number);
    };
}

TransformFn scaleSigned(double divisor)
{
    return signedTransform([divisor](const CollectionResult& in, std::int64_t v) {
        return in.withValue(static_cast<double>(v) / divisor);
    });
}

TransformFn scaleUnsigned(double divisor)
{
    return unsignedTransform([divisor](const CollectionResult& in, std::uint64_t v) {
        return in.withValue(static_cast<double>(v) / divisor);
    });
}

std::string lower(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

bool isHexString(const std::string& value)
{
    return std::all_of(value.begin(), value.end(), [](unsigned char c) { return std::isxdigit(c); });
}

// "926764 kB" -> 926764; any unit other than kB is rejected.
std::optional<std::uint64_t> parseKibValue(const std::string& value)
{
    const auto fields = splitWhitespace(value);
    if (fields.empty() || fields.size() > 2)
        return std::nullopt;
    if (fields.size() == 2 && fields[1] != "kB")
        return std::nullopt;
    return parseU64(fields[0]);
}

TransformRegistry makeBuiltin()
{
    TransformRegistry r;

    r.add("text", [](const CollectionResult& in) {
        return text(in) ? in : notText(in);
    }, "text value, unchanged");

    r.add("dmi_text", [](const CollectionResult& in) -> CollectionResult {
        const auto value = text(in);
        if (!value)
            return notText(in);
        // Placeholder strings left by firmware vendors carry no information.
        static const char* const placeholders[] = {
            "To Be Filled By O.E.M.", "To be filled by O.E.M.", "Default string",
            "System Product Name", "System manufacturer", "System Serial Number",
            "Not Specified", "Not Applicable", "None", "N/A", "0123456789",
            "Chassis Serial Number", "Chassis Manufacture", "Type1ProductConfigId",
        };
        for (const char* placeholder : placeholders)
            if (*value == placeholder)
                return in.failed(Availability::Unsupported, "placeholder value \"" + *value + "\"");
        return in;
    }, "DMI/SMBIOS text; vendor placeholder strings count as not reported");

    r.add("u64", unsignedTransform([](const CollectionResult& in, std::uint64_t v) {
        return in.withValue(v);
    }), "unsigned 64-bit integer (counters)");

    r.add("i64", signedTransform([](const CollectionResult& in, std::int64_t v) {
        return in.withValue(v);
    }), "signed 64-bit integer");

    r.add("number", [](const CollectionResult& in) -> CollectionResult {
        const auto value = text(in);
        const auto number = value ? parseDouble(*value) : std::nullopt;
        if (!number)
            return in.failed(Availability::InvalidData, "not a number: " + describe(in.value));
        return in.withValue(*number);
    }, "floating-point number");

    r.add("khz_to_mhz", unsignedTransform([](const CollectionResult& in, std::uint64_t khz) {
        if (khz == 0)
            return in.failed(Availability::InvalidData, "frequency of 0 kHz");
        return in.withValue(khz / 1000);
    }), "kHz (cpufreq) -> integer MHz, truncated");

    r.add("millidegc_to_degc", scaleSigned(1000.0), "millidegree Celsius -> degree Celsius");
    r.add("millivolt_to_volt", scaleSigned(1000.0), "mV (hwmon in*_input) -> V");
    r.add("milliamp_to_amp", scaleSigned(1000.0), "mA (hwmon curr*_input) -> A");
    r.add("microwatt_to_watt", scaleUnsigned(1e6), "uW (hwmon power*_input) -> W");
    r.add("microjoule_to_joule", scaleUnsigned(1e6), "uJ (hwmon energy*_input) -> J");
    r.add("rpm", unsignedTransform([](const CollectionResult& in, std::uint64_t v) {
        return in.withValue(static_cast<double>(v));
    }), "fan speed in RPM as a number");

    r.add("kib_to_gib", [](const CollectionResult& in) -> CollectionResult {
        const auto value = text(in);
        const auto kib = value ? parseKibValue(*value) : std::nullopt;
        if (!kib)
            return in.failed(Availability::InvalidData, "not a kB quantity: " + describe(in.value));
        return in.withValue(static_cast<double>(*kib) / (1024.0 * 1024.0));
    }, "kB as reported by /proc/meminfo (KiB) -> GiB");

    r.add("kib_to_mib", [](const CollectionResult& in) -> CollectionResult {
        const auto value = text(in);
        const auto kib = value ? parseKibValue(*value) : std::nullopt;
        if (!kib)
            return in.failed(Availability::InvalidData, "not a kB quantity: " + describe(in.value));
        return in.withValue(*kib / 1024);
    }, "KiB -> integer MiB, truncated");

    r.add("sectors_to_bytes", unsignedTransform([](const CollectionResult& in, std::uint64_t sectors) {
        if (sectors > std::numeric_limits<std::uint64_t>::max() / 512)
            return in.failed(Availability::InvalidData, "byte count overflows 64 bits");
        return in.withValue(sectors * 512);
    }), "512-byte sectors -> bytes");

    r.add("sectors_to_kib", unsignedTransform([](const CollectionResult& in, std::uint64_t sectors) {
        return in.withValue(sectors / 2);
    }), "512-byte sectors -> KiB (an odd sector count drops the final half KiB)");

    r.add("unix_to_iso8601", signedTransform([](const CollectionResult& in, std::int64_t seconds) {
        if (seconds <= 0)
            return in.failed(Availability::InvalidData, "timestamp " + std::to_string(seconds));
        const std::string iso = unixToIso8601(seconds);
        if (iso.empty())
            return in.failed(Availability::InvalidData, "timestamp out of range");
        return in.withValue(iso);
    }), "Unix seconds -> ISO 8601 UTC date-time");

    r.add("ms_to_iso8601_duration", unsignedTransform([](const CollectionResult& in, std::uint64_t ms) {
        return in.withValue(millisecondsToIsoDuration(ms));
    }), "milliseconds -> ISO 8601 duration (PTnS)");

    r.add("machine_to_processor_architecture", [](const CollectionResult& in) -> CollectionResult {
        const auto value = text(in);
        if (!value)
            return notText(in);
        if (const auto mapped = machineToProcessorArchitecture(*value))
            return in.withValue(*mapped);
        return in.failed(Availability::InvalidData, "unknown machine type " + *value);
    }, "uname machine -> Redfish ProcessorArchitecture");

    r.add("machine_to_instruction_set", [](const CollectionResult& in) -> CollectionResult {
        const auto value = text(in);
        if (!value)
            return notText(in);
        if (const auto mapped = machineToInstructionSet(*value))
            return in.withValue(*mapped);
        return in.failed(Availability::InvalidData, "unknown machine type " + *value);
    }, "uname machine -> Redfish InstructionSet");

    r.add("smbios_chassis_type", unsignedTransform([](const CollectionResult& in, std::uint64_t type) {
        if (const auto mapped = smbiosChassisTypeToRedfish(type))
            return in.withValue(*mapped);
        if (type == 2)
            return in.failed(Availability::Unsupported, "SMBIOS chassis type 2 (Unknown)");
        return in.failed(Availability::InvalidData, "unmapped SMBIOS chassis type " + std::to_string(type));
    }), "SMBIOS chassis type number -> Redfish ChassisType");

    r.add("x86_vendor_to_manufacturer", [](const CollectionResult& in) -> CollectionResult {
        const auto value = text(in);
        if (!value)
            return notText(in);
        if (*value == "GenuineIntel")
            return in.withValue(std::string("Intel(R) Corporation"));
        if (*value == "AuthenticAMD")
            return in.withValue(std::string("Advanced Micro Devices, Inc."));
        return in.failed(Availability::InvalidData, "unknown x86 vendor_id " + *value);
    }, "/proc/cpuinfo vendor_id -> manufacturer name");

    r.add("dt_model_to_manufacturer", [](const CollectionResult& in) -> CollectionResult {
        const auto value = text(in);
        if (!value)
            return notText(in);
        if (startsWith(*value, "Raspberry Pi"))
            return in.withValue(std::string("Raspberry Pi"));
        return in.failed(Availability::Unsupported, "no manufacturer mapping for model " + *value);
    }, "device-tree board model -> manufacturer (Raspberry Pi boards only)");

    r.add("dt_model_to_chassis_type", [](const CollectionResult& in) -> CollectionResult {
        const auto value = text(in);
        if (!value)
            return notText(in);
        if (startsWith(*value, "Raspberry Pi"))
            return in.withValue(std::string("Card"));  // bare single-board computer
        return in.failed(Availability::Unsupported, "no chassis type mapping for model " + *value);
    }, "device-tree board model -> ChassisType (Raspberry Pi boards: Card)");

    r.add("uuid", [](const CollectionResult& in) -> CollectionResult {
        const auto value = text(in);
        if (!value)
            return notText(in);
        const std::string uuid = lower(*value);
        const bool shape = uuid.size() == 36 && uuid[8] == '-' && uuid[13] == '-' &&
                           uuid[18] == '-' && uuid[23] == '-';
        std::string hex = uuid;
        hex.erase(std::remove(hex.begin(), hex.end(), '-'), hex.end());
        if (!shape || hex.size() != 32 || !isHexString(hex))
            return in.failed(Availability::InvalidData, "not a UUID: " + *value);
        if (hex == std::string(32, '0') || hex == std::string(32, 'f'))
            return in.failed(Availability::Unsupported, "placeholder UUID " + uuid);
        return in.withValue(uuid);
    }, "UUID text, validated and lower-cased; all-zero/all-F placeholders are ignored");

    r.add("mac_address", [](const CollectionResult& in) -> CollectionResult {
        const auto value = text(in);
        if (!value)
            return notText(in);
        const std::string mac = lower(*value);
        bool valid = mac.size() == 17;
        for (std::size_t i = 0; valid && i < mac.size(); ++i)
            valid = (i % 3 == 2) ? mac[i] == ':' : std::isxdigit(static_cast<unsigned char>(mac[i])) != 0;
        if (!valid)
            return in.failed(Availability::InvalidData, "not a MAC address: " + *value);
        if (mac == "00:00:00:00:00:00")
            return in.failed(Availability::Unsupported, "no hardware address");
        return in.withValue(mac);
    }, "MAC address, validated and lower-cased");

    r.add("operstate_to_link_status", [](const CollectionResult& in) -> CollectionResult {
        const auto value = text(in);
        if (!value)
            return notText(in);
        if (*value == "up")
            return in.withValue(std::string("LinkUp"));
        if (*value == "down" || *value == "lowerlayerdown" || *value == "notpresent")
            return in.withValue(std::string("NoLink"));
        if (*value == "dormant")
            return in.withValue(std::string("LinkDown"));
        return in.failed(Availability::Unavailable, "operstate " + *value);
    }, "/sys/class/net/<if>/operstate -> Redfish LinkStatus");

    r.add("link_speed_mbps", signedTransform([](const CollectionResult& in, std::int64_t speed) {
        // The kernel reports -1 (SPEED_UNKNOWN) when the speed is unknown,
        // e.g. while the link is down.  That is not a negative speed.
        if (speed < 0)
            return in.failed(Availability::Unavailable, "speed unknown (" + std::to_string(speed) + ")");
        return in.withValue(static_cast<std::uint64_t>(speed));
    }), "/sys/class/net/<if>/speed (Mbit/s, -1 = unknown)");

    r.add("duplex_to_bool", [](const CollectionResult& in) -> CollectionResult {
        const auto value = text(in);
        if (!value)
            return notText(in);
        if (*value == "full")
            return in.withValue(true);
        if (*value == "half")
            return in.withValue(false);
        return in.failed(Availability::Unavailable, "duplex " + *value);
    }, "/sys/class/net/<if>/duplex -> FullDuplex boolean");

    r.add("rotational_to_media_type", [](const CollectionResult& in) -> CollectionResult {
        const auto value = text(in);
        if (value && *value == "0")
            return in.withValue(std::string("SSD"));
        if (value && *value == "1")
            return in.withValue(std::string("HDD"));
        return in.failed(Availability::InvalidData, "rotational flag " + describe(in.value));
    }, "/sys/block/<dev>/queue/rotational -> Drive.MediaType");

    r.add("ethtool_permanent_address", [](const CollectionResult& in) -> CollectionResult {
        const auto value = text(in);
        const std::string prefix = "Permanent address:";
        if (!value || !startsWith(*value, prefix))
            return in.failed(Availability::InvalidData, "unexpected ethtool -P output " + describe(in.value));
        const std::string address(trim(value->substr(prefix.size())));
        if (address == "not set")
            return in.failed(Availability::Unsupported, "no permanent address");
        return TransformRegistry::builtin().apply({"mac_address"}, in.withValue(address));
    }, "'ethtool -P' output -> permanent MAC address");

    const auto throttledFlags = [](const CollectionResult& in) -> std::optional<std::uint64_t> {
        const auto value = text(in);
        if (!value || !startsWith(*value, "throttled="))
            return std::nullopt;
        return parseHex(value->substr(10));
    };
    r.add("pi_throttled_active", [throttledFlags](const CollectionResult& in) -> CollectionResult {
        const auto flags = throttledFlags(in);
        if (!flags)
            return in.failed(Availability::InvalidData, "unexpected get_throttled output " + describe(in.value));
        return in.withValue(decodePiThrottled(*flags).throttled);
    }, "vcgencmd get_throttled -> Processor.Throttled");
    r.add("pi_throttle_causes", [throttledFlags](const CollectionResult& in) -> CollectionResult {
        const auto flags = throttledFlags(in);
        if (!flags)
            return in.failed(Availability::InvalidData, "unexpected get_throttled output " + describe(in.value));
        return in.withValue(decodePiThrottled(*flags).causes);
    }, "vcgencmd get_throttled -> Processor.ThrottleCauses");

    return r;
}

}  // namespace

const TransformRegistry& TransformRegistry::builtin()
{
    static const TransformRegistry registry = makeBuiltin();
    return registry;
}

}  // namespace hwtel
