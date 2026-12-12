#include "redfish/Json.h"

#include <cmath>
#include <cstdio>

namespace hwtel {

Json& Json::operator[](const std::string& key)
{
    if (!isObject())
        value_ = Object{};
    auto& object = std::get<Object>(value_);
    for (auto& entry : object)
        if (entry.first == key)
            return entry.second;
    object.emplace_back(key, Json());
    return object.back().second;
}

const Json* Json::find(const std::string& key) const
{
    if (const auto* object = asObject())
        for (const auto& entry : *object)
            if (entry.first == key)
                return &entry.second;
    return nullptr;
}

void Json::erase(const std::string& key)
{
    if (auto* object = std::get_if<Object>(&value_))
        for (auto it = object->begin(); it != object->end(); ++it)
            if (it->first == key) {
                object->erase(it);
                return;
            }
}

void Json::setPath(const std::string& dottedPath, Json value)
{
    Json* node = this;
    std::size_t start = 0;
    for (;;) {
        const std::size_t dot = dottedPath.find('.', start);
        const std::string part = dottedPath.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        if (dot == std::string::npos) {
            (*node)[part] = std::move(value);
            return;
        }
        node = &(*node)[part];
        start = dot + 1;
    }
}

void Json::push_back(Json value)
{
    if (!isArray())
        value_ = Array{};
    std::get<Array>(value_).push_back(std::move(value));
}

std::size_t Json::size() const
{
    if (const auto* array = asArray())
        return array->size();
    if (const auto* object = asObject())
        return object->size();
    return 0;
}

std::string escapeJsonString(const std::string& text)
{
    std::string out;
    out.reserve(text.size() + 2);
    for (unsigned char c : text) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buffer[8];
                std::snprintf(buffer, sizeof(buffer), "\\u%04x", c);
                out += buffer;
            } else {
                out += static_cast<char>(c);
            }
        }
    }
    return out;
}

std::string Json::dump() const
{
    std::string out;
    dumpTo(out);
    return out;
}

void Json::dumpTo(std::string& out) const
{
    struct Visitor {
        std::string& out;
        void operator()(std::nullptr_t) const { out += "null"; }
        void operator()(bool v) const { out += v ? "true" : "false"; }
        void operator()(std::int64_t v) const { out += std::to_string(v); }
        void operator()(std::uint64_t v) const { out += std::to_string(v); }
        void operator()(double v) const
        {
            if (!std::isfinite(v)) {
                out += "null";  // JSON has no NaN/Infinity
                return;
            }
            char buffer[32];
            std::snprintf(buffer, sizeof(buffer), "%.15g", v);
            std::string text = buffer;
            // Keep the value recognisably a number with a fraction ("71.0").
            if (text.find_first_of(".eEn") == std::string::npos)
                text += ".0";
            out += text;
        }
        void operator()(const std::string& v) const
        {
            out += '"';
            out += escapeJsonString(v);
            out += '"';
        }
        void operator()(const Array& v) const
        {
            out += '[';
            for (std::size_t i = 0; i < v.size(); ++i) {
                if (i)
                    out += ',';
                v[i].dumpTo(out);
            }
            out += ']';
        }
        void operator()(const Object& v) const
        {
            out += '{';
            for (std::size_t i = 0; i < v.size(); ++i) {
                if (i)
                    out += ',';
                out += '"';
                out += escapeJsonString(v[i].first);
                out += "\":";
                v[i].second.dumpTo(out);
            }
            out += '}';
        }
    };
    std::visit(Visitor{out}, value_);
}

}  // namespace hwtel
