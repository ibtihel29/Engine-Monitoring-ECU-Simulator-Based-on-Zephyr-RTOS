# Automotive ECU Monitoring System on Zephyr RTOS

Real-time Electronic Control Unit (ECU) monitor built on **Zephyr RTOS**. It acquires simulated engine sensors in a periodic hard real-time task, validates the signals, detects faults with debounced monitors, manages **ISO 14229 (UDS)-style diagnostic trouble codes** with freeze frames, switches to a **limp-home** fail-safe mode, supervises its own tasks with a **watchdog**, and streams everything to a live web dashboard.

![Dashboard: water pump failure, P0217 confirmed, ECU in limp-home mode](docs/img/dashboard-dark.png)

## Highlights

| Area | What is implemented |
|---|---|
| **Real-time** | Rate-monotonic task set (`sampler` › `diag` › `telemetry`), `k_timer`-driven 100 ms acquisition, measured release jitter and deadline misses, non-blocking producer with overrun accounting |
| **RTOS mechanisms** | `k_thread`, `k_timer`, `k_msgq`, `k_mutex` (priority inheritance), `k_spinlock`, `atomic_t`, `task_wdt`, logging subsystem, shell, Kconfig |
| **Diagnostics** | 7 SAE J2012 DTCs, monitors with hysteresis and enable conditions, fault detection counter debouncing, UDS status byte (TF, PDTC, CDTC, WIR…), maturation, aging, occurrence counter, freeze frames, `ClearDiagnosticInformation` |
| **Functional safety concepts** | Electrical range checks, fail-safe substitute values, NORMAL / DEGRADED / LIMP_HOME degradation with torque and rpm limitation, per-task software watchdog (P0606) |
| **Fault injection** | 7 physical failures injected into the plant model (water pump, oil pump, alternator, regulator, missed shift, open sensor wire, task hang) — DTCs must be *detected*, never forced |
| **Testing** | 18 ztest unit tests on `native_sim` run by Twister, CI on GitHub Actions |
| **Dashboard** | Zero-dependency web app: gauges, synced trend charts with thresholds, DTC table with status bits and freeze frames, fault injection, RTOS health, Zephyr console, CSV / JSON export, light & dark themes, standalone demo mode |

## Architecture

```mermaid
flowchart LR
  PLANT["Plant model<br/>(simulated vehicle)"] --> SMP["sampler · prio 2<br/>100 ms k_timer"]
  SMP -- "k_msgq" --> DIAG["diag · prio 3<br/>validation · monitors"]
  DIAG --> DTC[("DTC manager<br/>UDS fault memory")]
  DIAG -- "mode → limp home" --> PLANT
  DIAG -- "events" --> TLM["telemetry · prio 8"]
  DTC --> TLM
  TLM -- "JSON Lines" --> SRV["Node bridge"] -- "SSE" --> UI["Web dashboard"]
  UI -- "REST → shell" --> SRV
```

Details: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) (task design, diagnostic chain, DTC state machine) and [docs/PROTOCOL.md](docs/PROTOCOL.md) (telemetry format).

## Diagnostic trouble codes

| DTC | Fault | Severity | Detected when |
|---|---|---|---|
| P0118 | ECT sensor circuit high | warning | sensor voltage > 4.95 V (open wire) → substitute 90 °C |
| P0217 | Engine coolant over-temperature | critical | ECT > 112 °C (healed < 105 °C) |
| P0219 | Engine overspeed | warning | > 6200 rpm |
| P0524 | Oil pressure too low | critical | < 0.5 bar with engine running |
| P0562 | System voltage low | warning | < 11.8 V with engine running |
| P0563 | System voltage high | warning | > 15.5 V |
| P0606 | Control module processor fault | critical | a task missed its watchdog deadline |

## Repository layout

```
firmware/                 Zephyr application
  include/                module interfaces (tasks, dtc, health, plant model…)
  src/
    main.c                start-up
    sampler.c             periodic acquisition task (k_timer)
    diagnostics.c         validation, monitors, mode management
    dtc.c                 UDS fault memory
    ect_sensor.c          NTC calibration table
    health.c              task watchdog, timing statistics
    telemetry.c           JSON Lines output task
    shell_cmds.c          `ecu` service shell
    plant_model.c         simulated vehicle (replaceable by real drivers)
    fault_inject.c        fault injection
  Kconfig.ecu, prj.conf   configuration
tests/unit/               ztest suites (DTC manager, sensor conversion)
dashboard/                Node.js bridge + web dashboard (no dependency)
docs/                     architecture, protocol, screenshots
scripts/ecu.sh            build / test / run helper
```

## Getting started

Requirements: Linux or WSL2, a [Zephyr workspace](https://docs.zephyrproject.org/latest/develop/getting_started/index.html) (developed with v4.5.0), GCC with multilib, Node.js ≥ 18.

```sh
scripts/ecu.sh build       # west build -b native_sim firmware -d build
scripts/ecu.sh test        # twister: unit tests + application build
scripts/ecu.sh dashboard   # starts the firmware and http://localhost:3000
```

The script assumes the workspace in `~/zephyrproject` and west in `~/zephyr-venv`; override with `ZEPHYR_WORKSPACE` / `ZEPHYR_VENV`.

**No Zephyr at hand?** Open `dashboard/public/index.html` through any static server (or the GitHub Pages deployment): the dashboard runs a browser port of the firmware logic in demo mode.

### Service shell

The firmware can also be driven directly (`scripts/ecu.sh run`):

```
uart:~$ ecu fault overheat 10
fault 'overheat' active for 10 s
uart:~$ ecu dtc list
CODE   STATUS  FDC   OCC  SEV       DESCRIPTION
P0217  0xAF    127    1  critical  Engine coolant over-temperature
uart:~$ ecu dtc info P0217
P0217 - Engine coolant over-temperature
  status 0xAF : TF TFTOC PDTC CDTC TFSLC WIR
  FDC 127, occurrences 1
  freeze frame @ 10310 ms:
    ECT 111.2 C, 1676 rpm, 35 km/h, throttle 12 %
    oil 160 kPa, battery 14028 mV, mode NORMAL
uart:~$ ecu stats
Acquisition    : 339 cycles, period 100000 us
Release jitter : avg 0 us, max 0 us
Deadline misses: 0
Queue          : high-water 16/16, overruns 13
Watchdog       : 1 expirations, diag timeouts 0
```

Commands: `ecu status`, `ecu dtc list [all] | info <code> | clear`, `ecu fault <name> [s] | list | clear`, `ecu profile <idle|city|highway|sport>`, `ecu stats [reset]`.

## Scenarios to try

| Inject | Expected behaviour |
|---|---|
| Water pump failure | ECT rises, P0217 fails → **LIMP_HOME** (throttle capped 25 %, 3000 rpm), confirmed after 1 s → MIL on; heals after cooling; ages out after 60 s |
| Coolant sensor wire open | Voltage jumps to 4.98 V, value replaced by 90 °C at once, P0118 after debounce, over-temperature monitor inhibited |
| Diagnostic task hang | `diag` stops feeding its watchdog → expiry after 1 s, sample queue fills and overruns are counted → P0606 when the task recovers |
| Alternator not charging (5 s) | Voltage decays slowly; the DTC becomes *pending* but heals before maturation, so it is never confirmed |

## Notes on `native_sim`

`native_sim` compiles Zephyr into a Linux executable with simulated time. Scheduling, timers, queues and the watchdog behave as on hardware, but threads run on host stacks, so stack high-water marks are only meaningful on a real board, and jitter is measured in simulated time (0 µs). Porting to a microcontroller means replacing `plant_model.c` with ADC / CAN drivers and adding a board overlay; the rest of the firmware is hardware independent.

## License

Apache-2.0
