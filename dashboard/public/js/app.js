/**
 * ECU Monitor dashboard.
 *
 * Data flows from a "source" that emits protocol messages (docs/PROTOCOL.md):
 *  - LiveSource: Server-Sent Events from server.js, bridged to Zephyr native_sim
 *  - DemoSource: the in-browser port of the firmware (demo-ecu.js)
 * The UI only consumes messages, so both sources render identically.
 */
import { HoverGroup, RadialGauge, TrendChart } from './charts.js';
import { DemoEcu } from './demo-ecu.js';

const $ = (id) => document.getElementById(id);

// ---- Static metadata -----------------------------------------------------------

const ST = { TF: 1, TFTOC: 2, PDTC: 4, CDTC: 8, TNCSLC: 16, TFSLC: 32, TNCTOC: 64, WIR: 128 };
const BITS = [['TF', ST.TF, 'tf'], ['PDTC', ST.PDTC, ''], ['CDTC', ST.CDTC, ''], ['WIR', ST.WIR, 'wir'], ['TFSLC', ST.TFSLC, '']];

const FAULTS = [
  { name: 'overheat', label: 'Water pump failure', desc: 'Coolant over-temperature', dtc: 'P0217' },
  { name: 'oil_leak', label: 'Oil pump failure', desc: 'Low oil pressure', dtc: 'P0524' },
  { name: 'alternator', label: 'Alternator not charging', desc: 'Battery voltage drops', dtc: 'P0562' },
  { name: 'regulator', label: 'Regulator failure', desc: 'Over-voltage', dtc: 'P0563' },
  { name: 'overrev', label: 'Missed gear shift', desc: 'Engine overspeed', dtc: 'P0219' },
  { name: 'ect_open', label: 'Coolant sensor wire open', desc: 'Signal out of range, substitute value used', dtc: 'P0118' },
  { name: 'hang', label: 'Diagnostic task hang', desc: 'Task stops feeding its watchdog (max 3 s)', dtc: 'P0606' },
];

const MODE_INFO = {
  NORMAL: { icon: 'i-ok', text: 'NORMAL', hint: 'All monitors passing' },
  DEGRADED: { icon: 'i-warn', text: 'DEGRADED', hint: 'Warning fault active, full function kept' },
  LIMP_HOME: { icon: 'i-crit', text: 'LIMP HOME', hint: 'Torque limited to 25 %, engine ≤ 3000 rpm' },
};

// ---- State -----------------------------------------------------------------------

const S = {
  source: null,
  live: false,
  boot: null,
  health: null,
  dtcTable: null,
  samples: [],
  latest: null,
  now: 0,
  faults: {}, // name -> { start, end } in ECU time
  selectedDtc: null,
  windowMs: 60000,
  logTab: 'events',
  dirty: false,
};
const MAX_SAMPLES = 1200;

// ---- Helpers ---------------------------------------------------------------------

function fmtUptime(ms) {
  const s = Math.floor(ms / 1000);
  const h = Math.floor(s / 3600);
  const m = Math.floor((s % 3600) / 60);
  const pad = (n) => String(n).padStart(2, '0');
  return h ? `${h}:${pad(m)}:${pad(s % 60)}` : `${pad(m)}:${pad(s % 60)}`;
}

function fmtEventTime(ms) {
  return `${fmtUptime(ms)}.${Math.floor((ms % 1000) / 100)}`;
}

function el(tag, attrs = {}, ...children) {
  const node = document.createElement(tag);
  for (const [k, v] of Object.entries(attrs)) {
    if (k === 'class') node.className = v;
    else if (k === 'text') node.textContent = v;
    else node.setAttribute(k, v);
  }
  for (const c of children) if (c != null) node.append(c);
  return node;
}

function icon(id, cls = '') {
  const svg = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
  if (cls) svg.setAttribute('class', cls);
  svg.setAttribute('aria-hidden', 'true');
  const use = document.createElementNS('http://www.w3.org/2000/svg', 'use');
  use.setAttribute('href', `#${id}`);
  svg.append(use);
  return svg;
}

let toastTimer;
function toast(text) {
  const t = $('toast');
  t.textContent = text;
  t.hidden = false;
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => (t.hidden = true), 2600);
}

function storage(key, value) {
  try {
    if (value === undefined) return localStorage.getItem(key);
    localStorage.setItem(key, value);
  } catch {
    /* storage unavailable: preferences are not remembered */
  }
  return null;
}

// ---- Sources ---------------------------------------------------------------------

class LiveSource {
  constructor(onMessage) {
    this.onMessage = onMessage;
  }

  start() {
    this.es = new EventSource('api/stream');
    this.es.onmessage = (e) => {
      try {
        this.onMessage(JSON.parse(e.data));
      } catch {
        /* ignore malformed frame */
      }
    };
    this.es.onerror = () => setLink('down', 'Reconnecting…');
  }

  async command(body) {
    const res = await fetch('api/command', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(body),
    });
    if (!res.ok) throw new Error((await res.json().catch(() => ({}))).error || res.statusText);
  }
}

class DemoSource {
  constructor(onMessage) {
    this.ecu = new DemoEcu(onMessage);
  }

  start() {
    this.ecu.start();
  }

  async command(body) {
    this.ecu.command(body);
  }
}

async function pickSource() {
  if (new URLSearchParams(location.search).has('demo')) return 'demo';
  try {
    const ctrl = new AbortController();
    const timer = setTimeout(() => ctrl.abort(), 1500);
    const res = await fetch('api/state', { signal: ctrl.signal, cache: 'no-store' });
    clearTimeout(timer);
    if (res.ok) {
      const st = await res.json();
      if (st.link !== 'demo') return 'live';
      return 'demo-no-fw';
    }
  } catch {
    /* static hosting or server unreachable */
  }
  return 'demo';
}

function setLink(state, text) {
  $('linkPill').dataset.state = state;
  $('linkText').textContent = text;
}

// ---- Message handling ------------------------------------------------------------

function handle(msg) {
  switch (msg.type) {
    case 'snapshot':
      resetSession();
      if (msg.boot) onBoot(msg.boot, false);
      for (const s of msg.samples || []) addSample(s);
      for (const e of msg.events || []) onEvent(e, false);
      for (const l of msg.logs || []) addConsole(l.text);
      if (msg.health) renderHealth(msg.health);
      if (msg.dtcTable) renderDtcTable(msg.dtcTable);
      onLink(msg.link);
      break;
    case 'link':
      onLink(msg.state);
      break;
    case 'boot':
      resetSession();
      onBoot(msg, true);
      break;
    case 'sample':
      addSample(msg);
      break;
    case 'health':
      renderHealth(msg);
      break;
    case 'dtc_table':
      renderDtcTable(msg);
      break;
    case 'log':
      addConsole(msg.text);
      break;
    default:
      onEvent(msg, true);
  }
  S.dirty = true;
}

function onLink(state) {
  if (!S.live) return;
  if (state === 'up') setLink('up', 'Live · Zephyr');
  else if (state === 'down') setLink('down', 'ECU offline');
  else setLink('starting', 'Starting ECU…');
}

function resetSession() {
  S.samples = [];
  S.latest = null;
  S.faults = {};
  $('eventLog').replaceChildren(el('li', { class: 'empty', text: 'No event yet' }));
}

function onBoot(boot, announce) {
  S.boot = boot;
  const target = boot.board === 'demo' ? 'Browser simulation' : `Zephyr ${boot.zephyr} · ${boot.board}`;
  $('fwInfo').textContent = `${target} · firmware ${boot.fw} · ${boot.period_ms} ms cycle`;
  $('kPeriod').textContent = `period ${boot.period_ms} ms`;
  $('kWdtSub').textContent = `timeout ${boot.wdt_ms} ms per task`;
  if (announce && S.live) toast('ECU started');
}

function addSample(s) {
  const v = {
    t: s.t,
    rpm: s.rpm,
    speed: s.speed,
    gear: s.gear,
    tps: s.tps,
    ect: s.ect / 10,
    ectMv: s.ect_mv,
    ectOk: !!s.ect_ok,
    oil: s.oil / 100,
    batt: s.batt / 1000,
    mode: s.mode,
    mil: !!s.mil,
    profile: s.profile,
  };
  S.samples.push(v);
  if (S.samples.length > MAX_SAMPLES) S.samples.splice(0, S.samples.length - MAX_SAMPLES);
  S.latest = v;
  S.now = s.t;
}

// ---- Events ----------------------------------------------------------------------

function eventView(e) {
  switch (e.type) {
    case 'dtc_event': {
      const sevCls = e.sev === 'critical' ? 'crit' : 'warn';
      const sevIcon = e.sev === 'critical' ? 'i-crit' : 'i-warn';
      const map = {
        FAILED: [sevIcon, sevCls, 'failed', e.desc],
        CONFIRMED: [sevIcon, sevCls, 'confirmed', 'Stored in fault memory, MIL requested'],
        PASSED: ['i-ok', 'good', 'healed', 'Monitor passing again'],
        AGED: ['i-ok', 'info', 'aged out', 'Confirmed status cleared after fault-free period'],
      };
      const [ic, cls, verb, sub] = map[e.event] || ['i-warn', 'warn', e.event, ''];
      return { ic, cls, html: [el('span', { class: 'code', text: e.code }), ` ${verb}`], sub };
    }
    case 'mode': {
      const cls = e.to === 'LIMP_HOME' ? 'crit' : e.to === 'DEGRADED' ? 'warn' : 'good';
      return { ic: MODE_INFO[e.to]?.icon || 'i-warn', cls, html: [`ECU mode `, el('b', { text: `${e.from} → ${e.to}` })], sub: MODE_INFO[e.to]?.hint };
    }
    case 'fault':
      return { ic: 'i-bolt', cls: 'info', html: ['Fault injected: ', el('b', { text: e.name }), ` (${Math.round(e.duration_ms / 1000)} s)`], sub: e.desc };
    case 'fault_clear':
      return { ic: 'i-bolt', cls: 'good', html: ['Injected faults stopped'] };
    case 'wdt':
      return { ic: 'i-cpu', cls: 'crit', html: ['Watchdog expired: task ', el('b', { text: e.task })], sub: 'Task missed its watchdog deadline' };
    case 'dtc_clear':
      return { ic: 'i-ok', cls: 'info', html: ['Fault memory cleared'], sub: 'UDS 0x14 ClearDiagnosticInformation' };
    case 'profile':
      return { ic: 'i-ok', cls: 'info', html: ['Driving profile: ', el('b', { text: e.profile })] };
    default:
      return null;
  }
}

function onEvent(e, live) {
  if (e.type === 'fault') S.faults[e.name] = { start: e.t, end: e.t + e.duration_ms };
  if (e.type === 'fault_clear') S.faults = {};
  if (e.type === 'profile') renderProfile(e.profile);

  const view = eventView(e);
  if (!view) return;
  const log = $('eventLog');
  if (log.firstElementChild?.classList.contains('empty')) log.replaceChildren();
  log.prepend(
    el('li', {},
      el('span', { class: 'ev-time', text: fmtEventTime(e.t) }),
      icon(view.ic, `ev-icon ${view.cls}`),
      el('span', { class: 'ev-text' }, ...view.html, view.sub ? el('small', { text: view.sub }) : null)),
  );
  while (log.children.length > 200) log.lastElementChild.remove();
  if (live && e.type === 'dtc_event' && e.event === 'CONFIRMED') toast(`${e.code} confirmed: ${e.desc}`);
}

function addConsole(text) {
  const pre = $('consoleLog');
  const level = /<err>/.test(text) ? 'lv-err' : /<wrn>/.test(text) ? 'lv-wrn' : /<inf>/.test(text) ? 'lv-inf' : '';
  pre.append(el('div', { class: level, text }));
  while (pre.childElementCount > 400) pre.firstElementChild.remove();
  if (S.logTab === 'console') pre.scrollTop = pre.scrollHeight;
}

// ---- Rendering: status & instruments --------------------------------------------

const gauges = {};
const charts = {};

function setSignal(id, state, tag) {
  const card = $(id);
  card.dataset.state = state || '';
  card.querySelector('.signal-tag').textContent = tag || '';
}

function meter(id, v, lo, hi) {
  $(id).style.width = `${Math.max(0, Math.min(100, ((v - lo) / (hi - lo)) * 100))}%`;
}

function renderInstruments() {
  const s = S.latest;
  if (!s) return;

  $('rpmValue').textContent = s.rpm.toLocaleString('en-US');
  gauges.rpm.set(s.rpm, s.rpm > 6200);
  $('speedValue').textContent = s.speed;
  gauges.speed.set(s.speed, false);
  $('gearValue').textContent = s.gear === 0 ? 'N' : s.gear;

  $('ectValue').textContent = s.ect.toFixed(1);
  $('ectRaw').textContent = `${s.ectMv} mV`;
  meter('ectMeter', s.ect, 20, 140);
  if (!s.ectOk) setSignal('sigEct', 'warn', 'SUBSTITUTE');
  else setSignal('sigEct', s.ect > 112 ? 'alert' : '', s.ect > 112 ? 'OVER LIMIT' : '');

  $('oilValue').textContent = s.oil.toFixed(2);
  meter('oilMeter', s.oil, 0, 6);
  setSignal('sigOil', s.rpm > 500 && s.oil < 0.5 ? 'alert' : '', s.rpm > 500 && s.oil < 0.5 ? 'LOW' : '');

  $('battValue').textContent = s.batt.toFixed(2);
  meter('battMeter', s.batt, 10, 18);
  const battBad = s.batt < 11.8 ? 'LOW' : s.batt > 15.5 ? 'HIGH' : '';
  setSignal('sigBatt', battBad ? 'warn' : '', battBad);

  $('tpsValue').textContent = s.tps;
  meter('tpsMeter', s.tps, 0, 100);
  setSignal('sigTps', s.mode === 'LIMP_HOME' ? 'warn' : '', s.mode === 'LIMP_HOME' ? 'LIMITED' : '');

  const mi = MODE_INFO[s.mode] || MODE_INFO.NORMAL;
  $('modeCard').dataset.mode = s.mode;
  $('modeIcon').setAttribute('href', `#${mi.icon}`);
  $('modeText').textContent = mi.text;
  $('modeHint').textContent = mi.hint;

  $('milCard').dataset.on = s.mil ? '1' : '0';
  $('milText').textContent = s.mil ? 'MIL on' : 'MIL off';

  $('uptime').textContent = fmtUptime(s.t);
  renderProfile(s.profile);
}

function renderProfile(profile) {
  for (const b of $('profileSeg').children) b.setAttribute('aria-checked', String(b.dataset.profile === profile));
}

function renderCharts() {
  const pts = (key) => S.samples.map((s) => ({ t: s.t, v: s[key] }));
  charts.rpm.setData(pts('rpm'), S.now, S.windowMs);
  charts.ect.setData(pts('ect'), S.now, S.windowMs);
  charts.oil.setData(pts('oil'), S.now, S.windowMs);
  charts.batt.setData(pts('batt'), S.now, S.windowMs);
}

function renderFaults() {
  for (const f of FAULTS) {
    const row = document.querySelector(`[data-fault="${f.name}"]`);
    const active = S.faults[f.name];
    const on = active && active.end > S.now;
    row.classList.toggle('is-active', !!on);
    row.querySelector('.btn').textContent = on ? `${Math.ceil((active.end - S.now) / 1000)} s` : 'Inject';
    row.querySelector('.fault-progress').style.width = on
      ? `${(100 * (active.end - S.now)) / (active.end - active.start)}%`
      : '0';
  }
}

// ---- Rendering: DTC table ---------------------------------------------------------

function renderDtcTable(table) {
  S.dtcTable = table;
  const body = $('dtcBody');
  body.replaceChildren();
  let active = 0;
  let stored = 0;
  const activeCodes = [];

  for (const d of table.dtcs) {
    const tf = d.st & ST.TF;
    if (tf) {
      active++;
      activeCodes.push(d.code);
    }
    if (d.st & (ST.CDTC | ST.PDTC)) stored++;
    const idle = !(d.st & (ST.TF | ST.PDTC | ST.CDTC | ST.TFSLC));

    const bits = el('span', { class: 'bits' });
    for (const [name, mask, cls] of BITS) {
      bits.append(el('span', { class: `bit ${d.st & mask ? `on ${cls}` : ''}`, text: name, title: name }));
    }
    const fdcPct = (Math.abs(d.fdc) / (d.fdc >= 0 ? 127 : 128)) * 50;
    const fdcBar = el('i', { class: d.fdc > 0 ? 'pos' : '', style: d.fdc >= 0 ? `left:50%;width:${fdcPct}%` : `right:50%;left:auto;width:${fdcPct}%` });

    const row = el('tr', { class: idle ? 'is-idle' : '', 'aria-selected': String(S.selectedDtc === d.code), tabindex: '0' },
      el('td', { class: 'dtc-code', text: d.code }),
      el('td', { class: 'dtc-desc', text: d.desc }),
      el('td', {}, el('span', { class: `sev sev-${d.sev}` }, icon(d.sev === 'critical' ? 'i-crit' : 'i-warn'), d.sev)),
      el('td', {}, bits),
      el('td', { class: 'num' }, el('span', { class: 'fdc' }, el('span', { class: 'fdc-bar' }, fdcBar), el('span', { class: 'fdc-num', text: d.fdc }))),
      el('td', { class: 'num', text: d.occ }),
      el('td', { class: 'num', text: d.occ ? fmtUptime(d.last) : '—' }),
    );
    const select = () => {
      S.selectedDtc = S.selectedDtc === d.code ? null : d.code;
      renderDtcTable(S.dtcTable);
    };
    row.addEventListener('click', select);
    row.addEventListener('keydown', (e) => (e.key === 'Enter' || e.key === ' ') && (e.preventDefault(), select()));
    body.append(row);
  }

  $('dtcActive').textContent = active;
  $('dtcStored').textContent = stored;
  $('dtcHint').textContent = activeCodes.length ? `Failing: ${activeCodes.join(', ')}` : stored ? 'Stored DTCs, no active failure' : 'Fault memory empty';
  renderFreeze();
}

function renderFreeze() {
  const panel = $('freezePanel');
  const d = S.dtcTable?.dtcs.find((x) => x.code === S.selectedDtc);
  if (!d) {
    panel.hidden = true;
    return;
  }
  panel.hidden = false;
  if (!d.ff) {
    panel.replaceChildren(el('h3', { text: `${d.code} · no freeze frame` }), el('p', { class: 'panel-sub', text: 'This DTC has not failed since the last clear.' }));
    return;
  }
  const f = d.ff;
  const item = (label, value) => el('div', {}, label, el('b', { text: value }));
  panel.replaceChildren(
    el('h3', { text: `${d.code} freeze frame · captured at ${fmtEventTime(f.t)}` }),
    el('div', { class: 'freeze-grid' },
      item('Engine speed', `${f.rpm} rpm`),
      item('Vehicle speed', `${f.speed} km/h`),
      item('Coolant temp', `${(f.ect / 10).toFixed(1)} °C`),
      item('Throttle', `${f.tps} %`),
      item('Oil pressure', `${(f.oil / 100).toFixed(2)} bar`),
      item('System voltage', `${(f.batt / 1000).toFixed(2)} V`),
      item('ECU mode', f.mode),
      item('Occurrences', String(d.occ))),
  );
}

// ---- Rendering: RTOS health ------------------------------------------------------

function renderHealth(h) {
  S.health = h;
  $('kCycles').textContent = h.cycles.toLocaleString('en-US');
  $('kJitter').textContent = `${h.jit_avg_us} µs`;
  $('kJitterMax').textContent = `avg · max ${h.jit_max_us} µs`;
  $('kMiss').textContent = h.miss;
  $('kOverruns').textContent = `${h.overruns} samples dropped (queue full)`;
  $('kWdt').textContent = h.wdt;
  $('kWdt').parentElement.classList.toggle('is-alert', h.wdt > 0);
  $('kMiss').parentElement.classList.toggle('is-alert', h.miss > 0);
  $('kQueue').textContent = `${h.q_hwm} / ${h.q_depth}`;
  meter('kQueueMeter', h.q_hwm, 0, h.q_depth);
  $('kQueueMeter').parentElement.parentElement.classList.toggle('is-full', h.q_hwm >= h.q_depth);

  const hostStacks = !S.boot || S.boot.board === 'demo' || String(S.boot.board).startsWith('native_sim');
  $('stackNote').hidden = !hostStacks;
  $('threadBody').replaceChildren(
    ...h.threads.map((t) =>
      el('tr', {},
        el('td', { text: t.name }),
        el('td', { class: 'num', text: t.prio }),
        el('td', { class: 'num', text: `${t.stack} B` }),
        el('td', { class: 'num', text: hostStacks || t.used == null ? 'n/a' : `${Math.round((100 * t.used) / t.stack)} %` }))),
  );
}

// ---- Commands ----------------------------------------------------------------------

async function send(body, okText) {
  try {
    await S.source.command(body);
    if (okText) toast(okText);
  } catch (err) {
    toast(`Command failed: ${err.message}`);
  }
}

function buildFaultList() {
  const list = $('faultList');
  for (const f of FAULTS) {
    const btn = el('button', { class: 'btn', type: 'button', text: 'Inject' });
    btn.addEventListener('click', () => {
      if (S.faults[f.name]?.end > S.now) return;
      const duration = Number($('faultDuration').value);
      send({ cmd: 'fault', name: f.name, duration }, `${f.label} injected`);
    });
    list.append(
      el('li', { class: 'fault', 'data-fault': f.name },
        el('div', {},
          el('div', { class: 'fault-name' }, f.label, el('span', { class: 'fault-dtc', text: `→ ${f.dtc}` })),
          el('div', { class: 'fault-desc', text: f.desc })),
        btn,
        el('span', { class: 'fault-progress' })),
    );
  }
}

// ---- Exports -------------------------------------------------------------------------

function download(name, type, content) {
  const url = URL.createObjectURL(new Blob([content], { type }));
  const a = el('a', { href: url, download: name });
  document.body.append(a);
  a.click();
  a.remove();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
}

function stamp() {
  return new Date().toISOString().slice(0, 19).replace(/[:T]/g, '-');
}

function exportCsv() {
  const head = 't_ms,rpm,speed_kmh,gear,throttle_pct,ect_c,ect_mv,ect_valid,oil_bar,batt_v,mode,mil,profile';
  const rows = S.samples.map((s) =>
    [s.t, s.rpm, s.speed, s.gear, s.tps, s.ect.toFixed(1), s.ectMv, s.ectOk ? 1 : 0, s.oil.toFixed(2), s.batt.toFixed(3), s.mode, s.mil ? 1 : 0, s.profile].join(','));
  download(`ecu-samples-${stamp()}.csv`, 'text/csv', [head, ...rows].join('\n'));
}

function exportDtcReport() {
  const decode = (st) => Object.entries(ST).filter(([, m]) => st & m).map(([k]) => k);
  const report = {
    generated: new Date().toISOString(),
    ecu: S.boot,
    uptime_ms: S.now,
    mode: S.latest?.mode,
    mil: S.latest?.mil,
    dtcs: (S.dtcTable?.dtcs || []).map((d) => ({ ...d, status_hex: `0x${d.st.toString(16).padStart(2, '0').toUpperCase()}`, status_bits: decode(d.st) })),
    health: S.health,
  };
  download(`ecu-dtc-report-${stamp()}.json`, 'application/json', JSON.stringify(report, null, 2));
}

// ---- Theme ---------------------------------------------------------------------------

function applyTheme(theme) {
  if (theme) document.documentElement.dataset.theme = theme;
  const dark = theme ? theme === 'dark' : matchMedia('(prefers-color-scheme: dark)').matches;
  $('themeBtn').querySelector('use').setAttribute('href', dark ? '#i-sun' : '#i-moon');
  for (const c of Object.values(charts)) c.draw();
}

// ---- Boot ----------------------------------------------------------------------------

function initUi() {
  gauges.rpm = new RadialGauge($('rpmGauge'), { min: 0, max: 8000, red: 6200, ticks: [0, 2000, 4000, 6000, 8000], tickScale: 1000 });
  gauges.speed = new RadialGauge($('speedGauge'), { min: 0, max: 240, ticks: [0, 60, 120, 180, 240] });

  const group = new HoverGroup();
  charts.rpm = new TrendChart($('chRpm'), { label: 'Engine speed', min: 0, max: 8000, unit: 'rpm', limits: [{ value: 6200, label: 'P0219 · 6200' }] }, group);
  charts.ect = new TrendChart($('chEct'), { label: 'Coolant temperature', min: 20, max: 140, unit: '°C', decimals: 1, limits: [{ value: 112, label: 'P0217 · 112 °C' }] }, group);
  charts.oil = new TrendChart($('chOil'), { label: 'Oil pressure', min: 0, max: 6, unit: 'bar', decimals: 1, ticks: 3, limits: [{ value: 0.5, label: 'P0524 · 0.5 bar', below: false }] }, group);
  charts.batt = new TrendChart($('chBatt'), { label: 'System voltage', min: 10, max: 18, unit: 'V', decimals: 1, limits: [{ value: 15.5, label: 'P0563 · 15.5 V' }, { value: 11.8, label: 'P0562 · 11.8 V', below: true }] }, group);

  buildFaultList();

  for (const b of $('profileSeg').children) {
    b.addEventListener('click', () => {
      renderProfile(b.dataset.profile);
      send({ cmd: 'profile', name: b.dataset.profile });
    });
  }

  const savedWindow = Number(storage('ecu.window')) || 60000;
  const setWindow = (ms) => {
    S.windowMs = ms;
    for (const b of $('windowSeg').children) b.setAttribute('aria-checked', String(Number(b.dataset.window) === ms));
    storage('ecu.window', String(ms));
    S.dirty = true;
  };
  for (const b of $('windowSeg').children) b.addEventListener('click', () => setWindow(Number(b.dataset.window)));
  setWindow(savedWindow);

  for (const b of $('logTabs').children) {
    b.addEventListener('click', () => {
      S.logTab = b.dataset.tab;
      for (const x of $('logTabs').children) x.setAttribute('aria-selected', String(x === b));
      $('eventLog').hidden = S.logTab !== 'events';
      $('consoleLog').hidden = S.logTab !== 'console';
      $('logSub').textContent = S.logTab === 'events'
        ? 'DTC transitions, mode changes, injected faults, watchdog'
        : 'Raw Zephyr log output (logging subsystem via the shell backend)';
      if (S.logTab === 'console') $('consoleLog').scrollTop = $('consoleLog').scrollHeight;
    });
  }

  $('clearDtcBtn').addEventListener('click', () => {
    S.selectedDtc = null;
    send({ cmd: 'clear_dtc' }, 'Fault memory cleared');
  });
  $('clearFaultsBtn').addEventListener('click', () => send({ cmd: 'clear_faults' }, 'Injected faults stopped'));
  $('exportCsvBtn').addEventListener('click', exportCsv);
  $('exportDtcBtn').addEventListener('click', exportDtcReport);

  $('themeBtn').addEventListener('click', () => {
    const cur = document.documentElement.dataset.theme || (matchMedia('(prefers-color-scheme: dark)').matches ? 'dark' : 'light');
    const next = cur === 'dark' ? 'light' : 'dark';
    storage('ecu.theme', next);
    applyTheme(next);
  });
  applyTheme(storage('ecu.theme'));
  matchMedia('(prefers-color-scheme: dark)').addEventListener('change', () => applyTheme(document.documentElement.dataset.theme));
}

function frame() {
  if (S.dirty) {
    S.dirty = false;
    renderInstruments();
    renderCharts();
    renderFaults();
  }
  requestAnimationFrame(frame);
}

async function main() {
  initUi();
  const kind = await pickSource();
  S.live = kind === 'live';
  if (S.live) {
    setLink('starting', 'Connecting…');
    S.source = new LiveSource(handle);
  } else {
    setLink('demo', kind === 'demo-no-fw' ? 'Demo · no firmware' : 'Demo · browser sim');
    $('consoleLog').append(el('div', { text: 'The Zephyr console is available when the dashboard is connected to the firmware (node server.js).' }));
    S.source = new DemoSource(handle);
  }
  S.source.start();
  requestAnimationFrame(frame);

  // Deep link for presentations, e.g. ?demo&profile=highway&fault=overheat
  const params = new URLSearchParams(location.search);
  if (params.get('profile')) send({ cmd: 'profile', name: params.get('profile') });
  const fault = FAULTS.find((f) => f.name === params.get('fault'));
  if (fault) setTimeout(() => send({ cmd: 'fault', name: fault.name, duration: 20 }), 2000);
}

main();
