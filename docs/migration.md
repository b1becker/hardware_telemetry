# API migration: `pi_chassis_systems` → `telemetry_refactor`

This lists every change a client of the old service can see. The old
behaviour is recorded in [refactor_baseline.md](refactor_baseline.md).

## Processors are physical packages

**Before:** `/redfish/v1/Systems/1/Processors` had one member per *logical CPU*
(`/Processors/0` … `/Processors/N`), in directory order. A Raspberry Pi 3
reported four processors; a 4-core/8-thread NUC reported eight.

**After:** one member per *physical package*, identified by the kernel's
`topology/physical_package_id`:

| Host | Before | After |
|---|---|---|
| Raspberry Pi 3 (1 package, 4 cores) | `/Processors/0` … `/Processors/3` | `/Processors/CPU0` (`TotalCores` 4, `TotalThreads` 4) |
| NUC8i5BEH (1 package, 4 cores, 8 threads) | `/Processors/0` … `/Processors/7` | `/Processors/CPU0` (`TotalCores` 4, `TotalThreads` 8) |
| 2-socket server | `/Processors/0` … `/Processors/N` | `/Processors/CPU0`, `/Processors/CPU1` |

The Id is `CPU<physical_package_id>`. It does not depend on enumeration order,
so it is stable across reboots and CPU hot-plug.

**Compatibility:** a request for an old logical-CPU URI returns
`301 Moved Permanently` with `Location` set to the package that contains that
CPU, e.g. `GET /Processors/2` → `Location: …/Processors/CPU0`. `curl -L` and
most HTTP clients follow it automatically. A CPU whose package cannot be
determined (an offline CPU on a multi-socket host hides its topology) has no
redirect and returns 404.

Per-CPU values that used to be on each logical-CPU resource:

| Old property (per logical CPU) | New location |
|---|---|
| `OperatingSpeedMHz` | `Processor.OperatingSpeedMHz` and `ProcessorMetrics.OperatingSpeedMHz`: the highest current frequency of the package's online CPUs |
| `MaxSpeedMHz` | `Processor.MaxSpeedMHz`: highest `cpuinfo_max_freq` in the package |
| Core/thread counts (implicit in the member count) | `Processor.TotalCores`, `Processor.TotalThreads` |

New: `/Processors/CPU0/ProcessorMetrics` (`ProcessorMetrics.v1_7_1`), linked
from `Processor.Metrics`.

## Schema versions

| Resource | Before | After |
|---|---|---|
| ComputerSystem | `v1_20_0` | `v1_29_0` |
| Chassis | `v1_25_1` | `v1_29_0` |
| Processor | `v1_XX_0` (invalid) | `v1_24_0` |
| ServiceRoot | (none) | `v1_22_0` |
| ProcessorMetrics | (none) | `v1_7_1` |

All versions come from DMTF bundle DSP8010 2026.2 and are configured in
`config/resources.json`.

## New service root

`GET /redfish/v1` now exists (`RedfishVersion`, `UUID`, links to `Systems` and
`Chassis`), and `GET /redfish` returns `{"v1": "/redfish/v1/"}`. Trailing
slashes are accepted on every URI.

## Missing values

| Situation | Before | After |
|---|---|---|
| Property not supported on this hardware (e.g. `BiosVersion` on a Pi) | omitted | omitted |
| Property supported but unreadable right now | omitted, or `""` (`HostName`) | `null` where the schema allows it, otherwise omitted (logged) |
| DMI placeholder text ("To Be Filled By O.E.M.", "Default string", …) | reported as data | omitted |
| Chassis type unknown | `"Other"` | omitted (logged). `ChassisType` is schema-required, so this is a deliberate deviation rather than a guess. |
| SMBIOS chassis types | 3–7, 35 → `StandAlone`, else `Other` | full mapping table in `src/telemetry/Transforms.cpp` (`smbios_chassis_type`) |

`Status.Health` is reported only where a rule has evidence (see
`include/telemetry/Health.h`). On Systems, Chassis and Processors no such rule
applies yet, so `Health` is absent rather than an assumed `"OK"`.

## Errors

**Before:** plain text, or `{"error":"Processor not found"}`.

**After:** the Redfish error format with DMTF Base message IDs:

| Case | Status | `error.code` |
|---|---|---|
| Unknown URI | 404 | `Base.1.0.ResourceMissingAtURI` |
| POST, PUT, PATCH, DELETE on an existing resource | 405 (+ `Allow: GET, HEAD`) | `Base.1.0.ActionNotSupported` |
| `$expand`, `$select`, `$filter`, … | 501 | `Base.1.0.QueryNotSupported` |

Every response carries `OData-Version: 4.0`, and JSON responses carry
`Content-Type: application/json; charset=utf-8`.

## Command line and deployment

The executable is still `build/hardware-telemetry`. It now needs its
configuration directory (`config/`). It finds the directory on its own when it
runs from the build tree or from an install with `config/` next to `bin/`.
Otherwise pass `--config-dir` or set `$HWTEL_CONFIG_DIR`. Run
`hardware-telemetry --help` to see the options.
