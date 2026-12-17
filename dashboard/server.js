#!/usr/bin/env node
/**
 * ECU dashboard bridge.
 *
 *   Zephyr native_sim (pty)  --JSON Lines-->  server.js  --SSE-->  browser
 *                            <--shell cmds--             <--REST--
 *
 * - Starts the Zephyr executable inside a pseudo-terminal (`script`), so the
 *   Zephyr shell sees a real TTY.
 * - Parses the telemetry stream (one JSON object per line, see
 *   docs/PROTOCOL.md) and keeps a snapshot so late clients get full state.
 * - Exposes a whitelisted command API mapped to `ecu ...` shell commands.
 * - Without a firmware executable it still serves the dashboard, which then
 *   runs its built-in browser simulation (demo mode).
 *
 * Zero dependencies: Node.js >= 18 standard library only.
 */
'use strict';

const http = require('http');
const fs = require('fs');
const path = require('path');
const os = require('os');
const { spawn } = require('child_process');

// ---- Configuration -----------------------------------------------------------

const PORT = Number(process.env.PORT || 3000);
const HOST = process.env.HOST || '127.0.0.1';
const PUBLIC_DIR = path.join(__dirname, 'public');
const RECORD_FILE = process.env.ECU_RECORD || '';

const EXE_CANDIDATES = [
  process.env.ECU_EXE,
  path.join(__dirname, '..', 'build', 'zephyr', 'zephyr.exe'),
  path.join(os.homedir(), 'zephyrproject', 'build', 'ecu_monitor', 'zephyr', 'zephyr.exe'),
].filter(Boolean);

const FAULTS = ['overheat', 'oil_leak', 'alternator', 'regulator', 'overrev', 'ect_open', 'hang'];
const PROFILES = ['idle', 'city', 'highway', 'sport'];

const HISTORY_SAMPLES = 900; // 3 min at 5 Hz
const HISTORY_EVENTS = 300;
const HISTORY_LOGS = 300;

const MIME = {
  '.html': 'text/html; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.svg': 'image/svg+xml',
  '.json': 'application/json; charset=utf-8',
  '.ico': 'image/x-icon',
  '.png': 'image/png',
};

// ---- State -------------------------------------------------------------------

const state = {
  link: 'starting', // starting | up | down | demo
  exe: null,
  boot: null,
  health: null,
  dtcTable: null,
  samples: [],
  events: [],
  logs: [],
};
const clients = new Set();
let ecu = null;
let recorder = null;
let shuttingDown = false;

function pushBounded(list, item, max) {
  list.push(item);
  if (list.length > max) list.splice(0, list.length - max);
}

function broadcast(msg) {
  const frame = `data: ${JSON.stringify(msg)}\n\n`;
  for (const res of clients) res.write(frame);
}

function setLink(link) {
  state.link = link;
  broadcast({ type: 'link', state: link, exe: state.exe });
}

// ---- Telemetry parsing -------------------------------------------------------

const ANSI = /\x1b\[[0-9;?]*[A-Za-z]/g;
const EVENT_TYPES = new Set(['dtc_event', 'mode', 'fault', 'fault_clear', 'wdt', 'dtc_clear', 'profile']);

function handleMessage(msg) {
  switch (msg.type) {
    case 'boot':
      state.boot = msg;
      state.samples = [];
      break;
    case 'sample':
      pushBounded(state.samples, msg, HISTORY_SAMPLES);
      break;
    case 'health':
      state.health = msg;
      break;
    case 'dtc_table':
      state.dtcTable = msg;
      break;
    default:
      if (EVENT_TYPES.has(msg.type)) pushBounded(state.events, msg, HISTORY_EVENTS);
  }
  if (recorder) recorder.write(JSON.stringify(msg) + '\n');
  broadcast(msg);
}

function handleLine(raw) {
  const line = raw.replace(ANSI, '').replace(/\r/g, '').replace(/^(uart:~\$ ?)+/, '');
  const start = line.indexOf('{"type":');
  if (start >= 0) {
    const end = line.lastIndexOf('}');
    try {
      handleMessage(JSON.parse(line.slice(start, end + 1)));
      return;
    } catch {
      // Corrupted line (e.g. interleaved with shell echo): fall through as a log.
    }
  }
  const text = line.trim();
  if (!text || text.startsWith('ecu ')) return; // empty line or shell echo of our commands
  const log = { type: 'log', t: Date.now(), text };
  pushBounded(state.logs, log, HISTORY_LOGS);
  broadcast(log);
  if (/<(err|wrn)>/.test(text)) console.log(`[ecu] ${text}`);
}

// ---- Zephyr process ------------------------------------------------------------

function startEcu() {
  state.exe = EXE_CANDIDATES.find((p) => fs.existsSync(p)) || null;
  if (!state.exe) {
    state.link = 'demo';
    console.warn('Zephyr executable not found, tried:');
    for (const p of EXE_CANDIDATES) console.warn(`  - ${p}`);
    console.warn('The dashboard will run its built-in browser simulation (demo mode).');
    console.warn('Build the firmware or set ECU_EXE=/path/to/zephyr.exe to go live.');
    return;
  }

  console.log(`Starting Zephyr: ${state.exe}`);
  // `script` allocates a pseudo-terminal so the Zephyr shell behaves as on a UART.
  ecu = spawn('script', ['-qfc', state.exe, '/dev/null'], { stdio: ['pipe', 'pipe', 'inherit'] });

  let pending = '';
  ecu.stdout.setEncoding('utf8');
  ecu.stdout.on('data', (chunk) => {
    if (state.link !== 'up') setLink('up');
    pending += chunk;
    const lines = pending.split('\n');
    pending = lines.pop();
    for (const l of lines) handleLine(l);
  });
  ecu.on('error', (err) => {
    console.error(`Cannot start the simulator: ${err.message}`);
    if (err.code === 'ENOENT') console.error('`script` is missing: sudo apt install util-linux');
    setLink('down');
  });
  ecu.on('close', (code) => {
    console.log(`Zephyr exited (code ${code}).`);
    ecu = null;
    if (!shuttingDown) setLink('down');
  });
}

function sendShell(command) {
  if (!ecu || ecu.exitCode !== null || ecu.stdin.destroyed) return false;
  ecu.stdin.write(`${command}\r`);
  return true;
}

/** Translate a validated API command into an `ecu` shell command. */
function toShellCommand(body) {
  switch (body && body.cmd) {
    case 'fault': {
      if (!FAULTS.includes(body.name)) return null;
      const duration = Number.isInteger(body.duration) ? body.duration : 10;
      if (duration < 1 || duration > 600) return null;
      return `ecu fault ${body.name} ${duration}`;
    }
    case 'clear_faults':
      return 'ecu fault clear';
    case 'clear_dtc':
      return 'ecu dtc clear';
    case 'profile':
      return PROFILES.includes(body.name) ? `ecu profile ${body.name}` : null;
    default:
      return null;
  }
}

// ---- HTTP ------------------------------------------------------------------------

function sendJson(res, code, obj) {
  res.writeHead(code, { 'Content-Type': 'application/json; charset=utf-8', 'Cache-Control': 'no-store' });
  res.end(JSON.stringify(obj));
}

function readBody(req, limit = 4096) {
  return new Promise((resolve, reject) => {
    let data = '';
    req.setEncoding('utf8');
    req.on('data', (c) => {
      data += c;
      if (data.length > limit) reject(new Error('body too large'));
    });
    req.on('end', () => resolve(data));
    req.on('error', reject);
  });
}

function serveStatic(req, res, pathname) {
  const rel = pathname === '/' ? 'index.html' : decodeURIComponent(pathname).replace(/^\/+/, '');
  const file = path.resolve(PUBLIC_DIR, rel);
  if (!file.startsWith(PUBLIC_DIR + path.sep)) return sendJson(res, 403, { error: 'forbidden' });
  fs.stat(file, (err, st) => {
    if (err || !st.isFile()) return sendJson(res, 404, { error: 'not found' });
    res.writeHead(200, {
      'Content-Type': MIME[path.extname(file)] || 'application/octet-stream',
      'Cache-Control': 'no-cache',
    });
    fs.createReadStream(file).pipe(res);
  });
}

function snapshot() {
  return {
    type: 'snapshot',
    link: state.link,
    exe: state.exe,
    boot: state.boot,
    health: state.health,
    dtcTable: state.dtcTable,
    samples: state.samples,
    events: state.events,
    logs: state.logs,
  };
}

const server = http.createServer(async (req, res) => {
  const { pathname } = new URL(req.url, 'http://localhost');

  if (req.method === 'GET' && pathname === '/api/state') return sendJson(res, 200, snapshot());

  if (req.method === 'GET' && pathname === '/api/stream') {
    res.writeHead(200, {
      'Content-Type': 'text/event-stream; charset=utf-8',
      'Cache-Control': 'no-cache',
      Connection: 'keep-alive',
      'X-Accel-Buffering': 'no',
    });
    res.write(`retry: 2000\ndata: ${JSON.stringify(snapshot())}\n\n`);
    clients.add(res);
    req.on('close', () => clients.delete(res));
    return;
  }

  if (req.method === 'POST' && pathname === '/api/command') {
    let body;
    try {
      body = JSON.parse(await readBody(req));
    } catch {
      return sendJson(res, 400, { error: 'invalid JSON body' });
    }
    const command = toShellCommand(body);
    if (!command) return sendJson(res, 400, { error: 'unknown or invalid command' });
    if (!sendShell(command)) return sendJson(res, 503, { error: 'ECU not running' });
    return sendJson(res, 202, { sent: command });
  }

  if (req.method === 'GET') return serveStatic(req, res, pathname);
  return sendJson(res, 405, { error: 'method not allowed' });
});

// Keep proxies and browsers from closing idle SSE connections.
setInterval(() => {
  for (const res of clients) res.write(': keep-alive\n\n');
}, 15000).unref();

// ---- Lifecycle ---------------------------------------------------------------------

function shutdown() {
  if (shuttingDown) return;
  shuttingDown = true;
  console.log('\nStopping...');
  for (const res of clients) res.end();
  server.close();
  if (recorder) recorder.end();
  if (ecu && ecu.exitCode === null) ecu.kill('SIGTERM');
  setTimeout(() => process.exit(0), 800).unref();
}

process.on('SIGINT', shutdown);
process.on('SIGTERM', shutdown);

if (RECORD_FILE) {
  recorder = fs.createWriteStream(RECORD_FILE, { flags: 'a' });
  console.log(`Recording telemetry to ${RECORD_FILE}`);
}

server.listen(PORT, HOST, () => {
  console.log(`ECU dashboard: http://localhost:${PORT}`);
  startEcu();
});
