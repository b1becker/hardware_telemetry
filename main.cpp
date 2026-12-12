#include "crow.h"
#include "collectors/SysInfoCollector.h"
#include "collectors/ProcessorCollector.h"
#include "collectors/ChassisCollector.h"
#include <ctime>

#include <iostream>
#include <utility>
#include <algorithm>
#include <string>
#include <vector>

// Convert collected system information into a Redfish ComputerSystem
std::string formatTimestamp(long long timestamp)
{
    std::time_t time = static_cast<std::time_t>(timestamp);
    std::tm utc{};
    char buffer[32]{};

    if (!gmtime_r(&time, &utc) ||
        !std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &utc))
        return {};

    return buffer;
}

crow::json::wvalue handleRequest(const SystemInfo& info)
{
    crow::json::wvalue response;

    // Redfish resource metadata
    response["@odata.type"] = "#ComputerSystem.v1_20_0.ComputerSystem";
    response["@odata.id"] = "/redfish/v1/Systems/1";

    response["Id"] = "1";
    response["Name"] = "Edge System";

    if (info.uuid)
        response["UUID"] = *info.uuid;

    // response["Manufacturer"] = info.manufacturer;
    // response["Model"] = info.model;
    // response["SerialNumber"] = info.serialNumber;

    if (info.manufacturer)
        response["Manufacturer"] = *info.manufacturer;

    if (info.model)
        response["Model"] = *info.model;

    if (info.serialNumber)
        response["SerialNumber"] = *info.serialNumber;

    if (info.bootTime) {
        auto timestamp = formatTimestamp(*info.bootTime);
        if (!timestamp.empty())
            response["LastResetTime"] = timestamp;
    }

    response["SystemType"] = "Physical";
    response["Status"]["State"] = "Enabled";

    response["Processors"]["@odata.id"] =
        "/redfish/v1/Systems/1/Processors";

    response["Links"]["Chassis"][0]["@odata.id"] =
        "/redfish/v1/Chassis/1";

    response["HostName"] = info.hostname;

    if (info.biosVersion)
        response["BiosVersion"] = *info.biosVersion;

    // Memory summary
    if (info.totalMemoryGiB)
    {
        crow::json::wvalue memory;

        memory["TotalSystemMemoryGiB"] = *info.totalMemoryGiB;

        response["MemorySummary"] = std::move(memory);
    }

    return response;
}

// Convert an individual ProcessorInfo into a Redfish Processor
crow::json::wvalue handleProcessorRequest(
    const ProcessorInfo& info)
{
    crow::json::wvalue response;

    const std::string processorPath =
        "/redfish/v1/Systems/1/Processors/" + info.id;

    // Redfish resource metadata
    response["@odata.type"] = "#Processor.v1_XX_0.Processor";
    response["@odata.id"] = processorPath;

    response["Id"] = info.id;
    response["Name"] = "CPU " + info.id;
    response["ProcessorType"] = "CPU";

    // Processor frequency properties
    if (info.maxSpeedMHz)
        response["MaxSpeedMHz"] = *info.maxSpeedMHz;

    if (info.operatingSpeedMHz)
        response["OperatingSpeedMHz"] = *info.operatingSpeedMHz;

    return response;
}

// Convert collected processors into a Redfish ProcessorCollection
crow::json::wvalue handleProcessorCollection(
    const std::vector<ProcessorInfo>& processors)
{
    crow::json::wvalue response;

    response["@odata.type"] =
        "#ProcessorCollection.ProcessorCollection";

    response["@odata.id"] =
        "/redfish/v1/Systems/1/Processors";

    response["Name"] = "Processor Collection";

    response["Members@odata.count"] =
        processors.size();

    crow::json::wvalue members;

    for (std::size_t i = 0; i < processors.size(); ++i)
    {
        crow::json::wvalue member;

        member["@odata.id"] =
            "/redfish/v1/Systems/1/Processors/"
            + processors[i].id;

        members[i] = std::move(member);
    }

    response["Members"] = std::move(members);

    return response;
}

crow::json::wvalue handleSystemCollection()
{
    crow::json::wvalue response;

    response["@odata.type"] =
        "#ComputerSystemCollection.ComputerSystemCollection";
    response["@odata.id"] = "/redfish/v1/Systems";
    response["Name"] = "Computer System Collection";
    response["Members@odata.count"] = 1;
    response["Members"][0]["@odata.id"] = "/redfish/v1/Systems/1";

    return response;
}

crow::json::wvalue handleChassisRequest(const ChassisInfo& info)
{
    crow::json::wvalue response;

    response["@odata.type"] = "#Chassis.v1_25_1.Chassis";
    response["@odata.id"] = "/redfish/v1/Chassis/" + info.id;
    response["Id"] = info.id;
    response["Name"] = "Edge Device Chassis";
    response["ChassisType"] = info.chassisType;

    if (info.manufacturer)
        response["Manufacturer"] = *info.manufacturer;

    if (info.model)
        response["Model"] = *info.model;

    if (info.serialNumber)
        response["SerialNumber"] = *info.serialNumber;

    response["Status"]["State"] = "Enabled";

    response["Links"]["ComputerSystems"][0]["@odata.id"] =
        "/redfish/v1/Systems/1";

    return response;
}

crow::json::wvalue handleChassisCollection()
{
    crow::json::wvalue response;

    response["@odata.type"] = "#ChassisCollection.ChassisCollection";
    response["@odata.id"] = "/redfish/v1/Chassis";
    response["Name"] = "Chassis Collection";
    response["Members@odata.count"] = 1;
    response["Members"][0]["@odata.id"] = "/redfish/v1/Chassis/1";

    return response;
}

int main()
{
    crow::SimpleApp app;

    // Initialize Linux telemetry collectors
    LinuxSysInfoCollector sysInfoCollector;
    LinuxProcessorCollector processorCollector;
    LinuxChassisCollector chassisCollector;

    // Systems collection
    CROW_ROUTE(app, "/redfish/v1/Systems")
    ([]() {
        return handleSystemCollection();
    });

    // Chassis collection
    CROW_ROUTE(app, "/redfish/v1/Chassis")
    ([]() {
        return handleChassisCollection();
    });

    // Individual chassis
    CROW_ROUTE(app, "/redfish/v1/Chassis/1")
    ([&chassisCollector]() {
        return handleChassisRequest(chassisCollector.collect());
    });

    // System endpoint
    CROW_ROUTE(app, "/redfish/v1/Systems/1")
    ([&sysInfoCollector]()
    {
        std::cout << "Received system telemetry request"
                  << std::endl;

        SystemInfo info = sysInfoCollector.collect();

        return handleRequest(info);
    });

    // General Processor collection endpoint
    CROW_ROUTE(app, "/redfish/v1/Systems/1/Processors")
    ([&processorCollector]()
    {
        std::cout << "Received processor collection request"
                  << std::endl;

        std::vector<ProcessorInfo> processors =
            processorCollector.collect();

        return handleProcessorCollection(processors);
    });

    // Individual processor endpoint
    CROW_ROUTE(app, "/redfish/v1/Systems/1/Processors/<string>")
    ([&processorCollector](const std::string& processorId)
    {
        std::cout << "Received processor request for CPU "
                  << processorId << std::endl;

        std::vector<ProcessorInfo> processors =
            processorCollector.collect();

        auto it = std::find_if(
            processors.begin(),
            processors.end(),
            [&processorId](const ProcessorInfo& processor)
            {
                return processor.id == processorId;
            }
        );

        if (it == processors.end())
        {
            crow::json::wvalue error;

            error["error"] = "Processor not found";

            return crow::response(
                404,
                error
            );
        }

        return crow::response(
            handleProcessorRequest(*it)
        );
    });

    // Startup prints
    std::cout << " HardwareTelemetry Daemon Starting\n";

    std::cout << "Listening address: 0.0.0.0\n";
    std::cout << "Listening port: 18080\n";

    // Start HTTP server
    app.port(18080).multithreaded().run();

    std::cout << "HardwareTelemetry daemon stopped.\n";

    return 0;
}
