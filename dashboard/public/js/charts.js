/**
 * Lightweight canvas charts (no dependency).
 *
 * TrendChart: one signal over a sliding time window, fixed y-range,
 * labelled limit lines, 10 % area wash, and a crosshair that is shared by
 * every chart in the same HoverGroup.
 *
 * RadialGauge: SVG arc gauge with a red zone.
 */

const css = (name) => getComputedStyle(document.documentElement).getPropertyValue(name).trim();

/** Keeps the crosshair time in sync across charts. */
export class HoverGroup {
  constructor() {
    this.charts = new Set();
    this.t = null;
  }

  add(chart) {
    this.charts.add(chart);
  }

  set(t) {
    this.t = t;
    for (const c of this.charts) c.draw();
  }
}

export class TrendChart {
  /**
   * @param {HTMLElement} host   element that receives the canvas
   * @param {object} opts        { min, max, unit, decimals, scale, limits: [{value, label}], ticks }
   * @param {HoverGroup} group
   */
  constructor(host, opts, group) {
    this.host = host;
    this.opts = { decimals: 0, scale: 1, limits: [], ticks: 4, ...opts };
    this.group = group;
    this.points = [];
    this.windowMs = 60000;
    this.now = 0;

    this.canvas = document.createElement('canvas');
    this.canvas.setAttribute('role', 'img');
    this.canvas.setAttribute('aria-label', opts.label || 'trend chart');
    host.appendChild(this.canvas);
    this.tip = document.createElement('div');
    this.tip.className = 'chart-tip';
    this.tip.hidden = true;
    host.appendChild(this.tip);

    group.add(this);
    new ResizeObserver(() => this.resize()).observe(host);
    this.canvas.addEventListener('pointermove', (e) => this.onHover(e));
    this.canvas.addEventListener('pointerleave', () => group.set(null));
    this.resize();
  }

  resize() {
    const r = this.host.getBoundingClientRect();
    const dpr = window.devicePixelRatio || 1;
    this.w = Math.max(100, r.width);
    this.h = Math.max(80, r.height);
    this.canvas.width = Math.round(this.w * dpr);
    this.canvas.height = Math.round(this.h * dpr);
    this.canvas.style.width = `${this.w}px`;
    this.canvas.style.height = `${this.h}px`;
    this.ctx = this.canvas.getContext('2d');
    this.ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    this.draw();
  }

  setData(points, now, windowMs) {
    this.points = points;
    this.now = now;
    this.windowMs = windowMs;
    this.draw();
  }

  get plot() {
    return { l: 44, r: this.w - 10, t: 10, b: this.h - 22 };
  }

  x(t) {
    const p = this.plot;
    return p.l + ((t - (this.now - this.windowMs)) / this.windowMs) * (p.r - p.l);
  }

  y(v) {
    const p = this.plot;
    const { min, max } = this.opts;
    return p.b - ((Math.min(Math.max(v, min), max) - min) / (max - min)) * (p.b - p.t);
  }

  fmt(v) {
    return (v / this.opts.scale).toFixed(this.opts.decimals);
  }

  onHover(e) {
    const rect = this.canvas.getBoundingClientRect();
    const p = this.plot;
    const px = e.clientX - rect.left;
    if (px < p.l || px > p.r) return this.group.set(null);
    this.group.set(this.now - this.windowMs + ((px - p.l) / (p.r - p.l)) * this.windowMs);
  }

  nearest(t) {
    let best = null;
    for (const pt of this.points) {
      if (!best || Math.abs(pt.t - t) < Math.abs(best.t - t)) best = pt;
    }
    return best;
  }

  draw() {
    const { ctx, w, h } = this;
    if (!ctx) return;
    const p = this.plot;
    const { min, max, ticks } = this.opts;
    const line = css('--series-1');
    const grid = css('--grid');
    const axis = css('--text-muted');
    const font = `11px ${css('--font-sans')}`;

    ctx.clearRect(0, 0, w, h);
    ctx.font = font;
    ctx.lineWidth = 1;

    // Gridlines and y ticks.
    ctx.textAlign = 'right';
    ctx.textBaseline = 'middle';
    for (let i = 0; i <= ticks; i++) {
      const v = min + ((max - min) * i) / ticks;
      const y = Math.round(this.y(v)) + 0.5;
      ctx.strokeStyle = grid;
      ctx.beginPath();
      ctx.moveTo(p.l, y);
      ctx.lineTo(p.r, y);
      ctx.stroke();
      ctx.fillStyle = axis;
      ctx.fillText(this.fmt(v), p.l - 6, y);
    }

    // X ticks every 15 s, as relative time.
    ctx.textAlign = 'center';
    ctx.textBaseline = 'top';
    const step = this.windowMs >= 120000 ? 30000 : 15000;
    for (let s = 0; s <= this.windowMs; s += step) {
      const x = this.x(this.now - s);
      ctx.fillStyle = axis;
      ctx.fillText(s === 0 ? 'now' : `-${s / 1000}s`, Math.min(Math.max(x, p.l + 10), p.r - 12), p.b + 6);
    }

    // Limit lines (reference, not data): critical hue, labelled in text ink.
    for (const lim of this.opts.limits) {
      const y = Math.round(this.y(lim.value)) + 0.5;
      ctx.strokeStyle = css('--status-critical');
      ctx.globalAlpha = 0.7;
      ctx.beginPath();
      ctx.moveTo(p.l, y);
      ctx.lineTo(p.r, y);
      ctx.stroke();
      ctx.globalAlpha = 1;
      ctx.fillStyle = css('--text-secondary');
      // Left side: the oldest data is there, newest values stay unobstructed.
      ctx.textAlign = 'left';
      ctx.textBaseline = lim.below ? 'top' : 'bottom';
      ctx.fillText(lim.label, p.l + 6, lim.below ? y + 3 : y - 3);
    }

    const pts = this.points.filter((pt) => pt.t >= this.now - this.windowMs - 1000);
    if (pts.length > 1) {
      ctx.save();
      ctx.beginPath();
      ctx.rect(p.l, p.t - 2, p.r - p.l, p.b - p.t + 4);
      ctx.clip();

      // Area wash.
      ctx.beginPath();
      ctx.moveTo(this.x(pts[0].t), p.b);
      for (const pt of pts) ctx.lineTo(this.x(pt.t), this.y(pt.v));
      ctx.lineTo(this.x(pts[pts.length - 1].t), p.b);
      ctx.closePath();
      ctx.fillStyle = line;
      ctx.globalAlpha = 0.1;
      ctx.fill();
      ctx.globalAlpha = 1;

      // Line.
      ctx.beginPath();
      pts.forEach((pt, i) => (i ? ctx.lineTo(this.x(pt.t), this.y(pt.v)) : ctx.moveTo(this.x(pt.t), this.y(pt.v))));
      ctx.strokeStyle = line;
      ctx.lineWidth = 2;
      ctx.lineJoin = 'round';
      ctx.lineCap = 'round';
      ctx.stroke();
      ctx.restore();

      // End dot with surface ring.
      const last = pts[pts.length - 1];
      this.dot(this.x(last.t), this.y(last.v), line);
    }

    // Crosshair + tooltip.
    const ht = this.group.t;
    const hit = ht != null ? this.nearest(ht) : null;
    if (hit && hit.t >= this.now - this.windowMs) {
      const x = Math.round(this.x(hit.t)) + 0.5;
      ctx.strokeStyle = css('--text-muted');
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.moveTo(x, p.t);
      ctx.lineTo(x, p.b);
      ctx.stroke();
      this.dot(x, this.y(hit.v), line);
      this.tip.hidden = false;
      this.tip.textContent = `${this.fmt(hit.v)} ${this.opts.unit} · ${((hit.t - this.now) / 1000).toFixed(1)} s`;
      const tw = this.tip.offsetWidth;
      this.tip.style.left = `${Math.min(Math.max(x - tw / 2, 0), w - tw)}px`;
      this.tip.style.top = '0px';
    } else {
      this.tip.hidden = true;
    }
  }

  dot(x, y, color) {
    const { ctx } = this;
    ctx.beginPath();
    ctx.arc(x, y, 6, 0, Math.PI * 2);
    ctx.fillStyle = css('--surface-1');
    ctx.fill();
    ctx.beginPath();
    ctx.arc(x, y, 4, 0, Math.PI * 2);
    ctx.fillStyle = color;
    ctx.fill();
  }
}

/** SVG arc gauge (240 degree sweep). */
export class RadialGauge {
  /**
   * @param {HTMLElement} host
   * @param {object} opts { min, max, red, ticks: number[], tickScale }
   */
  constructor(host, opts) {
    this.opts = opts;
    const NS = 'http://www.w3.org/2000/svg';
    const svg = document.createElementNS(NS, 'svg');
    svg.setAttribute('viewBox', '0 0 200 170');
    svg.setAttribute('aria-hidden', 'true');
    svg.classList.add('gauge-svg');

    const mk = (cls, d) => {
      const el = document.createElementNS(NS, 'path');
      el.setAttribute('class', cls);
      el.setAttribute('d', d);
      svg.appendChild(el);
      return el;
    };

    this.cx = 100;
    this.cy = 100;
    this.r = 80;
    mk('gauge-track', this.arc(opts.min, opts.max));
    if (opts.red != null) mk('gauge-red', this.arc(opts.red, opts.max));
    this.value = mk('gauge-arc', this.arc(opts.min, opts.min));

    for (const t of opts.ticks || []) {
      const a = this.angle(t);
      const [x1, y1] = this.pt(a, this.r - 14);
      const label = document.createElementNS(NS, 'text');
      label.setAttribute('x', x1.toFixed(1));
      label.setAttribute('y', (y1 + 4).toFixed(1));
      label.setAttribute('class', 'gauge-tick');
      label.textContent = String(t / (opts.tickScale || 1));
      svg.appendChild(label);
    }
    host.prepend(svg);
  }

  angle(v) {
    const { min, max } = this.opts;
    const f = (Math.min(Math.max(v, min), max) - min) / (max - min);
    return (-210 + 240 * f) * (Math.PI / 180);
  }

  pt(a, r) {
    return [this.cx + r * Math.cos(a), this.cy + r * Math.sin(a)];
  }

  arc(from, to) {
    const a0 = this.angle(from);
    const a1 = this.angle(to);
    const [x0, y0] = this.pt(a0, this.r);
    const [x1, y1] = this.pt(a1, this.r);
    const large = a1 - a0 > Math.PI ? 1 : 0;
    return `M ${x0.toFixed(2)} ${y0.toFixed(2)} A ${this.r} ${this.r} 0 ${large} 1 ${x1.toFixed(2)} ${y1.toFixed(2)}`;
  }

  set(v, alert) {
    this.value.setAttribute('d', this.arc(this.opts.min, Math.max(v, this.opts.min + 0.0001)));
    this.value.classList.toggle('is-alert', !!alert);
  }
}
