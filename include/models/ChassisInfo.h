#pragma once

#include <optional>
#include <string>

struct ChassisInfo {
    std::string id = "1";
    std::optional<std::string> manufacturer;
    std::optional<std::string> model;
    std::optional<std::string> serialNumber;
    std::string chassisType = "Other";
};
