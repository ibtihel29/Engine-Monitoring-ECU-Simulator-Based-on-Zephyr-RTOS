# ECU dashboard

Zero-dependency web dashboard for the Zephyr ECU monitor.

```
public/
  index.html        page structure
  css/styles.css    design tokens (light + dark), layout
  js/app.js         state, rendering, commands, exports
  js/charts.js      canvas trend charts + SVG gauges
  js/demo-ecu.js    browser port of the firmware (demo mode)
server.js           Zephyr <-> browser bridge (SSE + REST)
```

## Run

```sh
node server.js                      # finds ../build/zephyr/zephyr.exe
ECU_EXE=/path/to/zephyr.exe node server.js
ECU_RECORD=session.jsonl node server.js   # also record the telemetry
```

Then open <http://localhost:3000>.

| Variable     | Default       | Purpose                                   |
|--------------|---------------|-------------------------------------------|
| `PORT`       | `3000`        | HTTP port                                 |
| `HOST`       | `127.0.0.1`   | Bind address                              |
| `ECU_EXE`    | auto-detected | Zephyr `native_sim` executable            |
| `ECU_RECORD` | (off)         | Append every telemetry message to a file  |

## Modes

- **Live**: the server starts the firmware in a pseudo-terminal (`script`), parses its JSON Lines telemetry and streams it with Server-Sent Events. Commands go through a whitelisted REST endpoint and become `ecu ...` shell commands.
- **Demo**: if no server or no firmware is found, or if `?demo` is in the URL, the page runs `demo-ecu.js`, a port of the firmware logic that emits the same messages. The page can therefore be hosted statically (GitHub Pages).

Presentation deep links: `?demo&profile=highway&fault=overheat`.

## API

| Method | Path           | Description                                    |
|--------|----------------|------------------------------------------------|
| GET    | `/api/state`   | Snapshot: boot info, health, DTC table, history |
| GET    | `/api/stream`  | SSE stream (snapshot first, then live messages) |
| POST   | `/api/command` | `{"cmd":"fault","name":"overheat","duration":10}`, `{"cmd":"clear_faults"}`, `{"cmd":"clear_dtc"}`, `{"cmd":"profile","name":"sport"}` |

The message format is described in [../docs/PROTOCOL.md](../docs/PROTOCOL.md).
