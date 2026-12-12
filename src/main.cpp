// hardware-telemetry: Redfish telemetry service.
//
// This file is HTTP glue only.  Every resource, URI and property comes from
// config/resources.json and config/telemetry.json through ResourceService.

#include "app/Configuration.h"
#include "discovery/Discovery.h"
#include "platform/CommandRunner.h"
#include "platform/FileSystem.h"
#include "platform/Log.h"
#include "platform/Readers.h"
#include "redfish/ResourceService.h"
#include "telemetry/TelemetryRegistry.h"

#include "crow.h"

#include <sys/utsname.h>

#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <string>

using namespace hwtel;

namespace {

struct Options {
    unsigned port = 18080;
    std::string bind = "0.0.0.0";
    std::string root;       // fixture root; empty = the real host
    std::string configDir;  // empty = search path
    bool validateOnly = false;
    std::string logLevel = "info";
    std::string tlsCert;
    std::string tlsKey;
    unsigned threads = 4;
};

void usage(std::ostream& out)
{
    out << "usage: hardware-telemetry [options]\n"
           "  --port N            listen port (default 18080)\n"
           "  --bind ADDR         listen address (default 0.0.0.0)\n"
           "  --config-dir DIR    directory holding resources.json and telemetry.json\n"
           "  --root DIR          read hardware from a fixture tree instead of /\n"
           "  --validate-config   load and validate the configuration, then exit\n"
           "  --log-level LEVEL   debug | info | warning | error (default info)\n"
           "  --threads N         HTTP worker threads (default 4)\n"
           "  --tls-cert FILE     serve HTTPS with this PEM certificate chain\n"
           "  --tls-key FILE      private key for --tls-cert\n";
}

bool parseOptions(int argc, char** argv, Options& options)
{
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto value = [&](std::string& out) {
            if (i + 1 >= argc) {
                std::cerr << arg << " requires a value\n";
                return false;
            }
            out = argv[++i];
            return true;
        };
        auto number = [&](unsigned& out, unsigned low, unsigned high) {
            std::string text;
            if (!value(text))
                return false;
            const auto parsed = parseU64(text);
            if (!parsed || *parsed < low || *parsed > high) {
                std::cerr << arg << ": invalid value " << text << "\n";
                return false;
            }
            out = static_cast<unsigned>(*parsed);
            return true;
        };
        if (arg == "--port") { if (!number(options.port, 1, 65535)) return false; }
        else if (arg == "--threads") { if (!number(options.threads, 1, 64)) return false; }
        else if (arg == "--bind") { if (!value(options.bind)) return false; }
        else if (arg == "--root") { if (!value(options.root)) return false; }
        else if (arg == "--config-dir") { if (!value(options.configDir)) return false; }
        else if (arg == "--log-level") { if (!value(options.logLevel)) return false; }
        else if (arg == "--tls-cert") { if (!value(options.tlsCert)) return false; }
        else if (arg == "--tls-key") { if (!value(options.tlsKey)) return false; }
        else if (arg == "--validate-config") options.validateOnly = true;
        else if (arg == "--help" || arg == "-h") { usage(std::cout); std::exit(0); }
        else {
            std::cerr << "unknown option " << arg << "\n";
            usage(std::cerr);
            return false;
        }
    }
    return true;
}

std::optional<std::string> hostMachine()
{
    struct utsname name {};
    if (uname(&name) != 0 || name.machine[0] == '\0')
        return std::nullopt;
    return std::string(name.machine);
}

void applyResult(const HttpResult& result, crow::response& res)
{
    res.code = result.status;
    res.set_header("OData-Version", "4.0");
    res.set_header("Cache-Control", "no-cache");
    for (const auto& header : result.headers)
        res.set_header(header.first, header.second);
    if (result.status == 301) {
        res.body.clear();
        return;
    }
    res.set_header("Content-Type", "application/json; charset=utf-8");
    res.body = result.body.dump();
}

bool hasODataQuery(const crow::request& req)
{
    for (const auto& key : req.url_params.keys())
        if (!key.empty() && key[0] == '$')
            return true;
    return false;
}

}  // namespace

int main(int argc, char** argv)
{
    Options options;
    if (!parseOptions(argc, argv, options))
        return 2;

    log::Level level;
    if (!log::parseLevel(options.logLevel, level)) {
        std::cerr << "invalid --log-level " << options.logLevel << "\n";
        return 2;
    }
    log::setLevel(level);

    const auto configDir = findConfigDirectory(options.configDir);
    if (!configDir) {
        log::error("no configuration directory found; searched:");
        for (const auto& dir : configSearchPath(options.configDir))
            log::error("  " + dir);
        return 1;
    }

    RegistryDiagnostics diagnostics;
    const auto config = loadConfiguration(*configDir, DiscoveryRegistry::builtin().names(), diagnostics);
    for (const auto& warning : diagnostics.warnings)
        log::warning("config: " + warning);
    for (const auto& problem : diagnostics.errors)
        log::error("config: " + problem);
    if (!config) {
        log::error("configuration in " + *configDir + " is invalid");
        return 1;
    }
    std::size_t propertyCount = 0;
    for (const auto& type : config->telemetry.resourceTypes())
        propertyCount += config->telemetry.properties(type).size();
    log::info("configuration: " + *configDir + " (" + std::to_string(propertyCount) + " telemetry properties)");
    if (options.validateOnly) {
        std::cout << "configuration valid: " << *configDir << "\n";
        return 0;
    }

    // Platform: the real host, or a recorded fixture tree (--root).
    const bool fixture = !options.root.empty();
    RootedFileSystem fs(fixture ? options.root : "/");
    std::unique_ptr<CommandRunner> runner;
    if (fixture)
        runner = std::make_unique<FixtureCommandRunner>(fs, defaultCommandAllowlist());
    else
        runner = std::make_unique<ProcessCommandRunner>(defaultCommandAllowlist());
    CachingCommandRunner commands(*runner, std::chrono::milliseconds(2000));
    Platform platform{fs, commands,
                      [&]() -> std::optional<std::string> {
                          if (!fixture)
                              return hostMachine();
                          const auto r = readText(fs, "/.fixture/uname_machine");
                          if (!r.ok())
                              return std::nullopt;
                          return std::get<std::string>(r.value);
                      },
                      [] { return std::chrono::system_clock::now(); }};
    if (fixture)
        log::info("fixture mode: reading hardware from " + options.root);

    ResourceService service(*config, platform);
    log::info("discovered " + std::to_string(service.tree()->size()) + " URIs");

    crow::SimpleApp app;
    app.loglevel(level == log::Level::Debug ? crow::LogLevel::Info : crow::LogLevel::Warning);

    // Every path and method is routed to one handler.  Crow's catchall is not
    // used for 404/405: in Crow v1.2.1 a catchall response is completed twice
    // (once while the URL is parsed, again in handle()) and the second pass
    // truncates the response on the wire.
    auto handle = [&service](const crow::request& req, crow::response& res) {
        const bool readOnly = req.method == crow::HTTPMethod::Get || req.method == crow::HTTPMethod::Head;
        if (readOnly && hasODataQuery(req)) {
            applyResult(ResourceService::error(501, "QueryNotSupported",
                                               "Querying is not supported by the implementation."),
                        res);
        } else {
            HttpResult result = service.get(req.url);
            if (!readOnly && result.status != 404) {
                const std::string method = crow::method_name(req.method);
                result = ResourceService::error(405, "ActionNotSupported",
                                                "The action " + method + " is not supported by the resource.",
                                                {method});
                result.headers.emplace_back("Allow", "GET, HEAD");
            }
            applyResult(result, res);
        }
        res.end();
    };

#define HWTEL_METHODS                                                                                        \
    crow::HTTPMethod::Get, crow::HTTPMethod::Post, crow::HTTPMethod::Put, crow::HTTPMethod::Patch,          \
        crow::HTTPMethod::Delete
    CROW_ROUTE(app, "/").methods(HWTEL_METHODS)([&](const crow::request& req, crow::response& res) {
        handle(req, res);
    });
    CROW_ROUTE(app, "/<path>")
        .methods(HWTEL_METHODS)([&](const crow::request& req, crow::response& res, const std::string&) {
            handle(req, res);
        });
#undef HWTEL_METHODS

    if (!options.tlsCert.empty() || !options.tlsKey.empty()) {
#ifdef CROW_ENABLE_SSL
        if (options.tlsCert.empty() || options.tlsKey.empty()) {
            log::error("--tls-cert and --tls-key must be given together");
            return 2;
        }
        app.ssl_file(options.tlsCert, options.tlsKey);
        log::info("HTTPS enabled");
#else
        log::error("this build has no TLS support; reconfigure with -DHWTEL_ENABLE_TLS=ON");
        return 2;
#endif
    }

    log::info("listening on " + options.bind + ":" + std::to_string(options.port));
    app.bindaddr(options.bind).port(static_cast<std::uint16_t>(options.port)).concurrency(options.threads).run();
    return 0;
}
