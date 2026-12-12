#include "telemetry/TelemetryEngine.h"

#include <algorithm>

namespace hwtel {

void FunctionRegistry::add(const std::string& name, CollectionFunction fn)
{
    functions_[name] = std::move(fn);
}

const CollectionFunction* FunctionRegistry::find(const std::string& name) const
{
    const auto it = functions_.find(name);
    return it == functions_.end() ? nullptr : &it->second;
}

std::set<std::string> FunctionRegistry::names() const
{
    std::set<std::string> out;
    for (const auto& entry : functions_)
        out.insert(entry.first);
    return out;
}

TelemetryEngine::TelemetryEngine(const TelemetryRegistry& registry, const Platform& platform,
                                 const FunctionRegistry& functions, const TransformRegistry& transforms)
    : registry_(registry), platform_(platform), functions_(functions), transforms_(transforms)
{
}

std::optional<std::string> TelemetryEngine::expand(const std::string& text, const ResourceContext& context)
{
    std::string out;
    std::size_t pos = 0;
    while (pos < text.size()) {
        const std::size_t open = text.find('{', pos);
        if (open == std::string::npos) {
            out += text.substr(pos);
            break;
        }
        const std::size_t close = text.find('}', open);
        if (close == std::string::npos)
            return std::nullopt;
        out += text.substr(pos, open - pos);
        const auto var = context.vars.find(text.substr(open + 1, close - open - 1));
        if (var == context.vars.end() || var->second.empty())
            return std::nullopt;
        // A discovered name must never let a path escape its directory.
        if (var->second.find('/') != std::string::npos || var->second == ".." || var->second == ".") {
            if (!startsWith(var->second, "/"))
                return std::nullopt;
        }
        out += var->second;
        pos = close + 1;
    }
    return out;
}

bool TelemetryEngine::conditionsHold(const SourceCondition& when, const ResourceContext& context) const
{
    for (const auto& path : when.pathExists) {
        const auto expanded = expand(path, context);
        if (!expanded || !platform_.fs.exists(*expanded))
            return false;
    }
    for (const auto& path : when.pathMissing) {
        const auto expanded = expand(path, context);
        if (!expanded || platform_.fs.exists(*expanded))
            return false;
    }
    for (const auto& entry : when.contextEquals)
        if (context.var(entry.first) != entry.second)
            return false;
    return true;
}

CollectionResult TelemetryEngine::evaluateSource(const SourceDef& source, const PropertyDef& def,
                                                 const ResourceContext& context, Memo& memo) const
{
    const auto expandOrFail = [&](const std::string& text) -> std::optional<std::string> {
        return expand(text, context);
    };

    CollectionResult raw;
    switch (source.reader) {
    case ReaderKind::File:
    case ReaderKind::KeyValue:
    case ReaderKind::Field: {
        const auto path = expandOrFail(source.path);
        if (!path)  // discovery did not provide this variable for this instance
            return CollectionResult::unsupported("no value for " + source.path + " on " + context.key());
        if (path->empty() || path->front() != '/')
            return CollectionResult::invalid("expanded path is not absolute: " + *path);
        if (source.reader == ReaderKind::File)
            raw = readText(platform_.fs, *path);
        else if (source.reader == ReaderKind::KeyValue)
            raw = readKeyValue(platform_.fs, *path, source.key, source.separator);
        else
            raw = readField(platform_.fs, *path, source.index);
        break;
    }
    case ReaderKind::Command: {
        std::vector<std::string> args;
        for (const auto& arg : source.args) {
            const auto expanded = expandOrFail(arg);
            if (!expanded)
                return CollectionResult::unsupported("no value for argument " + arg + " on " + context.key());
            args.push_back(*expanded);
        }
        raw = readCommand(platform_.commands, source.command, args);
        break;
    }
    case ReaderKind::Function: {
        const CollectionFunction* fn = functions_.find(source.function);
        if (!fn)
            return CollectionResult::unsupported("function " + source.function + " is not implemented");
        FunctionCall call{platform_, context, source, *this,
                          [&](const std::string& path) -> CollectionResult {
                              const PropertyDef* sibling = registry_.find(context.type, path);
                              if (!sibling)
                                  return CollectionResult::unsupported("no property " + path);
                              return evaluate(*sibling, context, memo);
                          }};
        raw = (*fn)(call);
        if (raw.source.empty())
            raw.source = "function:" + source.function;
        break;
    }
    case ReaderKind::Constant:
        raw = CollectionResult::available(source.constant, "constant");
        break;
    case ReaderKind::Context: {
        const std::string value = context.var(source.key);
        raw = value.empty() ? CollectionResult::unsupported("no context variable " + source.key)
                            : CollectionResult::available(value, "context:" + source.key);
        break;
    }
    }
    if (raw.timestamp == std::chrono::system_clock::time_point{})
        raw.timestamp = platform_.now();
    if (!raw.ok())
        return raw;
    return checkType(def, transforms_.apply(source.transforms, std::move(raw)));
}

CollectionResult TelemetryEngine::checkType(const PropertyDef& def, CollectionResult result) const
{
    if (!result.ok())
        return result;
    const Value& v = result.value;
    bool ok = false;
    switch (def.type) {
    case ValueType::String:
    case ValueType::DateTime:
    case ValueType::Duration:
        ok = std::holds_alternative<std::string>(v);
        break;
    case ValueType::Enum:
        ok = std::holds_alternative<std::string>(v) &&
             std::find(def.enumValues.begin(), def.enumValues.end(), std::get<std::string>(v)) != def.enumValues.end();
        break;
    case ValueType::Integer:
        ok = std::holds_alternative<std::int64_t>(v) || std::holds_alternative<std::uint64_t>(v);
        break;
    case ValueType::Number:
        ok = std::holds_alternative<double>(v) || std::holds_alternative<std::int64_t>(v) ||
             std::holds_alternative<std::uint64_t>(v);
        break;
    case ValueType::Boolean:
        ok = std::holds_alternative<bool>(v);
        break;
    case ValueType::StringArray:
        ok = std::holds_alternative<StringList>(v);
        break;
    case ValueType::Object:
        ok = false;  // rejected at load time for implemented properties
        break;
    }
    if (ok)
        return result;
    return result.failed(Availability::InvalidData,
                         std::string("value ") + describe(v) + " is not a valid " + toString(def.type));
}

CollectionResult TelemetryEngine::evaluate(const PropertyDef& def, const ResourceContext& context, Memo& memo) const
{
    if (def.status != PropertyStatus::Implemented)
        return CollectionResult::unsupported("pending: not implemented");

    const auto memoHit = memo.find(def.path);
    if (memoHit != memo.end())
        return memoHit->second;
    // Guard against a function that asks for its own property.
    memo[def.path] = CollectionResult::invalid("recursive evaluation of " + def.path);

    // Refresh interval: 0 = keep forever once Available (static inventory),
    // N = reuse an Available value for N seconds.  Failures are never cached,
    // so a transient error is retried on the next request.
    const std::string cacheKey = context.key() + "#" + def.path;
    const auto interval = registry_.refreshIntervals().find(def.refresh);
    const unsigned ttl = interval == registry_.refreshIntervals().end() ? 0 : interval->second;
    const bool cacheable = interval != registry_.refreshIntervals().end();
    const auto now = std::chrono::steady_clock::now();
    if (cacheable) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto cached = cache_.find(cacheKey);
        if (cached != cache_.end() && (ttl == 0 || now - cached->second.fetched < std::chrono::seconds(ttl)))
            return memo[def.path] = cached->second.result;
    }

    CollectionResult best = CollectionResult::unsupported("no applicable source");
    for (const auto& source : def.sources) {
        if (!conditionsHold(source.when, context))
            continue;
        CollectionResult result = evaluateSource(source, def, context, memo);
        if (result.ok()) {
            std::lock_guard<std::mutex> lock(mutex_);
            everAvailable_.insert(cacheKey);
            if (cacheable)
                cache_[cacheKey] = CacheEntry{result, now};
            return memo[def.path] = result;
        }
        if (failureRank(result.availability) > failureRank(best.availability) || best.diagnostic.empty())
            best = result;
    }

    if (best.availability == Availability::Unsupported) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (everAvailable_.count(cacheKey))
            best = best.failed(Availability::Unavailable, "previously available, source now missing");
    }
    if (best.timestamp == std::chrono::system_clock::time_point{})
        best.timestamp = platform_.now();
    return memo[def.path] = best;
}

std::vector<PropertyResult> TelemetryEngine::collect(const ResourceContext& context) const
{
    std::vector<PropertyResult> results;
    Memo memo;
    for (const auto& def : registry_.properties(context.type)) {
        if (def.status != PropertyStatus::Implemented)
            continue;
        results.push_back(PropertyResult{&def, evaluate(def, context, memo)});
    }
    return results;
}

CollectionResult TelemetryEngine::collectProperty(const ResourceContext& context, const std::string& path) const
{
    const PropertyDef* def = registry_.find(context.type, path);
    if (!def)
        return CollectionResult::unsupported("no registry entry " + context.type + "." + path);
    Memo memo;
    return evaluate(*def, context, memo);
}

void TelemetryEngine::clearCache() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    cache_.clear();
}

}  // namespace hwtel
