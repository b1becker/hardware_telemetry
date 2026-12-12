cmake_minimum_required(VERSION 3.16)

project(HardwareTelemetry LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(HWTEL_BUILD_TESTS "Build unit and integration tests" ON)

# ---------------------------------------------------------------------------
# Crow (HTTP + JSON parsing), pinned.  Requires asio headers (libasio-dev).
# To build offline, point FETCHCONTENT_SOURCE_DIR_CROW at a local checkout.
include(FetchContent)
FetchContent_Declare(
    Crow
    GIT_REPOSITORY https://github.com/CrowCpp/Crow.git
    GIT_TAG v1.2.1
)
FetchContent_MakeAvailable(Crow)

find_package(Threads REQUIRED)

# ---------------------------------------------------------------------------
# Core library: everything except the HTTP server glue, so tests can link it.
add_library(hwtel_core STATIC
    src/platform/FileSystem.cpp
    src/platform/CommandRunner.cpp
    src/platform/Readers.cpp
    src/telemetry/CollectionResult.cpp
    src/telemetry/Transforms.cpp
    src/redfish/Json.cpp
    # Legacy collectors, still used by main.cpp until the registry migration.
    src/collectors/SysInfoCollector.cpp
    src/collectors/ProcessorCollector.cpp
    src/collectors/ChassisCollector.cpp
)
target_include_directories(hwtel_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(hwtel_core PUBLIC Crow::Crow Threads::Threads)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(hwtel_core PRIVATE -Wall -Wextra)
endif()

add_executable(hardware-telemetry main.cpp)
target_link_libraries(hardware-telemetry PRIVATE hwtel_core)

# ---------------------------------------------------------------------------
if(HWTEL_BUILD_TESTS)
    enable_testing()

    foreach(test_name platform transforms)
        add_executable(test_${test_name} tests/unit/test_${test_name}.cpp)
        target_link_libraries(test_${test_name} PRIVATE hwtel_core)
        target_include_directories(test_${test_name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit)
        add_test(NAME unit.${test_name} COMMAND test_${test_name})
    endforeach()
endif()
