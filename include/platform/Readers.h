#pragma once

// Shared Linux readers.  Every collector and the telemetry engine read
// hardware data through these functions instead of opening files directly, so
// error handling (missing file vs. permission vs. malformed data) is uniform.
//
// Readers return CollectionResult with a std::string value; transforms in
// telemetry/Transforms.h turn that text into typed, normalized values.

#include "platform/CommandRunner.h"
#include "platform/FileSystem.h"
#include "telemetry/CollectionResult.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hwtel {

// Everything a collector needs from the host, injectable for tests.
struct Platform {
    const FileSystem& fs;
    CommandRunner& commands;
    // uname(2) machine field, e.g. "aarch64".  Fixture runs read it from
    // <root>/.fixture/uname_machine instead.
    std::function<std::optional<std::string>()> unameMachine;
    std::function<std::chrono::system_clock::time_point()> now;
};

// ---- text helpers ---------------------------------------------------------

std::string_view trim(std::string_view text);
std::vector<std::string> splitWhitespace(std::string_view text);
std::vector<std::string> splitLines(std::string_view text);
bool startsWith(std::string_view text, std::string_view prefix);

// Strict numeric parsing: the whole (trimmed) string must be a number and fit
// the target type, otherwise nullopt.  No silent truncation or wrap-around.
std::optional<std::uint64_t> parseU64(std::string_view text);
std::optional<std::int64_t> parseI64(std::string_view text);
std::optional<double> parseDouble(std::string_view text);
std::optional<std::uint64_t> parseHex(std::string_view text);  // "0x1f" or "1f"

// ---- readers --------------------------------------------------------------

// Whole file as text: surrounding whitespace and trailing NUL terminators
// (device-tree strings) removed.  Empty content is InvalidData.
CollectionResult readText(const FileSystem& fs, const std::string& path);

// First line "key<sep>value" whose trimmed key equals `key`; returns the
// trimmed value.  separator " " means "any run of whitespace".
//   /proc/meminfo  key "MemTotal" sep ":"  -> "926764 kB"
//   /proc/stat     key "btime"    sep " "  -> "1793247289"
//   /proc/cpuinfo  key "CPU part" sep ":"  -> "0xd03"
CollectionResult readKeyValue(const FileSystem& fs, const std::string& path,
                              const std::string& key, const std::string& separator);

// Zero-based whitespace-separated field, e.g. field 2 of /sys/block/X/stat.
CollectionResult readField(const FileSystem& fs, const std::string& path, std::size_t index);

// Trimmed stdout of an allowlisted utility.
CollectionResult readCommand(CommandRunner& commands, const std::string& name,
                             const std::vector<std::string>& args);

// Directory entries that start with `prefix` (all entries when empty).
std::vector<std::string> listDirectory(const FileSystem& fs, const std::string& path,
                                       const std::string& prefix = {});

// Map a filesystem status onto the availability model.
Availability availabilityFor(FsStatus status);

// Parse Linux CPU list syntax ("0-3,8,10-11") into CPU numbers.
std::optional<std::vector<unsigned>> parseCpuList(std::string_view text);

}  // namespace hwtel
