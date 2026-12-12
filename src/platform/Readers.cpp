#include "platform/Readers.h"

#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <limits>

namespace hwtel {

std::string_view trim(std::string_view text)
{
    const auto isSpace = [](char c) {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f' || c == '\0';
    };
    while (!text.empty() && isSpace(text.front()))
        text.remove_prefix(1);
    while (!text.empty() && isSpace(text.back()))
        text.remove_suffix(1);
    return text;
}

std::vector<std::string> splitWhitespace(std::string_view text)
{
    std::vector<std::string> fields;
    std::size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '\n' || text[i] == '\r'))
            ++i;
        const std::size_t start = i;
        while (i < text.size() && !(text[i] == ' ' || text[i] == '\t' || text[i] == '\n' || text[i] == '\r'))
            ++i;
        if (i > start)
            fields.emplace_back(text.substr(start, i - start));
    }
    return fields;
}

std::vector<std::string> splitLines(std::string_view text)
{
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t end = text.find('\n', start);
        if (end == std::string_view::npos) {
            if (start < text.size())
                lines.emplace_back(text.substr(start));
            break;
        }
        lines.emplace_back(text.substr(start, end - start));
        start = end + 1;
    }
    return lines;
}

bool startsWith(std::string_view text, std::string_view prefix)
{
    return text.size() >= prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
}

std::optional<std::uint64_t> parseU64(std::string_view text)
{
    text = trim(text);
    if (text.empty() || text.front() == '-' || text.front() == '+')
        return std::nullopt;
    std::uint64_t value = 0;
    for (char c : text) {
        if (c < '0' || c > '9')
            return std::nullopt;
        const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');
        if (value > (std::numeric_limits<std::uint64_t>::max() - digit) / 10)
            return std::nullopt;  // overflow
        value = value * 10 + digit;
    }
    return value;
}

std::optional<std::int64_t> parseI64(std::string_view text)
{
    text = trim(text);
    if (text.empty())
        return std::nullopt;
    const bool negative = text.front() == '-';
    if (negative || text.front() == '+')
        text.remove_prefix(1);
    const auto magnitude = parseU64(text);
    if (!magnitude)
        return std::nullopt;
    const std::uint64_t limit = negative
        ? static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) + 1
        : static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    if (*magnitude > limit)
        return std::nullopt;
    if (negative)
        return *magnitude == limit ? std::numeric_limits<std::int64_t>::min()
                                   : -static_cast<std::int64_t>(*magnitude);
    return static_cast<std::int64_t>(*magnitude);
}

std::optional<double> parseDouble(std::string_view text)
{
    const std::string copy(trim(text));
    if (copy.empty())
        return std::nullopt;
    char* end = nullptr;
    errno = 0;
    const double value = std::strtod(copy.c_str(), &end);
    if (end != copy.c_str() + copy.size() || errno == ERANGE || !std::isfinite(value))
        return std::nullopt;
    return value;
}

std::optional<std::uint64_t> parseHex(std::string_view text)
{
    text = trim(text);
    if (startsWith(text, "0x") || startsWith(text, "0X"))
        text.remove_prefix(2);
    if (text.empty() || text.size() > 16)
        return std::nullopt;
    std::uint64_t value = 0;
    for (char c : text) {
        unsigned digit;
        if (c >= '0' && c <= '9')
            digit = static_cast<unsigned>(c - '0');
        else if (c >= 'a' && c <= 'f')
            digit = static_cast<unsigned>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            digit = static_cast<unsigned>(c - 'A' + 10);
        else
            return std::nullopt;
        value = (value << 4) | digit;
    }
    return value;
}

Availability availabilityFor(FsStatus status)
{
    switch (status) {
    case FsStatus::Ok: return Availability::Available;
    case FsStatus::NotFound: return Availability::Unsupported;
    case FsStatus::PermissionDenied: return Availability::PermissionDenied;
    case FsStatus::IoError: return Availability::Unavailable;
    case FsStatus::TooLarge: return Availability::InvalidData;
    }
    return Availability::Unavailable;
}

namespace {
CollectionResult fromRead(const FileRead& read, const std::string& source)
{
    CollectionResult result;
    result.availability = availabilityFor(read.status);
    result.source = source;
    result.timestamp = std::chrono::system_clock::now();
    if (read.status != FsStatus::Ok)
        result.diagnostic = source + ": " + (read.error.empty() ? "not found" : read.error);
    return result;
}
}  // namespace

CollectionResult readText(const FileSystem& fs, const std::string& path)
{
    const std::string source = "file:" + path;
    const FileRead read = fs.read(path);
    CollectionResult result = fromRead(read, source);
    if (!result.ok())
        return result;
    const std::string_view text = trim(read.content);
    if (text.empty())
        return result.failed(Availability::InvalidData, "empty");
    result.value = std::string(text);
    return result;
}

CollectionResult readKeyValue(const FileSystem& fs, const std::string& path,
                              const std::string& key, const std::string& separator)
{
    const std::string source = "file:" + path + "#" + key;
    const FileRead read = fs.read(path);
    CollectionResult result = fromRead(read, source);
    if (!result.ok())
        return result;

    for (const auto& line : splitLines(read.content)) {
        std::string_view lineKey;
        std::string_view value;
        if (separator == " ") {
            const std::string_view trimmed = trim(line);
            const std::size_t space = trimmed.find_first_of(" \t");
            if (space == std::string_view::npos)
                continue;
            lineKey = trimmed.substr(0, space);
            value = trimmed.substr(space + 1);
        } else {
            const std::size_t at = line.find(separator);
            if (at == std::string::npos)
                continue;
            lineKey = std::string_view(line).substr(0, at);
            value = std::string_view(line).substr(at + separator.size());
        }
        if (trim(lineKey) == key) {
            value = trim(value);
            if (value.empty())
                return result.failed(Availability::InvalidData, "key " + key + " has no value");
            result.value = std::string(value);
            return result;
        }
    }
    // The file exists but the kernel does not report this key: not supported.
    return result.failed(Availability::Unsupported, "key " + key + " not present");
}

CollectionResult readField(const FileSystem& fs, const std::string& path, std::size_t index)
{
    const std::string source = "file:" + path + "[" + std::to_string(index) + "]";
    const FileRead read = fs.read(path);
    CollectionResult result = fromRead(read, source);
    if (!result.ok())
        return result;
    const auto fields = splitWhitespace(read.content);
    if (index >= fields.size())
        return result.failed(Availability::InvalidData,
                             "only " + std::to_string(fields.size()) + " fields");
    result.value = fields[index];
    return result;
}

CollectionResult readCommand(CommandRunner& commands, const std::string& name,
                             const std::vector<std::string>& args)
{
    std::string source = "command:" + name;
    for (const auto& arg : args)
        source += " " + arg;
    const CommandOutput output = commands.run(name, args);

    CollectionResult result;
    result.source = source;
    result.timestamp = std::chrono::system_clock::now();
    switch (output.status) {
    case CommandStatus::Ok: {
        const std::string_view text = trim(output.output);
        if (text.empty())
            return result.failed(Availability::InvalidData, "empty output");
        result.availability = Availability::Available;
        result.value = std::string(text);
        return result;
    }
    case CommandStatus::NotFound:
    case CommandStatus::NotAllowed:
        return result.failed(Availability::Unsupported, output.error);
    case CommandStatus::TooLarge:
        return result.failed(Availability::InvalidData, output.error);
    case CommandStatus::Failed:
    case CommandStatus::TimedOut:
        return result.failed(Availability::Unavailable, output.error);
    }
    return result.failed(Availability::Unavailable, output.error);
}

std::vector<std::string> listDirectory(const FileSystem& fs, const std::string& path,
                                       const std::string& prefix)
{
    std::vector<std::string> names;
    if (const auto entries = fs.list(path)) {
        for (const auto& name : *entries)
            if (prefix.empty() || startsWith(name, prefix))
                names.push_back(name);
    }
    return names;
}

std::optional<std::vector<unsigned>> parseCpuList(std::string_view text)
{
    std::vector<unsigned> cpus;
    text = trim(text);
    if (text.empty())
        return cpus;
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t comma = text.find(',', start);
        if (comma == std::string_view::npos)
            comma = text.size();
        const std::string_view part = text.substr(start, comma - start);
        const std::size_t dash = part.find('-');
        const auto first = parseU64(part.substr(0, dash));
        const auto last = dash == std::string_view::npos ? first : parseU64(part.substr(dash + 1));
        if (!first || !last || *last < *first || *last > 65535)
            return std::nullopt;
        for (std::uint64_t cpu = *first; cpu <= *last; ++cpu)
            cpus.push_back(static_cast<unsigned>(cpu));
        start = comma + 1;
    }
    return cpus;
}

}  // namespace hwtel
