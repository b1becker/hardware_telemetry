#pragma once

#include "models/ChassisInfo.h"

class VirtualChassisCollector {
public:
    virtual ~VirtualChassisCollector() = default;
    virtual ChassisInfo collect() = 0;
};
