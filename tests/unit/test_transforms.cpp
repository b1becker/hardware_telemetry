// Unit tests for normalization transforms and the JSON serializer.

#include "TestFramework.h"

#include "redfish/Json.h"
#include "telemetry/Transforms.h"

using namespace hwtel;

namespace {
CollectionResult apply(const std::string& transform, const std::string& input)
{
    return TransformRegistry::builtin().apply({transform}, CollectionResult::available(input, "test"));
}
template <typename T>
T valueOf(const CollectionResult& result)
{
    return std::get<T>(result.value);
}
}  // namespace

TEST(unit_conversions)
{
    CHECK_EQ(valueOf<std::uint64_t>(apply("khz_to_mhz", "1200000")), std::uint64_t(1200));
    CHECK_EQ(apply("khz_to_mhz", "0").availability, Availability::InvalidData);
    CHECK_EQ(valueOf<double>(apply("millidegc_to_degc", "71000")), 71.0);
    CHECK_EQ(valueOf<double>(apply("millidegc_to_degc", "-5500")), -5.5);
    CHECK_EQ(valueOf<double>(apply("kib_to_gib", "1048576 kB")), 1.0);
    CHECK_EQ(apply("kib_to_gib", "1048576 MB").availability, Availability::InvalidData);
    CHECK_EQ(valueOf<std::uint64_t>(apply("kib_to_mib", "926764 kB")), std::uint64_t(905));
    CHECK_EQ(valueOf<std::uint64_t>(apply("sectors_to_bytes", "124735488")), std::uint64_t(63864569856ULL));
    CHECK_EQ(valueOf<std::uint64_t>(apply("sectors_to_kib", "884346")), std::uint64_t(442173));
    CHECK_EQ(apply("sectors_to_bytes", "36028797018963968").availability, Availability::InvalidData);
    CHECK_EQ(valueOf<double>(apply("millivolt_to_volt", "1200")), 1.2);
}

TEST(counters_use_unsigned_64_bit)
{
    const auto big = apply("u64", "18446744073709551615");
    CHECK(big.ok());
    CHECK_EQ(valueOf<std::uint64_t>(big), std::uint64_t(18446744073709551615ULL));
    CHECK_EQ(apply("u64", "-3").availability, Availability::InvalidData);
    CHECK_EQ(apply("u64", "18446744073709551616").availability, Availability::InvalidData);
}

TEST(timestamps)
{
    CHECK_EQ(valueOf<std::string>(apply("unix_to_iso8601", "1793247289")), std::string("2026-10-29T04:14:49Z"));
    CHECK_EQ(apply("unix_to_iso8601", "0").availability, Availability::InvalidData);
    CHECK_EQ(apply("unix_to_iso8601", "soon").availability, Availability::InvalidData);
    CHECK_EQ(millisecondsToIsoDuration(0), std::string("PT0S"));
    CHECK_EQ(millisecondsToIsoDuration(12345), std::string("PT12.345S"));
    CHECK_EQ(millisecondsToIsoDuration(1500), std::string("PT1.5S"));
}

TEST(enumeration_mappings)
{
    CHECK_EQ(valueOf<std::string>(apply("machine_to_processor_architecture", "aarch64")), std::string("ARM"));
    CHECK_EQ(valueOf<std::string>(apply("machine_to_instruction_set", "aarch64")), std::string("ARM-A64"));
    CHECK_EQ(valueOf<std::string>(apply("machine_to_processor_architecture", "x86_64")), std::string("x86"));
    CHECK_EQ(valueOf<std::string>(apply("machine_to_instruction_set", "x86_64")), std::string("x86-64"));
    CHECK_EQ(valueOf<std::string>(apply("machine_to_instruction_set", "armv7l")), std::string("ARM-A32"));
    CHECK_EQ(apply("machine_to_instruction_set", "vax").availability, Availability::InvalidData);

    CHECK_EQ(valueOf<std::string>(apply("smbios_chassis_type", "35")), std::string("StandAlone"));
    CHECK_EQ(valueOf<std::string>(apply("smbios_chassis_type", "23")), std::string("RackMount"));
    CHECK_EQ(valueOf<std::string>(apply("smbios_chassis_type", "1")), std::string("Other"));
    CHECK_EQ(apply("smbios_chassis_type", "2").availability, Availability::Unsupported);
    CHECK_EQ(apply("smbios_chassis_type", "99").availability, Availability::InvalidData);

    CHECK_EQ(valueOf<std::string>(apply("dt_model_to_chassis_type", "Raspberry Pi 4 Model B Rev 1.4")), std::string("Card"));
    CHECK_EQ(apply("dt_model_to_manufacturer", "Some Other Board").availability, Availability::Unsupported);
    CHECK_EQ(valueOf<std::string>(apply("x86_vendor_to_manufacturer", "GenuineIntel")), std::string("Intel(R) Corporation"));
}

TEST(network_normalization)
{
    // -1 means "unknown speed", never a negative link speed.
    CHECK_EQ(apply("link_speed_mbps", "-1").availability, Availability::Unavailable);
    CHECK_EQ(valueOf<std::uint64_t>(apply("link_speed_mbps", "1000")), std::uint64_t(1000));
    CHECK_EQ(valueOf<bool>(apply("duplex_to_bool", "full")), true);
    CHECK_EQ(valueOf<bool>(apply("duplex_to_bool", "half")), false);
    CHECK_EQ(apply("duplex_to_bool", "unknown").availability, Availability::Unavailable);
    CHECK_EQ(valueOf<std::string>(apply("operstate_to_link_status", "up")), std::string("LinkUp"));
    CHECK_EQ(valueOf<std::string>(apply("operstate_to_link_status", "down")), std::string("NoLink"));
    CHECK_EQ(apply("operstate_to_link_status", "unknown").availability, Availability::Unavailable);
    CHECK_EQ(valueOf<std::string>(apply("mac_address", "B8:27:EB:00:00:01")), std::string("b8:27:eb:00:00:01"));
    CHECK_EQ(apply("mac_address", "00:00:00:00:00:00").availability, Availability::Unsupported);
    CHECK_EQ(apply("mac_address", "b8:27:eb").availability, Availability::InvalidData);
}

TEST(identity_values)
{
    CHECK_EQ(valueOf<std::string>(apply("uuid", "4C4C4544-0035-3010-8030-B4C04F4A4E32")),
             std::string("4c4c4544-0035-3010-8030-b4c04f4a4e32"));
    CHECK_EQ(apply("uuid", "00000000-0000-0000-0000-000000000000").availability, Availability::Unsupported);
    CHECK_EQ(apply("uuid", "not-a-uuid").availability, Availability::InvalidData);
    CHECK_EQ(apply("dmi_text", "To Be Filled By O.E.M.").availability, Availability::Unsupported);
    CHECK_EQ(valueOf<std::string>(apply("dmi_text", "NUC8i5BEH")), std::string("NUC8i5BEH"));
}

TEST(raspberry_pi_throttle_flags)
{
    auto none = decodePiThrottled(0x0);
    CHECK(!none.throttled);
    CHECK(none.causes.empty());
    // Under-voltage "since boot" bits alone do not mean throttled now.
    CHECK(!decodePiThrottled(0x50000).throttled);
    auto undervolt = decodePiThrottled(0x50005);
    CHECK(undervolt.throttled);
    CHECK_EQ(undervolt.causes.size(), std::size_t(1));
    CHECK_EQ(undervolt.causes[0], std::string("PowerLimit"));
    auto thermal = decodePiThrottled(0x80008 | 0x2);
    CHECK_EQ(thermal.causes[0], std::string("ThermalLimit"));
    CHECK_EQ(decodePiThrottled(0x4).causes[0], std::string("Unknown"));

    CHECK_EQ(valueOf<bool>(apply("pi_throttled_active", "throttled=0x0")), false);
    CHECK(valueOf<StringList>(apply("pi_throttle_causes", "throttled=0x0")).empty());
    CHECK_EQ(apply("pi_throttled_active", "error=1").availability, Availability::InvalidData);
}

TEST(transform_chains_stop_at_failure)
{
    const auto& registry = TransformRegistry::builtin();
    const auto result = registry.apply({"u64", "khz_to_mhz"}, CollectionResult::available(std::string("1500000")));
    CHECK_EQ(valueOf<std::uint64_t>(result), std::uint64_t(1500));
    const auto failed = registry.apply({"u64", "khz_to_mhz"}, CollectionResult::available(std::string("x")));
    CHECK_EQ(failed.availability, Availability::InvalidData);
    const auto unknown = registry.apply({"no_such_transform"}, CollectionResult::available(std::string("1")));
    CHECK_EQ(unknown.availability, Availability::InvalidData);
    // Non-available inputs pass through untouched.
    const auto passthrough = registry.apply({"u64"}, CollectionResult::unavailable("read failed"));
    CHECK_EQ(passthrough.availability, Availability::Unavailable);
}

TEST(json_serialization_is_ordered_and_explicit)
{
    Json doc = Json::object();
    doc["@odata.id"] = "/redfish/v1/Systems";
    doc["Members"] = Json::array();
    doc["Members@odata.count"] = std::uint64_t(0);
    doc.setPath("Thresholds.UpperCaution.Reading", 80.0);
    doc["Reading"] = 71.0;
    doc["Missing"] = nullptr;
    doc["Text"] = "quote\" and \\ and \n";
    CHECK_EQ(doc.dump(),
             std::string("{\"@odata.id\":\"/redfish/v1/Systems\",\"Members\":[],\"Members@odata.count\":0,"
                         "\"Thresholds\":{\"UpperCaution\":{\"Reading\":80.0}},\"Reading\":71.0,"
                         "\"Missing\":null,\"Text\":\"quote\\\" and \\\\ and \\n\"}"));
    Json number(3.8245735168457031);
    CHECK_EQ(number.dump(), std::string("3.8245735168457"));
}

TEST_MAIN()
