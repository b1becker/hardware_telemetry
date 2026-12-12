#pragma once

// Deliberately tiny test harness so the project needs no test dependency.
//
//   TEST(name) { CHECK(cond); CHECK_EQ(actual, expected); }
//
// Each test binary runs every registered test; a filter substring may be
// passed as the first argument.  Exit status is non-zero on any failure.

#include <cstdlib>
#include <functional>
#include <iostream>
#include <sstream>
#include <type_traits>
#include <string>
#include <vector>

namespace testing {

struct TestCase {
    const char* name;
    std::function<void()> body;
};

inline std::vector<TestCase>& registry()
{
    static std::vector<TestCase> tests;
    return tests;
}

inline int& failures()
{
    static int count = 0;
    return count;
}

struct Registrar {
    Registrar(const char* name, std::function<void()> body) { registry().push_back({name, std::move(body)}); }
};

template <typename T>
std::string show(const T& value)
{
    if constexpr (std::is_enum_v<T>) {
        return toString(value);  // found by argument-dependent lookup
    } else {
        std::ostringstream out;
        out << value;
        return out.str();
    }
}
inline std::string show(const std::string& value) { return '"' + value + '"'; }
inline std::string show(const char* value) { return '"' + std::string(value) + '"'; }
inline std::string show(bool value) { return value ? "true" : "false"; }

inline void fail(const char* file, int line, const std::string& message)
{
    ++failures();
    std::cerr << "  " << file << ":" << line << ": " << message << "\n";
}

inline int runAll(int argc, char** argv)
{
    const std::string filter = argc > 1 ? argv[1] : "";
    int run = 0;
    int failedTests = 0;
    for (const auto& test : registry()) {
        if (!filter.empty() && std::string(test.name).find(filter) == std::string::npos)
            continue;
        const int before = failures();
        try {
            test.body();
        } catch (const std::exception& error) {
            fail(__FILE__, __LINE__, std::string("uncaught exception: ") + error.what());
        }
        ++run;
        if (failures() != before) {
            ++failedTests;
            std::cerr << "[FAIL] " << test.name << "\n";
        } else {
            std::cout << "[ OK ] " << test.name << "\n";
        }
    }
    std::cout << run - failedTests << "/" << run << " tests passed\n";
    return failedTests == 0 && run > 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}

}  // namespace testing

#define TEST_CONCAT2(a, b) a##b
#define TEST_CONCAT(a, b) TEST_CONCAT2(a, b)
#define TEST(name)                                                                     \
    static void TEST_CONCAT(test_, name)();                                            \
    static ::testing::Registrar TEST_CONCAT(registrar_, name)(#name, TEST_CONCAT(test_, name)); \
    static void TEST_CONCAT(test_, name)()

#define CHECK(condition)                                                               \
    do {                                                                               \
        if (!(condition))                                                              \
            ::testing::fail(__FILE__, __LINE__, "CHECK(" #condition ") failed");       \
    } while (0)

#define CHECK_EQ(actual, expected)                                                     \
    do {                                                                               \
        const auto actual_ = (actual);                                                \
        const auto expected_ = (expected);                                            \
        if (!(actual_ == expected_))                                                   \
            ::testing::fail(__FILE__, __LINE__,                                        \
                            std::string(#actual " == " #expected ": got ") +           \
                                ::testing::show(actual_) + ", expected " +             \
                                ::testing::show(expected_));                           \
    } while (0)

#define TEST_MAIN()                                                                    \
    int main(int argc, char** argv) { return ::testing::runAll(argc, argv); }
