# Refactor baseline (branch point `pi_chassis_systems` @ 25dc5b2)

This records what the daemon did before the `telemetry_refactor` work, so
behaviour changes are deliberate and reviewable.

## Architecture before the refactor

```
main.cpp
 ├─ Crow routes (6, hard-coded URIs)
 ├─ handleRequest / handleProcessor* / handleChassis*  (Redfish JSON built inline)
 └─ Linux*Collector::collect()  ──>  /proc, /sys, DMI, device tree (paths inline)
      models/SysInfo.h, ProcessorInfo.h, ChassisInfo.h  (one struct per resource)
```

| Endpoint | Status | Notes |
|---|---|---|
| `/redfish/v1/Systems` | 200 | collection, 1 member |
| `/redfish/v1/Systems/1` | 200 | `ComputerSystem.v1_20_0` |
| `/redfish/v1/Systems/1/Processors` | 200 | one member per **logical CPU**, directory order |
| `/redfish/v1/Systems/1/Processors/{n}` | 200 / 404 | `#Processor.v1_XX_0.Processor` |
| `/redfish/v1/Chassis` | 200 | collection, 1 member |
| `/redfish/v1/Chassis/1` | 200 | `Chassis.v1_25_1` |
| any other path | 404 | plain-text body |
| POST/PATCH/PUT/DELETE on existing routes | 405 | |

## Regression baseline

`tests/integration/run_integration.py` crawls every link reachable from the
service and checks Redfish invariants (`@odata.id` equals the URI, `Id` matches,
member counts, unknown IDs → 404, write methods → 405, 240 concurrent requests).

Result against the original code, built in a Debian trixie arm64 container
(`docker/Dockerfile.test`), crawl starting at `/redfish/v1/Systems` because
there was no service root:

```
95 checks passed, 8 failed
  FAIL: /redfish/v1/Systems/1/Processors/<n>: invalid @odata.type '#Processor.v1_XX_0.Processor'  (x8)
```

The same result was obtained after switching to the pinned Crow v1.2.1 (see
below), confirming the switch did not change behaviour.

## Issues found

### Correctness
1. `Processor` advertises `#Processor.v1_XX_0.Processor`, which is not a schema
   version; a Redfish client cannot interpret it.
2. Processors are logical CPUs (`cpu0`..`cpuN`), but the checklist (§5) requires
   one resource per **physical** processor with `TotalCores`/`TotalThreads`.
   Order of members follows `readdir`, so it is not even sorted.
3. No service root (`/redfish/v1`), so the service is not discoverable and the
   checklist's ServiceRoot properties (UUID, RedfishVersion, links) are missing.
4. `ChassisType` defaults to `"Other"` when nothing is known, which presents a
   guess as data. (`ChassisType` is schema-required, so this needs a documented
   rule rather than a silent default.)
5. `LinuxChassisCollector` treats SMBIOS chassis types 3–7 and 35 as
   `StandAlone` and everything else as `Other`; e.g. a rack-mount chassis (23)
   is reported as `Other`.
6. Error bodies are `{"error":"Processor not found"}` (not the Redfish error
   format) and responses lack the `OData-Version` header.
7. `HostName` is set to `""` if `gethostname` fails (fabricated empty string).
8. Missing data, read failure and permission denial are indistinguishable:
   every failure becomes "omit". The checklist requires `null` for supported
   but temporarily unreadable properties.
9. `readFile` reads only the first line, and DMI vendor placeholder strings
   ("To Be Filled By O.E.M.") would be reported as real data.

### Hard-coding and duplication
* Linux paths appear inline in three collectors; `readFile` is implemented three
  times with different NUL/empty handling.
* URIs, schema versions and names are string literals in `main.cpp`; collection
  JSON is built by hand per resource.
* Unit conversion (kHz→MHz, kB→GiB, timestamps) lives inside collectors.
* Adding one property requires editing a model struct, a collector, and a
  handler.

### Build
* `include/crow/` and `include/crow.h` were a vendored Crow ("master") that
  differed from the pinned FetchContent v1.2.1. Because project includes come
  first, the vendored copy silently won. Removed in favour of the pinned
  version.
* `SystemService` and `temp/testing.cpp` are unused.
* No automated tests (`tests/fodder.txt` only).

## Raspberry Pi evidence used

`temp/results.txt` (Raspberry Pi 3 Model B Rev 1.2, kernel 6.18.50, aarch64):
device-tree model/serial present, DMI absent, 4 CPUs with cpufreq,
`vcgencmd get_throttled` available, no EDAC, `mmcblk0` + `zram0`/`loop0`,
no `nvme`/`smartctl`, `eth0` (speed `-1`, duplex `unknown`, link down),
`wlan0`, `lo`, thermal zone `cpu-thermal` duplicated as hwmon `cpu_thermal`,
hwmon `rpi_volt` with no reading.
