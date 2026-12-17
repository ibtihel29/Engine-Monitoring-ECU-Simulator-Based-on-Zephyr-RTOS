# Architecture

## Overview

```mermaid
flowchart LR
  subgraph FW["Zephyr RTOS firmware (native_sim)"]
    direction LR
    PLANT["Plant model<br/>vehicle, cooling,<br/>oil, charging"]
    SMP["sampler<br/>prio 2 · 100 ms k_timer"]
    DIAG["diag<br/>prio 3"]
    DTC[("DTC manager<br/>fault memory")]
    TLM["telemetry<br/>prio 8"]
    SH["shell<br/>ecu …"]
    WDT{{"task_wdt"}}
    FI["fault injection"]

    PLANT --> SMP
    SMP -- "sample_q<br/>k_msgq ×16" --> DIAG
    DIAG --> DTC
    DIAG -- "mode (atomic)" --> PLANT
    DIAG -- "evt_q" --> TLM
    DTC --> TLM
    SH --> FI --> PLANT
    SH --> DTC
    SMP & DIAG & TLM -. feed .-> WDT
    WDT -. "expiry → P0606" .-> DIAG
  end
  TLM -- "JSON Lines<br/>UART (pty)" --> SRV["server.js<br/>Node bridge"]
  SRV -- "ecu fault … / dtc clear<br/>shell commands" --> SH
  SRV -- "SSE" --> UI["Dashboard"]
  UI -- "REST" --> SRV
```

The firmware is split in two worlds:

- **Plant** (`plant_model.c`, `fault_inject.c`): what would be the real car. It is only seen through sensor values. On hardware it would be replaced by ADC/CAN drivers.
- **ECU software** (everything else): acquisition, signal conditioning, diagnostics, fault memory, mode management, supervision and communication.

Faults are always injected into the plant (a broken water pump, an open sensor wire, a hanging task), never directly into the DTCs. Every DTC therefore has to be *detected* by its monitor, as on a hardware-in-the-loop bench.

## Tasks

| Task | Priority | Activation | Work | Watchdog |
|---|---|---|---|---|
| `sampler` | 2 (highest) | `k_timer`, 100 ms | plant step, sensor read, `k_msgq_put(K_NO_WAIT)` | 1000 ms |
| `diag` | 3 | `k_msgq_get` on `sample_q` | validation, monitors, DTCs, mode | 1000 ms |
| `telemetry` | 8 | `evt_q` or 50 ms poll | JSON output | 1000 ms |
| `shell_uart` | 14 | UART RX | service commands | — |

Design choices:

- **Rate-monotonic priorities**: the shortest, most time-critical job has the highest priority. Telemetry (printing) can never delay acquisition.
- **The producer never blocks**: the sampler uses `K_NO_WAIT`. If diagnostics fall behind, samples are dropped and counted as `overruns` instead of shifting the acquisition time base.
- **Deadline monitoring**: `k_timer_status_sync()` returns the number of expirations since the last call; a value above 1 is a missed period. The measured period gives the release jitter.
- **Shared data**: the fault memory and the published ECU status are protected by `k_mutex` (priority inheritance); the mode read by the sampler is an `atomic_t` (lock-free on the fast path); the fault injection table uses a `k_spinlock` because it is also read from the highest-priority task.
- **Supervision**: each task registers its own `task_wdt` channel. An expiry, called from the timer interrupt, is recorded atomically and raised as DTC P0606 by the diagnostic task once it runs again.

## Diagnostic chain

```mermaid
flowchart LR
  RAW["raw sample"] --> VAL{"electrical<br/>range check"}
  VAL -- "invalid" --> SUB["substitute value<br/>90 °C"] --> MON
  VAL -- "valid" --> CONV["NTC table<br/>mV → 0.1 °C"] --> MON
  MON["monitors<br/>hysteresis + enable conditions"] --> DEB["FDC debounce<br/>−128 … +127"]
  DEB --> STAT["UDS status byte<br/>TF · PDTC · CDTC · WIR"]
  STAT --> MODE["mode<br/>NORMAL / DEGRADED / LIMP_HOME"]
  MODE -- "torque & rpm limit" --> PLANT["vehicle"]
```

### Monitors

| DTC | Description | Severity | Fail | Pass | Enable condition | Debounce (fail / pass) | Confirm |
|---|---|---|---|---|---|---|---|
| P0118 | ECT sensor circuit high | warning | > 4950 mV | ≤ 4950 mV | always | 5 / 10 | 1 s |
| P0217 | Coolant over-temperature | **critical** | > 112.0 °C | < 105.0 °C | ECT signal valid | 5 / 20 | 1 s |
| P0219 | Engine overspeed | warning | > 6200 rpm | < 6000 rpm | always | 3 / 10 | 0.5 s |
| P0524 | Oil pressure too low | **critical** | < 0.50 bar | > 0.70 bar | engine running | 5 / 10 | 0.5 s |
| P0562 | System voltage low | warning | < 11.8 V | > 12.2 V | engine running | 10 / 10 | 2 s |
| P0563 | System voltage high | warning | > 15.5 V | < 15.0 V | always | 10 / 10 | 2 s |
| P0606 | Processor fault (watchdog) | **critical** | watchdog expiry | no expiry | always | 1 / 50 | immediate |

- **Hysteresis** stops a value hovering around a threshold from toggling the monitor.
- **Enable conditions** prevent false detections: oil pressure and charging voltage are meaningless with the engine stopped, and over-temperature cannot be judged from an invalid sensor.
- **Debouncing** uses a UDS-style fault detection counter with jump-to-zero: a single passing sample resets a building failure, so an intermittent signal never qualifies.

### DTC life cycle

```mermaid
stateDiagram-v2
  [*] --> NoFault: clear / power-on
  NoFault --> Pending: FDC reaches +127<br/>TF, PDTC set · freeze frame stored
  Pending --> Confirmed: still failing after confirm time<br/>CDTC, WIR set (MIL on)
  Pending --> NoFault: FDC reaches −128
  Confirmed --> Healed: FDC reaches −128<br/>TF, PDTC, WIR cleared
  Healed --> Confirmed: fails again
  Healed --> Aged: 60 s without failure<br/>CDTC cleared, TFSLC kept
  Aged --> Pending: fails again
```

Simplifications compared with a production UDS stack: one operation cycle per power-up, time-based maturation instead of drive cycles, and time-based aging instead of warm-up cycles. The status byte layout and bit semantics follow ISO 14229-1.

### Mode management

| Mode | Entered when | Reaction |
|---|---|---|
| NORMAL | no DTC with TF | — |
| DEGRADED | a *warning* DTC has TF | full function, driver warned |
| LIMP_HOME | a *critical* DTC has TF | throttle limited to 25 %, rev limit 3000 rpm, early upshift |

The reaction closes the loop: with oil pressure lost or the engine overheating, the plant model is limited to the limp-home envelope until the monitor heals.

## Dashboard bridge

`server.js` runs the firmware inside `script` so the Zephyr shell sees a real TTY. It:

1. strips ANSI sequences and extracts every `{"type":…}` object;
2. keeps a snapshot (boot info, last health and DTC table, 3 min of samples, last events and logs), so a browser that connects late gets the full state;
3. relays everything over Server-Sent Events;
4. accepts only a whitelist of commands, validated, then written to the shell.

The browser demo (`demo-ecu.js`) is a line-by-line port of the firmware logic emitting the same protocol, so the same UI runs with or without Zephyr.

## Testing

`tests/unit` runs on `native_sim` with **ztest** and covers the DTC manager (debouncing, intermittent faults, maturation, healing, aging, freeze frame, clear, mode derivation, input validation) and the sensor conversion (calibration points, interpolation, monotonicity, round trip, range check). Twister also build-tests the application (`firmware/sample.yaml`).
