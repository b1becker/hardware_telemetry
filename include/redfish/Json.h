#pragma once

// Minimal ordered JSON value for building Redfish responses.
//
// Crow's wvalue stores objects in an unordered_map, so key order changes from
// run to run and an empty list is easy to serialize as null.  This type keeps
// insertion order (stable, diff-able output) and makes null, empty arrays and
// integer-vs-number explicit.

#include <cstdint>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace hwtel {

class Json {
public:
    using Array = std::vector<Json>;
    using Object = std::vector<std::pair<std::string, Json>>;

    Json() : value_(nullptr) {}
    Json(std::nullptr_t) : value_(nullptr) {}
    Json(bool v) : value_(v) {}
    Json(int v) : value_(static_cast<std::int64_t>(v)) {}
    Json(std::int64_t v) : value_(v) {}
    Json(std::uint64_t v) : value_(v) {}
    Json(double v) : value_(v) {}
    Json(const char* v) : value_(std::string(v)) {}
    Json(std::string v) : value_(std::move(v)) {}
    Json(Array v) : value_(std::move(v)) {}

    static Json object() { Json j; j.value_ = Object{}; return j; }
    static Json array() { Json j; j.value_ = Array{}; return j; }

    bool isNull() const { return std::holds_alternative<std::nullptr_t>(value_); }
    bool isObject() const { return std::holds_alternative<Object>(value_); }
    bool isArray() const { return std::holds_alternative<Array>(value_); }

    // Object access; converts a null value into an empty object first.
    Json& operator[](const std::string& key);
    const Json* find(const std::string& key) const;
    bool contains(const std::string& key) const { return find(key) != nullptr; }
    void erase(const std::string& key);

    // Set a value at a dotted path ("Thresholds.UpperCaution.Reading"),
    // creating intermediate objects.
    void setPath(const std::string& dottedPath, Json value);

    // Array append; converts a null value into an empty array first.
    void push_back(Json value);
    std::size_t size() const;

    const Object* asObject() const { return std::get_if<Object>(&value_); }
    const Array* asArray() const { return std::get_if<Array>(&value_); }
    const std::string* asString() const { return std::get_if<std::string>(&value_); }

    std::string dump() const;

private:
    void dumpTo(std::string& out) const;

    std::variant<std::nullptr_t, bool, std::int64_t, std::uint64_t, double, std::string, Array, Object> value_;
};

std::string escapeJsonString(const std::string& text);

}  // namespace hwtel
