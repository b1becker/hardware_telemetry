#include "collectors/ChassisCollector.h"

#include <fstream>
#include <string>

std::optional<std::string>
LinuxChassisCollector::readFile(const std::string& path)
{
    std::ifstream file(path);
    std::string value;

    if (!std::getline(file, value))
        return std::nullopt;

    while (!value.empty() && value.back() == '\0')
        value.pop_back();

    if (value.empty())
        return std::nullopt;

    return value;
}

ChassisInfo LinuxChassisCollector::collect()
{
    ChassisInfo info;

    auto boardModel = readFile("/sys/firmware/devicetree/base/model");

    if (boardModel && boardModel->rfind("Raspberry Pi", 0) == 0) {
        info.manufacturer = "Raspberry Pi";
        info.model = boardModel;
        info.serialNumber = readFile("/sys/firmware/devicetree/base/serial-number");
        info.chassisType = "Card";
    } else {
        info.manufacturer = readFile("/sys/class/dmi/id/chassis_vendor");
        info.serialNumber = readFile("/sys/class/dmi/id/chassis_serial");

        auto type = readFile("/sys/class/dmi/id/chassis_type");

        if (type && (*type == "3" || *type == "4" ||
                     *type == "5" || *type == "6" ||
                     *type == "7" || *type == "35"))
            info.chassisType = "StandAlone";
    }

    return info;
}
