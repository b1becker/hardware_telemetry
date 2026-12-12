#pragma once

// Health evaluation, separate from collection.  Rules follow checklist 10.2;
// Status.Health is produced only when a rule has the evidence it needs.
//
//   Sensor  reading >= UpperCritical                      -> Critical
//           reading >= UpperCaution (below UpperCritical) -> Warning
//           reading below every threshold present          -> OK
//           no thresholds                                  -> (no Health)
//   Drive   NVMe PercentageUsed >= 100                     -> Warning
//           (CriticalWarnings flags are not collected yet, so "OK" and the
//            Critical rule cannot be evaluated and are not reported)
//   Memory  uncorrectable ECC errors since boot > 0        -> Critical
//   other resources                                        -> (no Health)
//
// HealthRollup = worst Health of the resource and its subordinate
// resources; omitted when none of them reports Health.

#include "telemetry/CollectionResult.h"

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace hwtel {

enum class Health { OK = 0, Warning = 1, Critical = 2 };

const char* toString(Health health);

using PropertyMap = std::map<std::string, CollectionResult>;

struct HealthInputs {
    const PropertyMap& own;
    // Results of single sub-resources, e.g. "DriveMetrics" for a Drive.
    std::map<std::string, const PropertyMap*> subresources;
};

std::optional<Health> evaluateHealth(const std::string& resourceType, const HealthInputs& inputs);

std::optional<Health> worst(const std::vector<std::optional<Health>>& values);

}  // namespace hwtel
