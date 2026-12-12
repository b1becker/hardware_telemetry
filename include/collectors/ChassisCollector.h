#pragma once

#include "collectors/VirtualChassisCollector.h"

class LinuxChassisCollector : public VirtualChassisCollector {
public:
    ChassisInfo collect() override;

private:
    std::optional<std::string> readFile(const std::string& path);
};
