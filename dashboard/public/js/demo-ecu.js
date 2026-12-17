/**
 * Browser port of the ECU firmware, used when no Zephyr target is connected
 * (static hosting, GitHub Pages, quick look). It mirrors firmware/src:
 * plant model, ECT conversion, monitors with hysteresis, DTC manager with
 * UDS status bits, modes and the task watchdog, and emits exactly the same
 * telemetry messages (docs/PROTOCOL.md).
 */

const PERIOD_MS = 100;
const TELEMETRY_MS = 200;
const HEALTH_MS = 1000;
const WDT_MS = 1000;
const AGING_MS = 60000;
const QUEUE_DEPTH = 16;

const ST = { TF: 1, TFTOC: 2, PDTC: 4, CDTC: 8, TNCSLC: 16, TFSLC: 32, TNCTOC: 64, WIR: 128 };

const DTC_DEFS = [
  { code: 'P0118', desc: 'ECT sensor circuit high (open circuit)', sev: 'warning', fail: 5, pass: 10, confirm: 1000 },
  { code: 'P0217', desc: 'Engine coolant over-temperature', sev: 'critical', fail: 5, pass: 20, confirm: 1000 },
  { code: 'P0219', desc: 'Engine overspeed condition', sev: 'warning', fail: 3, pass: 10, confirm: 500 },
  { code: 'P0524', desc: 'Engine oil pressure too low', sev: 'critical', fail: 5, pass: 10, confirm: 500 },
  { code: 'P0562', desc: 'System voltage low', sev: 'warning', fail: 10, pass: 10, confirm: 2000 },
  { code: 'P0563', desc: 'System voltage high', sev: 'warning', fail: 10, pass: 10, confirm: 2000 },
  { code: 'P0606', desc: 'Control module processor fault (watchdog)', sev: 'critical', fail: 1, pass: 50, confirm: 0 },
];

const FAULT_DESC = {
  overheat: 'Water pump failure -> coolant over-temperature',
  oil_leak: 'Oil pump failure -> low oil pressure',
  alternator: 'Alternator not charging -> low voltage',
  regulator: 'Regulator failure -> over-voltage',
  overrev: 'Missed gear shift -> engine overspeed',
  ect_open: 'Coolant temp sensor wire open',
  hang: 'Diagnostic task hang -> watchdog timeout',
};

const PROFILES = {
  idle: { min: 0, max: 0, holdMin: 5, holdMax: 5, gain: 6, upshift: 2600, stop: 1 },
  city: { min: 25, max: 55, holdMin: 6, holdMax: 12, gain: 6, upshift: 2400, stop: 0.3 },
  highway: { min: 95, max: 130, holdMin: 10, holdMax: 20, gain: 5, upshift: 2600, stop: 0 },
  sport: { min: 40, max: 175, holdMin: 4, holdMax: 8, gain: 14, upshift: 5200, stop: 0.1 },
};

const GEAR_RATIO = [0, 120, 70, 48, 37, 30, 25];
const ECT_TABLE = [[-400, 4920], [-200, 4700], [0, 4150], [200, 3250], [400, 2280],
  [600, 1480], [800, 920], [1000, 560], [1200, 340], [1400, 210]];
const ECT_MV_MIN = 100;
const ECT_MV_MAX = 4950;

const clamp = (v, lo, hi) => (v < lo ? lo : v > hi ? hi : v);
const rand = (lo, hi) => lo + (hi - lo) * Math.random();
const lag = (v, target, tau, dt) => v + (target - v) * clamp(dt / tau, 0, 1);
const drag = (v) => 0.5 + 0.00025 * v * v;

function lerp(x, x0, x1, y0, y1) {
  return Math.trunc(y0 + ((x - x0) * (y1 - y0)) / (x1 - x0));
}

function ectMvToDc(mv) {
  const t = ECT_TABLE;
  if (mv >= t[0][1]) return t[0][0];
  for (let i = 1; i < t.length; i++) if (mv >= t[i][1]) return lerp(mv, t[i - 1][1], t[i][1], t[i - 1][0], t[i][0]);
  return t[t.length - 1][0];
}

function ectDcToMv(dc) {
  const t = ECT_TABLE;
  if (dc <= t[0][0]) return t[0][1];
  for (let i = 1; i < t.length; i++) if (dc <= t[i][0]) return lerp(dc, t[i - 1][0], t[i][0], t[i - 1][1], t[i][1]);
  return t[t.length - 1][1];
}

export class DemoEcu {
  constructor(emit) {
    this.emit = emit;
    this.timer = null;
  }

  start() {
    this.t = 0;
    this.seq = 0;
    this.profile = 'city';
    this.mode = 'NORMAL';
    this.faults = {};
    this.p = { speed: 0, rpm: 800, throttle: 0, gear: 0, ect: 40, oil: 150, batt: 12600, target: 0, hold: 3 };
    this.mon = { ectHot: false, overspeed: false, oilLow: false, battLow: false, battHigh: false };
    this.queue = [];
    this.hangUntil = 0;
    this.wdtTripped = false;
    this.wdtPending = false;
    this.lastFeed = 0;
    this.stats = { cycles: 0, miss: 0, overruns: 0, q_hwm: 0, wdt: 0 };
    this.latest = null;
    this.clearDtcs(false);
    this.emit({
      type: 'boot', t: 0, fw: '2.0.0-demo', zephyr: 'browser simulation', board: 'demo',
      period_ms: PERIOD_MS, wdt_ms: WDT_MS, aging_ms: AGING_MS,
    });
    this.timer = setInterval(() => this.tick(), PERIOD_MS);
  }

  stop() {
    clearInterval(this.timer);
  }

  /** Same command set as the server API. */
  command(body) {
    switch (body.cmd) {
      case 'fault': {
        const dur = (body.name === 'hang' ? Math.min(body.duration, 3) : body.duration) * 1000;
        this.faults[body.name] = this.t + dur;
        this.emit({ type: 'fault', t: this.t, name: body.name, desc: FAULT_DESC[body.name], duration_ms: dur });
        break;
      }
      case 'clear_faults':
        this.faults = {};
        this.emit({ type: 'fault_clear', t: this.t });
        break;
      case 'clear_dtc':
        this.clearDtcs(true);
        break;
      case 'profile':
        this.profile = body.name;
        this.emit({ type: 'profile', t: this.t, profile: body.name });
        break;
      default:
        break;
    }
  }

  active(name) {
    return (this.faults[name] || 0) > this.t;
  }

  // ---- Fault memory (mirror of dtc.c) -------------------------------------------

  clearDtcs(notify) {
    this.dtcs = DTC_DEFS.map(() => ({ st: ST.TNCSLC | ST.TNCTOC, fdc: 0, occ: 0, first: 0, last: 0, since: 0, healed: 0, ff: null }));
    if (notify) {
      this.emit({ type: 'dtc_clear', t: this.t });
      this.emitTable();
    }
  }

  report(i, failed, ff) {
    const d = DTC_DEFS[i];
    const r = this.dtcs[i];
    const ev = [];
    r.st &= ~(ST.TNCSLC | ST.TNCTOC);
    if (failed) {
      r.fdc = Math.min(127, Math.max(r.fdc, 0) + Math.ceil(127 / d.fail));
      if (r.fdc === 127 && !(r.st & ST.TF)) {
        r.st |= ST.TF | ST.TFTOC | ST.PDTC | ST.TFSLC;
        r.occ++;
        r.since = this.t;
        if (!r.ff) {
          r.first = this.t;
          r.ff = ff;
        }
        ev.push('FAILED');
      }
      if (r.st & ST.TF) {
        r.last = this.t;
        if (!(r.st & ST.CDTC) && this.t - r.since >= d.confirm) {
          r.st |= ST.CDTC;
          ev.push('CONFIRMED');
        }
        if (r.st & ST.CDTC) r.st |= ST.WIR;
      }
    } else {
      r.fdc = Math.max(-128, Math.min(r.fdc, 0) - Math.ceil(128 / d.pass));
      if (r.fdc === -128 && r.st & ST.TF) {
        r.st &= ~(ST.TF | ST.PDTC | ST.WIR);
        r.healed = this.t;
        ev.push('PASSED');
      }
      if (r.st & ST.CDTC && !(r.st & ST.TF) && this.t - r.healed >= AGING_MS) {
        r.st &= ~ST.CDTC;
        ev.push('AGED');
      }
    }
    for (const event of ev) {
      this.emit({ type: 'dtc_event', t: this.t, code: d.code, desc: d.desc, sev: d.sev, event, st: r.st });
    }
    return ev.length > 0;
  }

  mil() {
    return this.dtcs.some((r) => r.st & ST.WIR);
  }

  requiredMode() {
    let mode = 'NORMAL';
    this.dtcs.forEach((r, i) => {
      if (!(r.st & ST.TF)) return;
      if (DTC_DEFS[i].sev === 'critical') mode = 'LIMP_HOME';
      else if (mode === 'NORMAL') mode = 'DEGRADED';
    });
    return mode;
  }

  // ---- Tasks ------------------------------------------------------------------------

  tick() {
    this.t += PERIOD_MS;
    this.sampler();
    this.diagnostics();
    this.watchdog();
    if (this.t % TELEMETRY_MS === 0 && this.latest) this.emit(this.latest);
    if (this.t % HEALTH_MS === 0) {
      this.emitHealth();
      this.emitTable();
    }
  }

  sampler() {
    const p = this.p;
    const dt = PERIOD_MS / 1000;
    const cal = PROFILES[this.profile];
    const limp = this.mode === 'LIMP_HOME';
    const overrev = this.active('overrev');

    p.hold -= dt;
    if (p.hold <= 0) {
      p.target = Math.random() < cal.stop ? 0 : rand(cal.min, cal.max);
      p.hold = rand(cal.holdMin, cal.holdMax);
    }
    const err = p.target - p.speed;
    let brake = 0;
    p.throttle = p.target > 0 ? (drag(p.speed) / 10) * 100 + cal.gain * err : 0;
    if (err < -3) {
      brake = clamp(-err * 0.8, 0, 8);
      p.throttle = 0;
    }
    if (overrev) {
      p.throttle = 100;
      brake = 0;
    }
    if (limp) p.throttle = Math.min(p.throttle, 25);
    p.throttle = clamp(p.throttle, 0, 100);

    const neutralRev = overrev && p.target === 0 && p.speed < 5;
    let accel = neutralRev ? 0 : (p.throttle / 100) * 10;
    accel -= p.speed > 0.1 ? drag(p.speed) + brake : 0;
    p.speed = clamp(p.speed + accel * dt, 0, 220);

    const upshift = limp ? 2500 : cal.upshift;
    if (p.speed < 3) p.gear = p.throttle > 0 && !neutralRev ? 1 : 0;
    else if (p.gear === 0) p.gear = 1;
    else if (overrev) p.gear = Math.min(p.gear, 2);
    else if (p.speed * GEAR_RATIO[p.gear] > upshift && p.gear < 6) p.gear++;
    else if (p.gear > 1 && p.speed * GEAR_RATIO[p.gear] < 1300) p.gear--;

    let rpmT;
    if (neutralRev) rpmT = 800 + p.throttle * 62;
    else if (p.gear === 0 || p.speed < 5) rpmT = 800 + p.throttle * 22;
    else rpmT = Math.max(800, p.speed * GEAR_RATIO[p.gear]);
    if (limp) rpmT = Math.min(rpmT, 3000);
    rpmT = Math.min(rpmT, 7000);
    p.rpm = lag(p.rpm, rpmT, 0.15, dt) + rand(-15, 15);

    p.ect = this.active('overheat') ? lag(p.ect, 128, 4, dt) : lag(p.ect, 88 + 0.07 * p.throttle, 10, dt);

    let oilT = p.rpm < 300 ? 0 : 60 + 0.065 * p.rpm - 0.4 * (p.ect - 90);
    if (this.active('oil_leak')) oilT = 20;
    p.oil = lag(p.oil, clamp(oilT, 0, 600), 0.4, dt);

    let battT = p.rpm > 500 ? 14100 - 2 * p.throttle : 12600;
    let tau = 2;
    if (this.active('alternator')) {
      battT = 11200;
      tau = 3;
    } else if (this.active('regulator')) battT = 16300;
    p.batt = lag(p.batt, battT, tau, dt);

    let ectMv = ectDcToMv(Math.trunc(p.ect * 10)) + rand(-4, 4);
    if (this.active('ect_open')) ectMv = 4985 + rand(-4, 4);

    const s = {
      t: this.t, seq: this.seq++, rpm: Math.round(p.rpm), speed: Math.round(p.speed), gear: p.gear,
      tps: Math.round(p.throttle), ect_mv: Math.round(clamp(ectMv, 0, 5000)),
      oil: Math.round(clamp(p.oil + rand(-2, 2), 0, 1000)), batt: Math.round(p.batt + rand(-25, 25)),
    };
    this.stats.cycles++;
    if (this.queue.length >= QUEUE_DEPTH) this.stats.overruns++;
    else this.queue.push(s);
    this.stats.q_hwm = Math.max(this.stats.q_hwm, this.queue.length);
  }

  diagnostics() {
    if (this.active('hang')) {
      this.hangUntil = this.faults.hang;
      delete this.faults.hang;
    }
    if (this.t < this.hangUntil) return; // task blocked: no feed, queue fills up
    this.lastFeed = this.t;
    if (this.wdtTripped) this.wdtTripped = false;

    while (this.queue.length) this.process(this.queue.shift());
  }

  watchdog() {
    if (!this.wdtTripped && this.t - this.lastFeed >= WDT_MS) {
      this.wdtTripped = true;
      this.wdtPending = true;
      this.stats.wdt++;
      this.emit({ type: 'wdt', t: this.t, task: 'diag' });
    }
  }

  process(s) {
    const above = (k, v, on, off) => (this.mon[k] = this.mon[k] ? v > off : v > on);
    const below = (k, v, on, off) => (this.mon[k] = this.mon[k] ? v < off : v < on);
    const ectOk = s.ect_mv >= ECT_MV_MIN && s.ect_mv <= ECT_MV_MAX;
    s.ect = ectOk ? ectMvToDc(s.ect_mv) : 900;
    const running = s.rpm > 500;
    const ff = { t: s.t, ect: s.ect, rpm: s.rpm, speed: s.speed, oil: s.oil, batt: s.batt, tps: s.tps, mode: this.mode };
    let changed = false;

    changed |= this.report(0, s.ect_mv > ECT_MV_MAX, ff);
    if (ectOk) changed |= this.report(1, above('ectHot', s.ect, 1120, 1050), ff);
    changed |= this.report(2, above('overspeed', s.rpm, 6200, 6000), ff);
    if (running) {
      changed |= this.report(3, below('oilLow', s.oil, 50, 70), ff);
      changed |= this.report(4, below('battLow', s.batt, 11800, 12200), ff);
    }
    changed |= this.report(5, above('battHigh', s.batt, 15500, 15000), ff);
    changed |= this.report(6, this.wdtPending, ff);
    this.wdtPending = false;

    const mode = this.requiredMode();
    if (mode !== this.mode) {
      this.emit({ type: 'mode', t: s.t, from: this.mode, to: mode });
      this.mode = mode;
    }
    if (changed) this.emitTable();
    this.latest = {
      type: 'sample', ...s, ect_ok: ectOk ? 1 : 0, mode: this.mode, mil: this.mil() ? 1 : 0, profile: this.profile,
    };
  }

  emitTable() {
    this.emit({
      type: 'dtc_table', t: this.t, mil: this.mil() ? 1 : 0,
      dtcs: DTC_DEFS.map((d, i) => {
        const r = this.dtcs[i];
        const row = { code: d.code, desc: d.desc, sev: d.sev, st: r.st, fdc: r.fdc, occ: r.occ, first: r.first, last: r.last };
        if (r.ff) row.ff = r.ff;
        return row;
      }),
    });
  }

  emitHealth() {
    const s = this.stats;
    this.emit({
      type: 'health', t: this.t, cycles: s.cycles, period_us: PERIOD_MS * 1000, jit_avg_us: 0, jit_max_us: 0,
      miss: s.miss, overruns: s.overruns, q_hwm: s.q_hwm, q_depth: QUEUE_DEPTH, wdt: s.wdt, diag_to: 0, evt_drop: 0,
      threads: [
        { name: 'sampler', prio: 2, stack: 2048 },
        { name: 'diag', prio: 3, stack: 2048 },
        { name: 'telemetry', prio: 8, stack: 3072 },
        { name: 'shell_uart', prio: 14, stack: 3072 },
        { name: 'idle', prio: 15, stack: 256 },
      ],
    });
  }
}
