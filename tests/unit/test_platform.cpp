// Unit tests for the shared Linux readers, filesystem and command layers.

#include "TestFramework.h"
#include "TestUtil.h"

#include "platform/CommandRunner.h"
#include "platform/FileSystem.h"
#include "platform/Readers.h"

#include <limits>

using namespace hwtel;
using testutil::TempTree;

TEST(read_text_trims_whitespace)
{
    TempTree tree;
    tree.write("/sys/class/dmi/id/sys_vendor", "  Intel Corporation \n");
    RootedFileSystem fs(tree.root());
    const auto result = readText(fs, "/sys/class/dmi/id/sys_vendor");
    CHECK(result.ok());
    CHECK_EQ(std::get<std::string>(result.value), std::string("Intel Corporation"));
    CHECK_EQ(result.source, std::string("file:/sys/class/dmi/id/sys_vendor"));
}

TEST(read_text_strips_device_tree_nul_terminator)
{
    TempTree tree;
    tree.write("/sys/firmware/devicetree/base/model", std::string("Raspberry Pi 3 Model B Rev 1.2\0", 31));
    RootedFileSystem fs(tree.root());
    const auto result = readText(fs, "/sys/firmware/devicetree/base/model");
    CHECK(result.ok());
    CHECK_EQ(std::get<std::string>(result.value), std::string("Raspberry Pi 3 Model B Rev 1.2"));
}

TEST(missing_file_is_unsupported_not_zero)
{
    TempTree tree;
    RootedFileSystem fs(tree.root());
    const auto result = readText(fs, "/sys/class/dmi/id/product_uuid");
    CHECK_EQ(result.availability, Availability::Unsupported);
    CHECK(std::holds_alternative<std::monostate>(result.value));
    CHECK(!result.diagnostic.empty());
}

TEST(empty_file_is_invalid_data)
{
    TempTree tree;
    tree.write("/sys/class/dmi/id/product_serial", "\n");
    RootedFileSystem fs(tree.root());
    CHECK_EQ(readText(fs, "/sys/class/dmi/id/product_serial").availability, Availability::InvalidData);
}

TEST(unreadable_file_is_permission_denied)
{
    if (testutil::runningAsRoot())
        return;  // root bypasses file modes; covered when run as a normal user
    TempTree tree;
    tree.write("/sys/class/dmi/id/product_serial", "ABC123\n");
    tree.chmod("/sys/class/dmi/id/product_serial", 0000);
    RootedFileSystem fs(tree.root());
    CHECK_EQ(readText(fs, "/sys/class/dmi/id/product_serial").availability, Availability::PermissionDenied);
}

TEST(key_value_reader_handles_colon_and_space_formats)
{
    TempTree tree;
    tree.write("/proc/meminfo", "MemTotal:         926764 kB\nMemFree:          190548 kB\n");
    tree.write("/proc/stat", "cpu  1 2 3\nbtime 1793247289\nprocesses 2266\n");
    tree.write("/proc/cpuinfo", "processor\t: 0\nCPU implementer\t: 0x41\nCPU part\t: 0xd03\n");
    RootedFileSystem fs(tree.root());

    CHECK_EQ(std::get<std::string>(readKeyValue(fs, "/proc/meminfo", "MemTotal", ":").value), std::string("926764 kB"));
    CHECK_EQ(std::get<std::string>(readKeyValue(fs, "/proc/stat", "btime", " ").value), std::string("1793247289"));
    CHECK_EQ(std::get<std::string>(readKeyValue(fs, "/proc/cpuinfo", "CPU part", ":").value), std::string("0xd03"));
    // Prefix of a longer key must not match.
    CHECK_EQ(readKeyValue(fs, "/proc/meminfo", "Mem", ":").availability, Availability::Unsupported);
    CHECK_EQ(readKeyValue(fs, "/proc/stat", "intr", " ").availability, Availability::Unsupported);
}

TEST(field_reader_indexes_whitespace_fields)
{
    TempTree tree;
    tree.write("/sys/block/mmcblk0/stat", "   10763     3433   884346    51790      582\n");
    RootedFileSystem fs(tree.root());
    CHECK_EQ(std::get<std::string>(readField(fs, "/sys/block/mmcblk0/stat", 2).value), std::string("884346"));
    CHECK_EQ(readField(fs, "/sys/block/mmcblk0/stat", 9).availability, Availability::InvalidData);
}

TEST(directory_listing_is_sorted_and_filtered)
{
    TempTree tree;
    tree.write("/sys/class/net/wlan0/address", "x");
    tree.write("/sys/class/net/eth0/address", "x");
    tree.write("/sys/class/net/lo/address", "x");
    RootedFileSystem fs(tree.root());
    const auto all = listDirectory(fs, "/sys/class/net");
    CHECK_EQ(all.size(), std::size_t(3));
    CHECK_EQ(all[0], std::string("eth0"));
    const auto eth = listDirectory(fs, "/sys/class/net", "eth");
    CHECK_EQ(eth.size(), std::size_t(1));
    CHECK(listDirectory(fs, "/does/not/exist").empty());
}

TEST(canonical_resolves_symlinks_inside_root)
{
    TempTree tree;
    tree.write("/sys/devices/platform/soc/usb1/1-1/net/eth0/address", "b8:27:eb:00:00:01\n");
    tree.symlink("../../devices/platform/soc/usb1/1-1/net/eth0", "/sys/class/net/eth0");
    RootedFileSystem fs(tree.root());
    const auto resolved = fs.canonical("/sys/class/net/eth0");
    CHECK(resolved.has_value());
    if (resolved)
        CHECK_EQ(*resolved, std::string("/sys/devices/platform/soc/usb1/1-1/net/eth0"));
    CHECK(readText(fs, "/sys/class/net/eth0/address").ok());
}

TEST(numeric_parsing_is_strict)
{
    CHECK_EQ(*parseU64("18446744073709551615"), std::numeric_limits<std::uint64_t>::max());
    CHECK(!parseU64("18446744073709551616"));  // overflow
    CHECK(!parseU64("-1"));
    CHECK(!parseU64("12abc"));
    CHECK(!parseU64(""));
    CHECK_EQ(*parseU64(" 42\n"), std::uint64_t(42));
    CHECK_EQ(*parseI64("-1"), std::int64_t(-1));
    CHECK_EQ(*parseI64("-9223372036854775808"), std::numeric_limits<std::int64_t>::min());
    CHECK(!parseI64("9223372036854775808"));
    CHECK_EQ(*parseHex("0x50005"), std::uint64_t(0x50005));
    CHECK(!parseHex("0xZZ"));
    CHECK(!parseDouble("nan"));
    CHECK_EQ(*parseDouble("45.1"), 45.1);
}

TEST(cpu_list_parsing)
{
    const auto cpus = parseCpuList("0-3,8,10-11");
    CHECK(cpus.has_value());
    CHECK_EQ(cpus->size(), std::size_t(7));
    CHECK_EQ((*cpus)[4], 8u);
    CHECK(!parseCpuList("3-1"));
    CHECK(!parseCpuList("a"));
}

TEST(fixture_command_runner_replays_output)
{
    TempTree tree;
    tree.write("/.fixture/commands/vcgencmd_get_throttled.out", "throttled=0x50005\n");
    RootedFileSystem fs(tree.root());
    FixtureCommandRunner runner(fs, defaultCommandAllowlist());
    const auto result = readCommand(runner, "vcgencmd", {"get_throttled"});
    CHECK(result.ok());
    CHECK_EQ(std::get<std::string>(result.value), std::string("throttled=0x50005"));
    CHECK_EQ(readCommand(runner, "vcgencmd", {"measure_temp"}).availability, Availability::Unsupported);
    CHECK_EQ(readCommand(runner, "rm", {"-rf", "/"}).availability, Availability::Unsupported);
}

TEST(process_runner_rejects_commands_off_the_allowlist)
{
    ProcessCommandRunner runner({{"echo", {"/bin/echo", "/usr/bin/echo"}}});
    CHECK_EQ(runner.run("sh", {"-c", "true"}).status, CommandStatus::NotAllowed);
    const auto echoed = runner.run("echo", {"a b", "c"});
    CHECK_EQ(echoed.status, CommandStatus::Ok);
    CHECK_EQ(echoed.output, std::string("a b c\n"));  // arguments are not shell-split
}

TEST(process_runner_enforces_timeout_and_output_limit)
{
    ProcessCommandRunner slow({{"sleep", {"/bin/sleep", "/usr/bin/sleep"}}}, std::chrono::milliseconds(200));
    const auto start = std::chrono::steady_clock::now();
    CHECK_EQ(slow.run("sleep", {"5"}).status, CommandStatus::TimedOut);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));

    ProcessCommandRunner chatty({{"seq", {"/usr/bin/seq", "/bin/seq"}}}, std::chrono::milliseconds(2000), 100);
    CHECK_EQ(chatty.run("seq", {"100000"}).status, CommandStatus::TooLarge);

    ProcessCommandRunner failing({{"false", {"/bin/false", "/usr/bin/false"}}});
    const auto failed = failing.run("false", {});
    CHECK_EQ(failed.status, CommandStatus::Failed);
    CHECK_EQ(readCommand(failing, "false", {}).availability, Availability::Unavailable);
}

TEST(caching_runner_executes_once_within_ttl)
{
    struct Counting : CommandRunner {
        int calls = 0;
        CommandOutput run(const std::string&, const std::vector<std::string>&) override
        {
            ++calls;
            CommandOutput out;
            out.status = CommandStatus::Ok;
            out.output = "x";
            return out;
        }
        bool isAllowed(const std::string&) const override { return true; }
    } inner;
    CachingCommandRunner cache(inner, std::chrono::milliseconds(60000));
    cache.run("vcgencmd", {"get_throttled"});
    cache.run("vcgencmd", {"get_throttled"});
    cache.run("vcgencmd", {"measure_temp"});
    CHECK_EQ(inner.calls, 2);
}

TEST_MAIN()
