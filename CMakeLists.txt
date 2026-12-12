cmake_minimum_required(VERSION 3.16)

project(HardwareTelemetry LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(HWTEL_BUILD_TESTS "Build unit and integration tests" ON)
# HTTPS needs OpenSSL (Crow's TLS support is built on it).  AUTO enables it
# when OpenSSL development files are installed (libssl-dev).
set(HWTEL_ENABLE_TLS AUTO CACHE STRING "Build HTTPS support: AUTO, ON or OFF")
set_property(CACHE HWTEL_ENABLE_TLS PROPERTY STRINGS AUTO ON OFF)
if(HWTEL_ENABLE_TLS STREQUAL "ON")
    find_package(OpenSSL REQUIRED)
elseif(HWTEL_ENABLE_TLS STREQUAL "AUTO")
    find_package(OpenSSL QUIET)
endif()
if(NOT HWTEL_ENABLE_TLS STREQUAL "OFF" AND OpenSSL_FOUND)
    set(CROW_FEATURES ssl)
    message(STATUS "hardware-telemetry: HTTPS support enabled (OpenSSL ${OPENSSL_VERSION})")
else()
    message(STATUS "hardware-telemetry: HTTPS support disabled")
endif()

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
# Treat Crow's headers as system headers so -Wall -Wextra reports our code only.
get_target_property(CROW_INCLUDES Crow INTERFACE_INCLUDE_DIRECTORIES)
set_target_properties(Crow PROPERTIES INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${CROW_INCLUDES}")

find_package(Threads REQUIRED)

# ---------------------------------------------------------------------------
# Core library: everything except the HTTP server glue, so tests can link it.
add_library(hwtel_core STATIC
    src/platform/FileSystem.cpp
    src/platform/CommandRunner.cpp
    src/platform/Readers.cpp
    src/telemetry/CollectionResult.cpp
    src/telemetry/Transforms.cpp
    src/telemetry/TelemetryRegistry.cpp
    src/telemetry/TelemetryEngine.cpp
    src/telemetry/Functions.cpp
    src/redfish/Json.cpp
    src/redfish/ResourceRegistry.cpp
    src/telemetry/Health.cpp
    src/platform/Log.cpp
    src/redfish/ResourceService.cpp
    src/discovery/Discovery.cpp
    src/app/Configuration.cpp
)
target_include_directories(hwtel_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(hwtel_core PUBLIC Crow::Crow Threads::Threads)
# Last-resort config location for running straight from a source checkout.
target_compile_definitions(hwtel_core PRIVATE HWTEL_SOURCE_CONFIG_DIR="${CMAKE_CURRENT_SOURCE_DIR}/config")
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(hwtel_core PRIVATE -Wall -Wextra)
endif()

add_executable(hardware-telemetry src/main.cpp)
target_link_libraries(hardware-telemetry PRIVATE hwtel_core)

# ---------------------------------------------------------------------------
if(HWTEL_BUILD_TESTS)
    enable_testing()

    foreach(test_name platform transforms registry service)
        add_executable(test_${test_name} tests/unit/test_${test_name}.cpp)
        target_link_libraries(test_${test_name} PRIVATE hwtel_core)
        target_include_directories(test_${test_name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit)
        target_compile_definitions(test_${test_name} PRIVATE HWTEL_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
        add_test(NAME unit.${test_name} COMMAND test_${test_name})
    endforeach()

    # HTTP-level tests: start the daemon on a free port against each fixture.
    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_FOUND)
        foreach(fixture raspberry_pi intel_nuc)
            add_test(NAME integration.${fixture}
                     COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/run_integration.py
                             --binary $<TARGET_FILE:hardware-telemetry>
                             --root ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/${fixture}
                             --config-dir ${CMAKE_CURRENT_SOURCE_DIR}/config)
            # Every served response vs. the pinned DMTF schemas (skipped without them).
            add_test(NAME schema.responses.${fixture}
                     COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/schema/validate_responses.py
                             --binary $<TARGET_FILE:hardware-telemetry>
                             --root ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/${fixture}
                             --config-dir ${CMAKE_CURRENT_SOURCE_DIR}/config
                             --schemas ${CMAKE_CURRENT_SOURCE_DIR}/tests/schema/dsp8010/json-schema)
            set_tests_properties(schema.responses.${fixture} PROPERTIES SKIP_RETURN_CODE 77)
        endforeach()
        # HTTPS with a throw-away self-signed certificate (skipped without TLS
        # support or the openssl CLI).
        add_test(NAME integration.tls
                 COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/tls_smoke.py
                         --binary $<TARGET_FILE:hardware-telemetry>
                         --root ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/raspberry_pi
                         --config-dir ${CMAKE_CURRENT_SOURCE_DIR}/config)
        set_tests_properties(integration.tls PROPERTIES SKIP_RETURN_CODE 77)
        # Registry vs. DMTF schemas; skipped (exit 77) until
        # tests/schema/fetch_schemas.sh has downloaded the pinned bundle.
        add_test(NAME schema.registry
                 COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/schema/check_registry.py
                         ${CMAKE_CURRENT_SOURCE_DIR}/config ${CMAKE_CURRENT_SOURCE_DIR}/tests/schema/dsp8010/json-schema)
        set_tests_properties(schema.registry PROPERTIES SKIP_RETURN_CODE 77)
    endif()
endif()
