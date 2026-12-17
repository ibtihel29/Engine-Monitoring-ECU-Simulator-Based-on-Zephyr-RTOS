# Telemetry protocol

The firmware writes **JSON Lines** on its console UART: one JSON object per line, always with a `type` and a `t` field (ECU uptime in ms). Zephyr log lines and shell output are interleaved on the same UART; consumers keep only lines containing `{"type":`.

All physical values are fixed-point integers, as on the ECU.

| Field   | Unit        | Example | Meaning                    |
|---------|-------------|---------|----------------------------|
| `rpm`   | rev/min     | `2450`  | engine speed               |
| `speed` | km/h        | `62`    | vehicle speed              |
| `ect`   | 0.1 °C      | `902`   | coolant temperature (90.2 °C) |
| `ect_mv`| mV          | `735`   | raw ECT sensor voltage     |
| `oil`   | kPa         | `310`   | oil pressure (3.10 bar)    |
| `batt`  | mV          | `14050` | system voltage             |
| `tps`   | %           | `23`    | throttle position          |

## Periodic messages

**`sample`** — every 200 ms, the latest *validated* sample (after substitution).

```json
{"type":"sample","t":12010,"seq":118,"rpm":2507,"speed":52,"gear":3,"tps":100,
 "ect":900,"ect_mv":4987,"ect_ok":0,"oil":219,"batt":13959,
 "mode":"DEGRADED","mil":0,"profile":"highway"}
```

`ect_ok` = 0 means the sensor signal is out of range and `ect` holds the fail-safe substitute value (90.0 °C).

**`health`** — every second.

```json
{"type":"health","t":16010,"cycles":159,"period_us":100000,"jit_avg_us":0,"jit_max_us":0,
 "miss":0,"overruns":13,"q_hwm":16,"q_depth":16,"wdt":1,"diag_to":0,"evt_drop":0,
 "threads":[{"name":"sampler","prio":2,"stack":2048,"used":512}]}
```

| Field | Meaning |
|---|---|
| `jit_avg_us`, `jit_max_us` | absolute error between measured and nominal acquisition period |
| `miss` | timer periods that elapsed without a sample (`k_timer_status_sync() > 1`) |
| `overruns` | samples dropped because `sample_q` was full |
| `q_hwm` | sample queue high-water mark |
| `wdt` | task watchdog expirations |

**`dtc_table`** — every second and after each DTC change: the full fault memory.

```json
{"type":"dtc_table","t":21050,"mil":0,"dtcs":[
  {"code":"P0217","desc":"Engine coolant over-temperature","sev":"critical",
   "st":42,"fdc":-128,"occ":1,"first":10310,"last":13310,
   "ff":{"t":10310,"ect":1112,"rpm":1676,"speed":35,"oil":160,"batt":14028,"tps":12,"mode":"NORMAL"}}]}
```

`st` is the ISO 14229-1 status byte:

| Bit | Mask | Name | Meaning |
|---|---|---|---|
| 0 | 0x01 | TF | testFailed |
| 1 | 0x02 | TFTOC | testFailedThisOperationCycle |
| 2 | 0x04 | PDTC | pendingDTC |
| 3 | 0x08 | CDTC | confirmedDTC |
| 4 | 0x10 | TNCSLC | testNotCompletedSinceLastClear |
| 5 | 0x20 | TFSLC | testFailedSinceLastClear |
| 6 | 0x40 | TNCTOC | testNotCompletedThisOperationCycle |
| 7 | 0x80 | WIR | warningIndicatorRequested |

`fdc` is the fault detection counter (−128 passed … +127 failed). `ff` (freeze frame) is present once the DTC has failed since the last clear.

## Events

| `type` | Fields | Emitted when |
|---|---|---|
| `boot` | `fw`, `zephyr`, `board`, `period_ms`, `wdt_ms`, `aging_ms` | firmware start |
| `dtc_event` | `code`, `desc`, `sev`, `event` (`FAILED` / `CONFIRMED` / `PASSED` / `AGED`), `st` | DTC status transition |
| `mode` | `from`, `to` | ECU mode change |
| `fault` | `name`, `desc`, `duration_ms` | fault injected |
| `fault_clear` | — | all faults stopped |
| `wdt` | `task` | task watchdog expired |
| `dtc_clear` | — | fault memory cleared |
| `profile` | `profile` | driving profile changed |

The dashboard server adds two message types of its own: `link` (`up` / `down` / `demo`) and `log` (one Zephyr log line, `text`).
