/* Graphest Web — zero-build, dependency-free frontend for the graphest plotting backend.
 * Talks to the same-origin HTTP API documented in README.md:
 *   GET  /api/health    GET /api/examples
 *   POST /api/parse     POST /api/render (returns a transparent RGBA PNG)
 * No CDN, no frameworks, no build step. Everything is drawn with canvas 2D.
 */
(() => {
  'use strict';

  // ---------------------------------------------------------------- constants
  const API = {
    health: '/api/health',
    parse: '/api/parse',
    render: '/api/render',
    stream: '/api/render-stream',
    examples: '/api/examples',
  };
  const DEFAULT_VIEW = { xmin: -10, xmax: 10, ymin: -10, ymax: 10 };
  const DEFAULT_RELATION = 'y = sin(x)';
  const PALETTE = ['#2f5fd0', '#d9480f', '#0b7285', '#7048e8', '#2b8a3e', '#c2255c', '#e03131', '#e8590c'];
  const FALLBACK_EXAMPLES = [
    { name: '正弦波', relation: 'y = sin(x)' },
    { name: '抛物线', relation: 'y = x^2' },
    { name: '单位圆', relation: 'x^2 + y^2 = 1' },
    { name: 'sinc 函数', relation: 'y = sin(x) / x' },
    { name: '椭圆', relation: 'x^2/4 + y^2/9 = 1' },
    { name: '高斯曲线', relation: 'y = exp(-x^2)' },
    { name: '双曲线', relation: 'x y = 1' },
    { name: '心形线（极坐标）', relation: 'r = 1 - cos(θ)' },
    { name: '旋轮线（参数）', relation: 'x = t - sin(t) ∧ y = 1 - cos(t)' },
    { name: '并集关系', relation: 'y = sin(x) ∨ x^2 + y^2 = 1' },
  ];
  const TYPE_LABELS = {
    implicit: '隐式关系',
    explicit_x: '显式 x = f(y)',
    explicit_y: '显式 y = f(x)',
    parametric: '参数关系',
  };
  const RENDER_DEBOUNCE_MS = 120;   // re-render this long after pan/zoom stops
  const PARSE_DEBOUNCE_MS = 300;
  const PARSE_TIMEOUT_MS = 8000;
  // The client timeout always stays a little above the native render budget so
  // the core can return its partial (timeout) image instead of an HTTP error.
  const PREVIEW_RENDER_TIMEOUT_MS = 12000;
  const PREVIEW_CLIENT_TIMEOUT_MS = 18000;
  // Upstream zoom model (common/constants.ts): at zoom level z one coordinate
  // length spans 2^z CSS pixels, so the visible span is cssSize * 2^-z.
  const LEAFLET_Z_OFFSET = 512;
  const INITIAL_ZOOM_LEVEL = 6;
  const MIN_ZOOM_LEVEL = -LEAFLET_Z_OFFSET;
  const MAX_ZOOM_LEVEL = 1023 - LEAFLET_Z_OFFSET;
  const MAX_PIXEL_COORDINATE = Math.pow(2, 53);
  const DPR_CAP = 2;
  const EXPORT_RENDER_TIMEOUT_MS = 60000;  // export requests get their own, longer timeout
  const EXPORT_TIMEOUT_MS = 65000;
  const EXPORT_CONCURRENCY_MAX = 4; // parallel export renders, capped to keep the UI responsive
  const EXPORT_SETTINGS_KEY = 'graphest.web.export.v1';
  const STORAGE_KEY = 'graphest.web.doc.v1';
  const THEME_KEY = 'graphest.web.theme';
  const SETTINGS_KEY = 'graphest.web.settings.v1';
  const DEFAULT_FILENAME = 'Untitled.graphest';
  const HELP_URLS = {
    guide: 'https://unageek.github.io/graphest/guide/',
    releases: 'https://github.com/unageek/graphest/releases',
    examples: 'https://github.com/unageek/graphest/blob/main/Examples.md',
  };
  const MONO = 'ui-monospace, Cascadia Mono, Consolas, monospace';

  // ---------------------------------------------------------------- settings
  // Mirrors upstream common/settings.ts: cpuLimit (cores), memoryLimit (GB) and
  // renderingParallelism (relations rendered at once; null means "default").
  function systemInfo() {
    const hc = (typeof navigator !== 'undefined' && navigator.hardwareConcurrency) || 4;
    // deviceMemory is Chrome's coarse (GB) estimate; browsers without it get a safe default.
    const mem = (typeof navigator !== 'undefined' && navigator.deviceMemory) || 8;
    return { logicalCores: clamp(Math.round(hc), 1, 64), memory: clamp(Math.round(mem), 1, 64) };
  }

  function defaultSettings() { return { cpuLimit: 4, memoryLimit: 2, renderingParallelism: null }; }

  function maxRenderingParallelism() {
    const si = systemInfo();
    return Math.max(1, Math.min(si.logicalCores, si.memory));
  }

  function defaultRenderingParallelism() {
    const si = systemInfo();
    return Math.max(1, Math.min(si.logicalCores, Math.floor(si.memory / 2)));
  }

  // Applies the upstream zod schema: ints >= 1, each clamped to what this
  // machine can do; anything invalid falls back to the default.
  function sanitizeSettings(raw) {
    const out = defaultSettings();
    if (!raw || typeof raw !== 'object') return out;
    const si = systemInfo();
    if (typeof raw.cpuLimit === 'number' && isFinite(raw.cpuLimit)) {
      out.cpuLimit = clamp(Math.round(raw.cpuLimit), 1, si.logicalCores);
    }
    if (typeof raw.memoryLimit === 'number' && isFinite(raw.memoryLimit)) {
      out.memoryLimit = clamp(Math.round(raw.memoryLimit), 1, si.memory);
    }
    if (typeof raw.renderingParallelism === 'number' && isFinite(raw.renderingParallelism)) {
      out.renderingParallelism = clamp(Math.round(raw.renderingParallelism), 1, maxRenderingParallelism());
    }
    return out;
  }

  let appSettings = { cpuLimit: 4, memoryLimit: 2, renderingParallelism: null };

  function loadSettings() {
    try {
      appSettings = sanitizeSettings(JSON.parse(localStorage.getItem(SETTINGS_KEY) || 'null'));
    } catch (e) {
      appSettings = defaultSettings();
    }
    return appSettings;
  }

  function saveSettings() {
    try { localStorage.setItem(SETTINGS_KEY, JSON.stringify(appSettings)); } catch (e) { /* ignore */ }
  }

  function renderingParallelism() {
    return appSettings.renderingParallelism || defaultRenderingParallelism();
  }

  function exportConcurrency() {
    return clamp(renderingParallelism(), 1, EXPORT_CONCURRENCY_MAX);
  }

  // Backend accepts threads 1..32; stay well inside that and inside the CPU budget.
  function maxThreads() {
    return clamp(Math.min(systemInfo().logicalCores, 8, appSettings.cpuLimit), 1, 32);
  }

  function previewThreads() { return Math.min(4, maxThreads()); }

  function memoryLimitMb() { return clamp(Math.round(appSettings.memoryLimit) * 1024, 64, 65536); }

  // Upstream reserves JOB_MEM_LIMIT (64 MiB) per running job, so the memory
  // limit caps how many renders may be in flight; the CPU limit caps the same
  // number of *active* jobs.
  const JOB_MEM_LIMIT_MB = 64;

  function renderConcurrency() {
    const byMemory = Math.max(1, Math.floor(memoryLimitMb() / JOB_MEM_LIMIT_MB));
    return clamp(Math.min(appSettings.cpuLimit, byMemory), 1, 16);
  }

  const renderSlots = { active: 0, waiters: [] };

  function acquireRenderSlot() {
    if (renderSlots.active < renderConcurrency()) {
      renderSlots.active++;
      return Promise.resolve();
    }
    return new Promise((resolve) => renderSlots.waiters.push(resolve));
  }

  function releaseRenderSlot() {
    const next = renderSlots.waiters.shift();
    if (next) next(); // hand the slot straight to the next waiter
    else renderSlots.active = Math.max(0, renderSlots.active - 1);
  }

  // ---------------------------------------------------------------- dom state
  const $ = (id) => document.getElementById(id);
  const canvas = $('graph');
  const ctx = canvas.getContext('2d');

  const state = {
    relations: [],
    view: { ...DEFAULT_VIEW },
    showMajorGrid: true,
    showMinorGrid: true,
    showAxes: true,
    theme: 'light',
    // Graph colours from the document (upstream document.ts background/foreground).
    // null means "follow the current theme".
    graphBackground: null,
    graphForeground: null,
    highRes: true,
    filename: null,
    dirty: false,
    seq: 0,
    parse: { text: '', ok: false, type: null, error: null },
  };

  let cssW = 0, cssH = 0, dpr = 1;
  let uid = 0;
  let renderTimer = null;
  let parseTimer = null;
  let parseController = null;
  let relationEditor = null;
  let saveTimer = null;
  const themeVars = {};

  // ---------------------------------------------------------------- utils
  const clamp = (v, lo, hi) => Math.min(hi, Math.max(lo, v));

  function fmt(v) {
    if (!isFinite(v)) return v > 0 ? '∞' : '-∞';
    if (Math.abs(v) < 1e-9) return '0';
    const a = Math.abs(v);
    if (a >= 1e6 || a < 1e-4) return v.toExponential(2).replace('e+', 'e');
    return parseFloat(v.toPrecision(6)).toString();
  }

  // Grid tick labels are exact multiples of the interval, so print the whole
  // decimal value (upstream renders BigNumberForGrid.toString() and swaps the
  // hyphen for U+2212). BigNumberForGrid uses EXPONENTIAL_AT = 5, hence the
  // 1e5 / 1e-4 thresholds.
  function fmtTick(v, step) {
    if (!isFinite(v)) return v > 0 ? '∞' : '−∞';
    if (Math.abs(v) < 1e-12) return '0';
    const a = Math.abs(v);
    let s;
    if (a >= 1e5 || a < 1e-4) {
      s = a.toExponential(2).replace(/\.?0+e/, 'e').replace('e+', 'e');
    } else {
      const decimals = step > 0 && step < 1 ? Math.min(15, Math.ceil(-Math.log10(step)) + 1) : 0;
      s = a.toFixed(decimals);
      if (s.indexOf('.') >= 0) s = s.replace(/0+$/, '').replace(/\.$/, '');
    }
    return (v < 0 ? '−' : '') + s;
  }

  // Upstream suggestGridIntervals() (gridRenderer.ts:69-87): the minor
  // interval is the smallest 1-2-5 decade step that is at least 20px wide and
  // the major interval sits two steps further up that sequence (4x or 5x).
  function gridIntervals(pxPerUnit) {
    const widthPerPixel = 1 / pxPerUnit;
    if (!(widthPerPixel > 0) || !isFinite(widthPerPixel)) return { step: 1, minor: null, skip: 0 };
    const mantissas = [1, 2, 5];
    const at = (level) => {
      const e = Math.floor(level / 3);
      return mantissas[level - 3 * e] * Math.pow(10, e);
    };
    let level = 3 * (Math.floor(Math.log10(widthPerPixel * 20)) - 1);
    for (;;) {
      const minor = at(level);
      if (minor / widthPerPixel >= 20) {
        const step = at(level + 2);
        return { step, minor, skip: Math.round(step / minor) };
      }
      level++;
    }
  }

  function sameView(a, b) {
    return !!a && !!b && a.xmin === b.xmin && a.xmax === b.xmax && a.ymin === b.ymin && a.ymax === b.ymax;
  }

  // Relation colours are any CSS colour string: #rgb, #rrggbb, #rrggbbaa and
  // rgb()/rgba(). The row edits them as a hex swatch plus an opacity slider, so
  // they are split into {hex, a} for the controls and rebuilt as a CSS string
  // for painting (upstream's ColourDialog does the same via Color.hexa()).
  const COLOR_RE = /^(#(?:[0-9a-fA-F]{3}|[0-9a-fA-F]{4}|[0-9a-fA-F]{6}|[0-9a-fA-F]{8})|rgba?\(\s*[\d.]+\s*,\s*[\d.]+\s*,\s*[\d.]+\s*(?:,\s*[\d.]+\s*)?\))$/;
  const RGB_RE = /^rgba?\(\s*([\d.]+)\s*,\s*([\d.]+)\s*,\s*([\d.]+)\s*(?:,\s*([\d.]+)\s*)?\)$/;

  function validColor(s) {
    return typeof s === 'string' && COLOR_RE.test(s.trim());
  }

  function colorParts(s) {
    const fallback = { hex: PALETTE[0], a: 1 };
    if (typeof s !== 'string') return fallback;
    const str = s.trim();
    const hexed = /^#([0-9a-fA-F]{3,8})$/.exec(str);
    if (hexed) {
      let h = hexed[1];
      if (h.length === 3 || h.length === 4) h = h.split('').map((c) => c + c).join('');
      const hex = ('#' + h.slice(0, 6)).toLowerCase();
      const a = h.length >= 8 ? parseInt(h.slice(6, 8), 16) / 255 : 1;
      return { hex, a: clamp(a, 0, 1) };
    }
    const rgb = RGB_RE.exec(str);
    if (rgb) {
      const hex = '#' + [rgb[1], rgb[2], rgb[3]]
        .map((v) => clamp(Math.round(Number(v)), 0, 255).toString(16).padStart(2, '0'))
        .join('');
      return { hex, a: rgb[4] === undefined ? 1 : clamp(Number(rgb[4]), 0, 1) };
    }
    return fallback;
  }

  // {hex, alpha} -> CSS colour string ('#rrggbb' when fully opaque).
  function rgbaString(hex, alpha) {
    const p = colorParts(hex);
    const a = clamp(typeof alpha === 'number' && isFinite(alpha) ? alpha : p.a, 0, 1);
    if (a >= 1) return p.hex;
    const n = [1, 3, 5].map((i) => parseInt(p.hex.slice(i, i + 2), 16));
    return 'rgba(' + n[0] + ', ' + n[1] + ', ' + n[2] + ', ' + Math.round(a * 1000) / 1000 + ')';
  }

  function nextColor() {
    const n = state.relations.length;
    return PALETTE[n % PALETTE.length];
  }

  // ------------------------------------------------- api layer (json + png)
  class ApiError extends Error {
    constructor(message, status, cancelled) {
      super(message);
      this.status = status;
      this.cancelled = !!cancelled;
    }
  }

  // fetch wrapper: JSON errors, non-200, timeout and abort are all ApiError.
  async function request(path, opts) {
    opts = opts || {};
    const ctrl = new AbortController();
    let timedOut = false;
    const onOuter = () => ctrl.abort();
    if (opts.signal) {
      if (opts.signal.aborted) ctrl.abort();
      else opts.signal.addEventListener('abort', onOuter, { once: true });
    }
    const timer = opts.timeoutMs > 0 ? setTimeout(() => { timedOut = true; ctrl.abort(); }, opts.timeoutMs) : null;
    try {
      const res = await fetch(path, {
        method: opts.method || 'GET',
        headers: opts.body ? { 'Content-Type': 'application/json' } : undefined,
        body: opts.body ? JSON.stringify(opts.body) : undefined,
        signal: ctrl.signal,
        cache: 'no-store',
      });
      if (!res.ok) {
        let msg = 'HTTP ' + res.status;
        try {
          const data = await res.json();
          if (data && data.error && data.error.message) msg = data.error.message;
        } catch (e) { /* non-json error body */ }
        throw new ApiError(msg, res.status);
      }
      return res;
    } catch (err) {
      if (err instanceof ApiError) throw err;
      if (err && err.name === 'AbortError') {
        throw new ApiError(timedOut ? '请求超时' : '请求已取消', 0, !timedOut);
      }
      throw new ApiError('网络错误：' + (err && err.message ? err.message : '无法连接后端'), 0);
    } finally {
      if (timer) clearTimeout(timer);
      if (opts.signal) opts.signal.removeEventListener('abort', onOuter);
    }
  }

  // ---------------------------------------------------------------- theme
  function refreshThemeVars() {
    const cs = getComputedStyle(document.documentElement);
    ['--grid-minor', '--grid-major', '--axis', '--canvas-bg', '--muted', '--faint'].forEach((k) => {
      themeVars[k] = cs.getPropertyValue(k).trim();
    });
  }

  function setTheme(theme, persist) {
    state.theme = theme === 'dark' ? 'dark' : 'light';
    document.documentElement.setAttribute('data-theme', state.theme);
    // persist === false keeps following the OS preference until the user picks.
    if (persist !== false) {
      try { localStorage.setItem(THEME_KEY, state.theme); } catch (e) { /* private mode */ }
    }
    refreshThemeVars();
    drawScene();
  }

  // The document carries the graph colours (upstream document.ts background and
  // foreground, edited in ColorsDialog). A null colour follows the theme; an
  // explicit one fades into the grid, axes and labels the way upstream's
  // Color.fade() calls do (GraphView.tsx:247-248).
  function graphBg() {
    return state.graphBackground || themeVars['--canvas-bg'] || (state.theme === 'dark' ? '#0d1117' : '#ffffff');
  }

  function graphFg() {
    return state.graphForeground || themeVars['--axis'] || (state.theme === 'dark' ? '#e6edf3' : '#000000');
  }

  function graphColorMap() {
    if (!state.graphBackground && !state.graphForeground) {
      return {
        '--canvas-bg': themeVars['--canvas-bg'],
        '--grid-minor': themeVars['--grid-minor'],
        '--grid-major': themeVars['--grid-major'],
        '--axis': themeVars['--axis'],
        '--muted': themeVars['--muted'],
      };
    }
    const fg = colorParts(graphFg()).hex;
    return {
      '--canvas-bg': graphBg(),
      '--grid-minor': rgbaString(fg, 0.06),
      '--grid-major': rgbaString(fg, 0.11),
      '--axis': rgbaString(fg, 0.55),
      '--muted': rgbaString(fg, 0.7),
    };
  }

  // ---------------------------------------------------------------- canvas geometry
  function resizeCanvas() {
    const wrap = $('canvas-wrap');
    const w = wrap.clientWidth, h = wrap.clientHeight;
    if (w < 2 || h < 2) return;
    dpr = Math.min(window.devicePixelRatio || 1, DPR_CAP);
    canvas.width = Math.round(w * dpr);
    canvas.height = Math.round(h * dpr);
    canvas.style.width = w + 'px';
    canvas.style.height = h + 'px';
    cssW = w; cssH = h;
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    // bitmaps were sized for the old canvas; drop them so nothing is drawn misaligned
    for (const rel of state.relations) { rel.bitmap = null; rel.mask = null; }
    drawScene();
    scheduleRender();
  }

  const screenX = (x) => (x - state.view.xmin) / (state.view.xmax - state.view.xmin) * cssW;
  const screenY = (y) => (state.view.ymax - y) / (state.view.ymax - state.view.ymin) * cssH;
  const worldX = (px) => state.view.xmin + px / cssW * (state.view.xmax - state.view.xmin);
  const worldY = (py) => state.view.ymax - py / cssH * (state.view.ymax - state.view.ymin);

  // ---------------------------------------------------------------- drawing
  function drawScene() {
    if (cssW < 2 || cssH < 2) return;
    ctx.clearRect(0, 0, cssW, cssH);
    const colors = graphColorMap();
    ctx.fillStyle = colors['--canvas-bg'] || '#ffffff';
    ctx.fillRect(0, 0, cssW, cssH);
    if (state.showMajorGrid || state.showMinorGrid || state.showAxes) {
      drawGridAndAxes(ctx, cssW, cssH, state.view, colors, {
        scale: 1, showMajorGrid: state.showMajorGrid, showMinorGrid: state.showMinorGrid, showAxes: state.showAxes,
      });
    }
    for (const rel of state.relations) {
      // Progressive renders paint while status === 'rendering'.
      if (!rel.visible || !rel.bitmap) continue;
      if (rel.status !== 'ok' && rel.status !== 'rendering') continue;
      if (!sameView(rel.tintBounds, state.view)) continue; // view moved: discard stale result
      drawRelationBitmap(rel, ctx, cssW, cssH, 1);
    }
    updateViewReadout();
    syncViewInputs();
  }

  // Generic grid painter, reused by both the preview and the export.
  // g: target context, w/h: canvas pixel size, v: world bounds,
  // colors: CSS-variable map, opts: {scale, showMajorGrid, showMinorGrid, showAxes}.
  function drawGridAndAxes(g, w, h, v, colors, opts) {
    opts = opts || {};
    const scale = opts.scale || 1;
    const fs = (n) => Math.max(6, n * scale);
    const mapX = (x) => (x - v.xmin) / (v.xmax - v.xmin) * w;
    const mapY = (y) => (v.ymax - y) / (v.ymax - v.ymin) * h;
    const pxPerUnitX = w / (v.xmax - v.xmin);
    const pxPerUnitY = h / (v.ymax - v.ymin);
    const { step, minor, skip } = gridIntervals(Math.min(pxPerUnitX, pxPerUnitY));
    const showMajor = opts.showMajorGrid !== false;
    const showMinor = opts.showMinorGrid !== false;
    g.lineWidth = 1;
    g.font = fs(11) + 'px ' + MONO;
    // Minor grid: dashed (upstream MINOR_GRID_LINE_DASH = [1, 1]) and skipping
    // the lines that a major line already covers.
    if (minor && showMinor) {
      g.strokeStyle = colors['--grid-minor'];
      g.setLineDash([1 * scale, 1 * scale]);
      g.beginPath();
      for (let i = Math.ceil(v.xmin / minor); i * minor <= v.xmax + 1e-9; i++) {
        if (showMajor && i % skip === 0) continue;
        const sx = Math.round(mapX(i * minor)) + 0.5;
        g.moveTo(sx, 0); g.lineTo(sx, h);
      }
      for (let i = Math.ceil(v.ymin / minor); i * minor <= v.ymax + 1e-9; i++) {
        if (showMajor && i % skip === 0) continue;
        const sy = Math.round(mapY(i * minor)) + 0.5;
        g.moveTo(0, sy); g.lineTo(w, sy);
      }
      g.stroke();
      g.setLineDash([]);
    }
    // major grid + tick values
    const xs = [], ys = [];
    if (showMajor) {
      g.strokeStyle = colors['--grid-major'];
      g.beginPath();
      for (let x = Math.ceil(v.xmin / step) * step; x <= v.xmax + 1e-9; x += step) {
        const sx = Math.round(mapX(x)) + 0.5;
        xs.push(x);
        g.moveTo(sx, 0); g.lineTo(sx, h);
      }
      for (let y = Math.ceil(v.ymin / step) * step; y <= v.ymax + 1e-9; y += step) {
        const sy = Math.round(mapY(y)) + 0.5;
        ys.push(y);
        g.moveTo(0, sy); g.lineTo(w, sy);
      }
      g.stroke();
    } else if (opts.showAxes !== false) {
      // Tick marks and labels still need their positions when the lines are hidden.
      for (let x = Math.ceil(v.xmin / step) * step; x <= v.xmax + 1e-9; x += step) xs.push(x);
      for (let y = Math.ceil(v.ymin / step) * step; y <= v.ymax + 1e-9; y += step) ys.push(y);
    }
    if (opts.showAxes === false) {
      g.textAlign = 'left'; g.textBaseline = 'alphabetic';
      return;
    }
    drawAxes(g, w, h, v, colors, xs, ys, opts, step);
  }

  // Generic axes + tick-label painter (preview and export share this).
  function drawAxes(g, w, h, v, colors, xs, ys, opts, step) {
    opts = opts || {};
    const scale = opts.scale || 1;
    const fs = (n) => Math.max(6, n * scale);
    const mapX = (x) => (x - v.xmin) / (v.xmax - v.xmin) * w;
    const mapY = (y) => (v.ymax - y) / (v.ymax - v.ymin) * h;
    const y0 = mapY(0);
    const x0 = mapX(0);
    const xIn = y0 >= 0 && y0 <= h;   // x axis (world y = 0) visible?
    const yIn = x0 >= 0 && x0 <= w;   // y axis (world x = 0) visible?
    const axY = xIn ? Math.round(y0) + 0.5 : (y0 < 0 ? 0.5 : h - 0.5);
    const axX = yIn ? Math.round(x0) + 0.5 : (x0 < 0 ? 0.5 : w - 0.5);
    const dashed = !xIn || !yIn;
    g.strokeStyle = colors['--axis'];
    g.fillStyle = colors['--axis'];
    if (opts.showAxes !== false) {
      g.lineWidth = 1.2 * scale;
      if (dashed) g.setLineDash([4 * scale, 4 * scale]);
      g.beginPath();
      g.moveTo(0, axY); g.lineTo(w, axY);
      g.moveTo(axX, 0); g.lineTo(axX, h);
      g.stroke();
      g.setLineDash([]);
      // arrow heads
      g.beginPath();
      g.moveTo(w - 1, axY); g.lineTo(w - 9 * scale, axY - 3.5 * scale); g.lineTo(w - 9 * scale, axY + 3.5 * scale); g.closePath(); g.fill();
      g.beginPath();
      g.moveTo(axX, 1); g.lineTo(axX - 3.5 * scale, 9 * scale); g.lineTo(axX + 3.5 * scale, 9 * scale); g.closePath(); g.fill();
      g.font = 'italic ' + fs(12) + 'px ' + MONO;
      g.textAlign = 'right'; g.textBaseline = 'middle';
      g.fillText('x', w - 12 * scale, axY - 9 * scale);
      g.textAlign = 'center'; g.textBaseline = 'top';
      g.fillText('y', axX + 9 * scale, 4 * scale);
    }
    // tick labels along both axes
    g.font = fs(10.5) + 'px ' + MONO;
    g.fillStyle = colors['--muted'];
    g.textAlign = 'center';
    const labelAbove = axY > h - 26 * scale; // axis pinned to bottom edge: labels above the line
    for (const x of xs) {
      const sx = mapX(x);
      const ly = clamp(xIn ? axY + 6 * scale : (y0 < 0 ? 4 : h - 16 * scale), 4, h - 16 * scale);
      g.textBaseline = labelAbove ? 'bottom' : 'top';
      g.fillText(fmtTick(x, step), sx, xIn ? (labelAbove ? ly - 0 : ly) : ly);
    }
    g.textAlign = 'right';
    const labelLeft = axX < 26 * scale;
    for (const y of ys) {
      const sy = mapY(y);
      const lx = clamp(yIn ? axX - 6 * scale : (x0 < 0 ? w - 4 : 4), 16, w - 4);
      g.textBaseline = 'middle';
      g.fillText(fmtTick(y, step), yIn ? (labelLeft ? lx + 0 : lx) : lx, sy);
    }
    g.textAlign = 'left'; g.textBaseline = 'alphabetic';
  }

  // Thickness is a frontend concern: the backend PNG carries coverage only, so
  // thicker curves are painted from offset copies of the mask.
  // A square grid of t x t copies grows the stroke by (t-1) pixels in each
  // direction: the same 2x2/3x3/4x4 lattice the original web UI used for 1..4.
  function thicknessOffsets(t, scale) {
    const pts = [[0, 0]];
    if (t <= 1) return pts;
    const spacing = 0.8 * (scale || 1);
    for (let ty = 0; ty < t; ty++) {
      for (let tx = 0; tx < t; tx++) {
        pts.push([(tx - (t - 1) / 2) * spacing, (ty - (t - 1) / 2) * spacing]);
      }
    }
    return pts;
  }

  // Upstream previews saturate at 3px (radius = min(max((thickness-1)/2, 0), 1));
  // the t x t grid above matches that for 1, 2 and 3.
  const PREVIEW_MAX_THICKNESS = 3;

  // Paint a tinted coverage mask (w x h) onto g.
  //   opts.full  -> export canvas: the real thickness (up to 1000)
  //   otherwise  -> on-screen preview: thickness clamped to 3 (upstream preview)
  function drawRelationBitmap(rel, g, w, h, scale, opts) {
    const full = Math.max(0, Math.min(1000, Math.round(Number(rel.thickness) || 1)));
    const t = opts && opts.full ? Math.max(full, 1) : Math.min(Math.max(full, 1), PREVIEW_MAX_THICKNESS);
    if (t <= 1) { g.drawImage(rel.bitmap, 0, 0, w, h); return; }
    const step = 0.8 * (scale || 1);
    if (t <= 8) {
      for (let ty = 0; ty < t; ty++) {
        for (let tx = 0; tx < t; tx++) {
          g.drawImage(rel.bitmap, (tx - (t - 1) / 2) * step, (ty - (t - 1) / 2) * step, w, h);
        }
      }
      return;
    }
    // Large thickness: the t x t lattice is a square dilation, which is the
    // same as a horizontal run of t copies followed by a vertical run of t
    // copies of that run. 2t draws instead of t^2 (t=1000: 2000 draws), and
    // source-over accumulates the same alpha 1-(1-a)^(t*t).
    const pad = Math.ceil(((t - 1) / 2) * step) + 2;
    const run = document.createElement('canvas');
    run.width = w + 2 * pad;
    run.height = h + 2 * pad;
    const rg = run.getContext('2d');
    for (let tx = 0; tx < t; tx++) {
      rg.drawImage(rel.bitmap, pad + (tx - (t - 1) / 2) * step, pad, w, h);
    }
    for (let ty = 0; ty < t; ty++) {
      g.drawImage(run, -pad, -pad + (ty - (t - 1) / 2) * step, run.width, run.height);
    }
  }

  // Keep only the PNG alpha channel, then fill it with the relation colour.
  function tintToCanvas(img, w, h, color) {
    const off = document.createElement('canvas');
    off.width = Math.max(1, Math.round(w));
    off.height = Math.max(1, Math.round(h));
    const octx = off.getContext('2d');
    octx.drawImage(img, 0, 0, off.width, off.height);
    octx.globalCompositeOperation = 'source-in';
    octx.fillStyle = color;
    octx.fillRect(0, 0, off.width, off.height);
    return off;
  }

  // ---------------------------------------------------------------- render pipeline
  function scheduleRender() {
    if (renderTimer) clearTimeout(renderTimer);
    renderTimer = setTimeout(() => { renderTimer = null; renderAll(); }, RENDER_DEBOUNCE_MS);
  }

  function renderAll() {
    for (const rel of state.relations) {
      if (rel.visible) renderRelation(rel);
      else {
        if (rel.controller) { rel.controller.abort(); rel.controller = null; }
        rel.status = 'idle'; rel.error = null;
      }
    }
    updateRows();
    updateRenderPill();
  }

  async function renderRelation(rel) {
    if (rel.controller) {
      rel.controller.abort(); // supersede the older in-flight request
      rel.controller = null;
    }
    if (cssW < 2 || cssH < 2) return;
    const ctrl = new AbortController();
    rel.controller = ctrl;
    const px = renderPixelSize();
    // Staleness is tracked per relation; a global counter would drop all but
    // the last concurrently-rendered relation when several rows are visible.
    const seq = (rel.renderSeq = (rel.renderSeq || 0) + 1);
    const viewAtRequest = { ...state.view };
    rel.status = 'rendering';
    rel.partial = false;
    rel.error = null;
    updateRow(rel);
    updateRenderPill();
    await acquireRenderSlot();
    let streamTimer = null;
    try {
      const res = await request(API.stream, {
        method: 'POST',
        signal: ctrl.signal,
        timeoutMs: PREVIEW_CLIENT_TIMEOUT_MS,
        body: {
          relation: rel.relation,
          bounds: [viewAtRequest.xmin, viewAtRequest.xmax, viewAtRequest.ymin, viewAtRequest.ymax],
          width: px.w,
          height: px.h,
          ssaa: 1,
          threads: previewThreads(), // previews use a modest thread budget; exports can raise it
          timeout_ms: PREVIEW_RENDER_TIMEOUT_MS,
        },
      });
      const ct = res.headers.get('content-type') || '';
      if (ct.indexOf('ndjson') < 0 || !res.body || typeof TextDecoder !== 'function') {
        // Streaming unsupported: fall back to the single-PNG endpoint response.
        if (ct.indexOf('image/png') < 0) {
          let msg = '后端未返回图像（Content-Type: ' + ct + '）';
          try {
            const data = await res.json();
            if (data && data.error && data.error.message) msg = data.error.message;
          } catch (e) { /* ignore */ }
          throw new ApiError(msg, res.status);
        }
        const blob = await res.blob();
        const img = await loadImage(blob);
        if (rel.controller !== ctrl || seq !== rel.renderSeq) return; // superseded
        if (!sameView(viewAtRequest, state.view)) return;        // view moved: drop, do not misdraw
        tintRelation(rel, img);
        rel.status = 'ok';
        rel.partial = res.headers.get('X-Graphest-Timed-Out') === '1';
        rel.error = null;
      } else {
        streamTimer = setTimeout(() => ctrl.abort(), PREVIEW_CLIENT_TIMEOUT_MS);
        const done = await readRenderStream(res, rel, ctrl, seq, viewAtRequest);
        if (rel.controller !== ctrl || seq !== rel.renderSeq) return; // superseded
        if (!sameView(viewAtRequest, state.view)) return;            // view moved: drop
        if (!done) throw new ApiError('渲染流意外中断', 0);
        rel.status = 'ok';
        rel.partial = !!done.timed_out;
        rel.error = null;
      }
    } catch (err) {
      if (err && err.cancelled) return;            // aborted because a newer render won
      if (rel.controller !== ctrl) return;         // superseded: the newer render owns the row
      rel.controller = null;
      rel.status = 'error';
      rel.partial = false;
      rel.error = err && err.name === 'AbortError' ? '请求超时'
        : (err && err.message ? err.message : String(err));
    } finally {
      if (streamTimer) clearTimeout(streamTimer);
      releaseRenderSlot();
    }
    updateRow(rel);
    updateRenderPill();
    drawScene();
  }

  // Preview renders are requested at device-pixel resolution so the canvas is
  // sharp on HiDPI screens.  The pixel count is capped so a large canvas never
  // asks for an unbounded image.
  function renderPixelSize() {
    const base = Math.max(1, cssW * cssH);
    const cap = 8 * 1024 * 1024;
    // View > High resolution: render at the device resolution (up to 2x), the
    // same retina factor upstream applies (retinaScale = highRes ? 2 : 1).
    let scale = state.highRes ? Math.min(dpr || 1, 2) : 1;
    if (base * scale * scale > cap) scale = Math.sqrt(cap / base);
    scale = Math.max(1, scale);
    return { w: Math.max(1, Math.round(cssW * scale)), h: Math.max(1, Math.round(cssH * scale)) };
  }

  // Reads the NDJSON progressive render stream (POST /api/render-stream),
  // painting every frame as it arrives. Resolves with the final "done" message,
  // or null when the stream ended without one.
  async function readRenderStream(res, rel, ctrl, seq, viewAtRequest) {
    const reader = res.body.getReader();
    const decoder = new TextDecoder('utf-8');
    let buf = '';
    let done = null;
    let stale = false;
    for (;;) {
      const chunk = await reader.read();
      if (chunk.done) break;
      buf += decoder.decode(chunk.value, { stream: true });
      let nl;
      while ((nl = buf.indexOf('\n')) >= 0) {
        const line = buf.slice(0, nl);
        buf = buf.slice(nl + 1);
        if (!line.trim()) continue;
        let msg;
        try { msg = JSON.parse(line); } catch (e) { continue; }
        if (msg.type === 'error') throw new ApiError(msg.message || '渲染失败', 0);
        if (msg.type === 'done') { done = msg; continue; }
        if (msg.type !== 'frame') continue;
        if (rel.controller !== ctrl || seq !== rel.renderSeq) { stale = true; break; }
        if (!sameView(viewAtRequest, state.view)) { stale = true; break; }
        await paintRenderFrame(rel, msg, viewAtRequest, ctrl, seq);
        if (rel.controller !== ctrl || seq !== rel.renderSeq) { stale = true; break; }
        if (!sameView(viewAtRequest, state.view)) { stale = true; break; }
      }
      if (stale) break;
    }
    if (stale) { try { reader.cancel(); } catch (e) { /* already closed */ } }
    return done;
  }

  // Paints one streamed frame into the relation's mask + tinted bitmap.
  // "preview"/"full" frames cover the whole canvas (the preview is upscaled);
  // "band" frames carry their own row offset so they land in place.
  async function paintRenderFrame(rel, frame, viewAtRequest, ctrl, seq) {
    const img = await loadImage(base64ToBlob(frame.png));
    if (rel.controller !== ctrl || seq !== rel.renderSeq) return;
    if (!sameView(viewAtRequest, state.view)) return;
    if (!rel.mask || !rel.bitmap || !sameView(rel.tintBounds, viewAtRequest)) {
      // First frame of this render: start from empty canvases at canvas size.
      // The mask is device-pixel sized (see renderPixelSize) so the canvas is
      // crisp on HiDPI screens; the frame carries the exact full-image size.
      const mw = Math.max(1, Math.round(frame.W || cssW));
      const mh = Math.max(1, Math.round(frame.H || cssH));
      rel.mask = document.createElement('canvas');
      rel.mask.width = mw;
      rel.mask.height = mh;
      rel.bitmap = document.createElement('canvas');
      rel.bitmap.width = mw;
      rel.bitmap.height = mh;
      rel.source = null;
      rel.tintBounds = { ...viewAtRequest };
    }
    const mg = rel.mask.getContext('2d');
    const bg = rel.bitmap.getContext('2d');
    const mw = rel.mask.width, mh = rel.mask.height;
    if (frame.kind === 'band') {
      // Clear the band first: drawImage composites with source-over, so a
      // transparent pixel would leave the upscaled preview halo behind.
      mg.clearRect(frame.x, frame.y, frame.w, frame.h);
      bg.clearRect(frame.x, frame.y, frame.w, frame.h);
      mg.drawImage(img, frame.x, frame.y, frame.w, frame.h);
      bg.drawImage(tintToCanvas(img, frame.w, frame.h, rel.color), frame.x, frame.y, frame.w, frame.h);
    } else {
      mg.clearRect(0, 0, mw, mh);
      mg.drawImage(img, 0, 0, mw, mh);
      bg.clearRect(0, 0, mw, mh);
      bg.drawImage(tintToCanvas(img, mw, mh, rel.color), 0, 0);
    }
    drawScene();
  }

  // Decodes the base64 PNG payload of a stream frame.
  function base64ToBlob(b64) {
    const bin = atob(b64);
    const bytes = new Uint8Array(bin.length);
    for (let i = 0; i < bin.length; i++) bytes[i] = bin.charCodeAt(i);
    return new Blob([bytes], { type: 'image/png' });
  }

  // The PNG is a coverage mask (transparent background, curve drawn in any RGB).
  // Keep only its alpha, then fill the relation colour through that mask.
  function tintRelation(rel, img) {
    rel.source = img;
    rel.mask = null;
    rel.bitmap = tintToCanvas(img, cssW, cssH, rel.color);
    rel.tintBounds = { ...state.view };
  }

  function loadImage(blob) {
    if (typeof createImageBitmap === 'function') {
      return createImageBitmap(blob).catch(() => loadImageViaDom(blob));
    }
    return loadImageViaDom(blob);
  }

  function loadImageViaDom(blob) {
    return new Promise((resolve, reject) => {
      const url = URL.createObjectURL(blob);
      const img = new Image();
      img.onload = () => { URL.revokeObjectURL(url); resolve(img); };
      img.onerror = () => { URL.revokeObjectURL(url); reject(new Error('PNG 解码失败')); };
      img.src = url;
    });
  }

  // ---------------------------------------------------------------- parse & input
  function setParseStatus(st) {
    const box = $('parse-status');
    box.textContent = '';
    box.className = 'parse-status';
    $('relation-input').title = '';
    if (!st || st.ok === null || st.ok === undefined) return;
    if (st.ok) {
      box.classList.add('ok');
      const label = TYPE_LABELS[st.type] || st.type || '关系';
      const tag = document.createElement('span');
      tag.className = 'type-tag';
      tag.textContent = label;
      const note = document.createElement('span');
      note.textContent = ' 校验通过';
      box.appendChild(tag);
      box.appendChild(note);
      return;
    }
    box.classList.add('err');
    // Upstream only reveals the details after Enter and shows this tooltip until
    // then (RelationInput.tsx:580-585); we show the message live and keep the hint.
    $('relation-input').title = '按 Enter 查看错误详情';
    const err = st.error || {};
    const msg = document.createElement('div');
    msg.className = 'err-msg';
    msg.textContent = err.message || '解析失败';
    box.appendChild(msg);
    const text = $('relation-input').value;
    const s = clamp(err.start | 0, 0, text.length);
    const e = clamp(err.end | 0, s, text.length);
    if (e > s) {
      const line = document.createElement('div');
      line.className = 'err-range';
      const code = document.createElement('code');
      code.appendChild(document.createTextNode(text.slice(0, s)));
      const mark = document.createElement('mark');
      mark.textContent = text.slice(s, e);
      code.appendChild(mark);
      code.appendChild(document.createTextNode(text.slice(e)));
      line.appendChild(code);
      box.appendChild(line);
    }
  }

  async function runParse(text, opts) {
    opts = opts || {};
    const relation = (text || '').trim();
    if (!relation) {
      if (!opts.silent) {
        state.parse = { text: '', ok: false, type: null, error: null };
        setParseStatus({ ok: null });
      }
      return { ok: false, type: null, error: null };
    }
    if (parseController) {
      parseController.superseded = true;
      parseController.abort();
    }
    const ctrl = new AbortController();
    parseController = ctrl;
    try {
      const res = await request(API.parse, {
        method: 'POST',
        signal: ctrl.signal,
        timeoutMs: PARSE_TIMEOUT_MS,
        body: { relation },
      });
      const data = await res.json();
      if (parseController !== ctrl) return null; // superseded by newer input
      if (data && data.ok) {
        if (!opts.silent) {
          state.parse = { text: relation, ok: true, type: data.type, error: null };
          setParseStatus({ ok: true, type: data.type });
        }
        return { ok: true, type: data.type, error: null };
      } else {
        const error = (data && data.error) || {};
        if (!opts.silent) {
          state.parse = { text: relation, ok: false, type: null, error };
          setParseStatus({ ok: false, error });
        }
        return { ok: false, type: null, error };
      }
    } catch (err) {
      if (parseController !== ctrl) return null;
      if (err && err.cancelled) return null; // superseded
      const error = { message: err.message };
      if (!opts.silent) {
        state.parse = { text: relation, ok: false, type: null, error };
        setParseStatus({ ok: false, error });
      }
      return { ok: false, type: null, error };
    }
  }

  function scheduleParse() {
    if (parseTimer) clearTimeout(parseTimer);
    parseTimer = setTimeout(() => {
      parseTimer = null;
      Promise.resolve(runParse($('relation-input').value)).then(() => renderEditor());
    }, PARSE_DEBOUNCE_MS);
  }

  async function submitRelation() {
    const input = $('relation-input');
    const text = input.value.trim();
    if (!text) { toast('请输入一个数学关系'); return; }
    if (!state.parse.ok || state.parse.text !== text) await runParse(text);
    if (!state.parse.ok) { toast('关系有误，请先修正后再添加'); return; }
    addRelation(text, nextColor());
    input.value = '';
    state.parse = { text: '', ok: false, type: null, error: null };
    setParseStatus({ ok: null });
    input.focus();
    renderEditor();
  }

  function buildRow(rel) {
    const li = document.createElement('li');
    li.className = 'rel';
    li.dataset.id = String(rel.id);

    const top = document.createElement('div');
    top.className = 'rel-top';

    // Drag handle (Alt+Up/Down also reorders, see bindRelationList).
    const grip = document.createElement('button');
    grip.type = 'button';
    grip.className = 'rel-grip';
    grip.draggable = true;
    grip.title = '拖动排序（或聚焦后按 Alt+↑/↓）';
    grip.setAttribute('aria-label', '排序 ' + rel.relation);
    grip.innerHTML = '<svg viewBox=\'0 0 12 16\' aria-hidden=\'true\'><g fill=\'currentColor\'><circle cx=\'3\' cy=\'3\' r=\'1.4\'/><circle cx=\'9\' cy=\'3\' r=\'1.4\'/><circle cx=\'3\' cy=\'8\' r=\'1.4\'/><circle cx=\'9\' cy=\'8\' r=\'1.4\'/><circle cx=\'3\' cy=\'13\' r=\'1.4\'/><circle cx=\'9\' cy=\'13\' r=\'1.4\'/></g></svg>';
    top.appendChild(grip);

    const swatch = document.createElement('label');
    swatch.className = 'swatch';
    swatch.title = '曲线颜色';
    const colorInput = document.createElement('input');
    colorInput.type = 'color';
    colorInput.value = colorParts(rel.color).hex;
    colorInput.title = '曲线颜色';
    swatch.appendChild(colorInput);
    top.appendChild(swatch);

    const text = document.createElement('code');
    text.className = 'rel-text';
    text.textContent = rel.relation; // textContent: no HTML injection
    text.title = '点击编辑：' + rel.relation;
    top.appendChild(text);

    const vis = document.createElement('label');
    vis.className = 'vis';
    vis.title = '显示 / 隐藏';
    const visInput = document.createElement('input');
    visInput.type = 'checkbox';
    visInput.checked = rel.visible;
    const visSpan = document.createElement('span');
    vis.appendChild(visInput);
    vis.appendChild(visSpan);
    top.appendChild(vis);

    // Thickness 0..1000; the preview saturates at 3px (see drawRelationBitmap).
    const thickness = document.createElement('input');
    thickness.type = 'number';
    thickness.className = 'thickness';
    thickness.min = '0';
    thickness.max = '1000';
    thickness.step = '1';
    thickness.title = '线宽（像素）0–1000：预览最多按 3px 显示，更大的值只影响导出';
    thickness.setAttribute('aria-label', '线宽（像素）');
    thickness.value = String(rel.thickness);
    top.appendChild(thickness);

    const del = document.createElement('button');
    del.type = 'button';
    del.className = 'del icon-btn'; // '.del' selector used by bindRelationList
    del.title = '删除';
    del.setAttribute('aria-label', '删除关系 ' + rel.relation);
    del.innerHTML = '<svg viewBox=\'0 0 16 16\' aria-hidden=\'true\'><path d=\'M4 4l8 8M12 4l-8 8\' fill=\'none\' stroke=\'currentColor\' stroke-width=\'1.6\' stroke-linecap=\'round\'/></svg>';
    top.appendChild(del);

    const bottom = document.createElement('div');
    bottom.className = 'rel-bottom';
    const alpha = document.createElement('label');
    alpha.className = 'alpha';
    alpha.title = '不透明度';
    const alphaInput = document.createElement('input');
    alphaInput.type = 'range';
    alphaInput.min = '0';
    alphaInput.max = '100';
    alphaInput.step = '1';
    alphaInput.value = String(Math.round(colorParts(rel.color).a * 100));
    alphaInput.setAttribute('aria-label', '不透明度');
    const alphaText = document.createElement('span');
    alphaText.className = 'alpha-val';
    alphaText.textContent = alphaInput.value + '%';
    alpha.appendChild(alphaInput);
    alpha.appendChild(alphaText);
    const dot = document.createElement('span');
    dot.className = 'dot';
    const statusText = document.createElement('span');
    statusText.className = 'rel-status-text';
    const retry = document.createElement('button');
    retry.type = 'button';
    retry.className = 'retry-btn';
    retry.textContent = '重试';
    retry.hidden = true;
    bottom.appendChild(dot);
    bottom.appendChild(statusText);
    bottom.appendChild(alpha);
    bottom.appendChild(retry);

    li.appendChild(top);
    li.appendChild(bottom);
    rel.el = li;
    rel.gripEl = grip;
    rel.swatchEl = colorInput;
    rel.alphaEl = alphaInput;
    rel.alphaTextEl = alphaText;
    rel.penEl = thickness;
    rel.dotEl = dot;
    rel.statusEl = statusText;
    rel.retryEl = retry;
    return li;
  }
  function addRelation(relation, color) {
    const rel = {
      id: ++uid,
      relation,
      color: validColor(color) ? color : PALETTE[0],
      visible: true,
      thickness: 1,
      status: 'idle',
      partial: false,
      error: null,
      bitmap: null,
      source: null,
      tintBounds: null,
      controller: null,
      el: null, dotEl: null, statusEl: null, retryEl: null,
      gripEl: null, swatchEl: null, alphaEl: null, alphaTextEl: null, penEl: null,
    };
    state.relations.push(rel);
    $('relation-list').appendChild(buildRow(rel));
    updateRow(rel);
    updateCounts();
    scheduleSave();
    if (rel.visible) renderRelation(rel);
    updateRenderPill();
  }

  function updateRow(rel) {
    if (!rel.el) return;
    const dot = rel.dotEl;
    dot.className = 'dot' + (rel.status === 'ok' ? (rel.partial ? ' dot--warn' : ' dot--ok') : rel.status === 'error' ? ' dot--error' : rel.status === 'rendering' ? ' dot--rendering' : '');
    const t = rel.statusEl;
    t.className = 'rel-status-text' + (rel.status === 'error' ? ' err' : '');
    if (rel.status === 'rendering') t.textContent = '正在渲染…';
    else if (rel.status === 'ok') t.textContent = rel.partial ? '部分结果（计算超时）' : '已完成';
    else if (rel.status === 'error') t.textContent = rel.error || '渲染失败';
    else t.textContent = rel.visible ? '待渲染' : '已隐藏';
    rel.retryEl.hidden = rel.status !== 'error';
    syncRowControls(rel);
  }

  // Push rel state into the row widgets (used after edits and after loading a doc).
  function syncRowControls(rel) {
    if (!rel.el) return;
    const parts = colorParts(rel.color);
    if (rel.swatchEl) rel.swatchEl.value = parts.hex;
    if (rel.alphaEl) rel.alphaEl.value = String(Math.round(parts.a * 100));
    if (rel.alphaTextEl) rel.alphaTextEl.textContent = Math.round(parts.a * 100) + '%';
    // Do not clobber a field the user is typing into, nor one showing a
    // validation error (its value is kept until a valid one is committed).
    if (rel.penEl && document.activeElement !== rel.penEl && !rel.penEl.classList.contains('invalid')) {
      rel.penEl.value = String(rel.thickness);
      rel.penEl.removeAttribute('aria-invalid');
    }
  }

  function updateRows() { for (const rel of state.relations) updateRow(rel); }

  function updateCounts() {
    $('rel-count').textContent = String(state.relations.length);
    $('rail-empty').hidden = state.relations.length > 0;
  }

  function setVisibility(rel, visible) {
    rel.visible = !!visible;
    if (!rel.visible) {
      if (rel.controller) { rel.controller.abort(); rel.controller = null; }
      rel.status = 'idle';
      rel.partial = false;
      rel.bitmap = null;
      rel.mask = null;
      rel.source = null;
      rel.tintBounds = null;
    }
    updateRow(rel);
    drawScene();
    updateRenderPill();
    scheduleSave();
    if (rel.visible) renderRelation(rel);
  }

  function setThickness(rel, t) {
    rel.thickness = clamp(Math.round(Number(t)) || 0, 0, 1000);
    syncRowControls(rel);
    drawScene();
    scheduleSave();
  }

  // Re-tint an already rendered relation locally (colour/alpha edits never
  // need a new backend render).
  function retintRelation(rel) {
    const src = rel.mask || rel.source;
    if (src && rel.status === 'ok' && sameView(rel.tintBounds, state.view)) {
      rel.bitmap = tintToCanvas(src, src.width, src.height, rel.color);
      drawScene();
    }
    syncRowControls(rel);
    scheduleSave();
  }

  function setRelationColor(rel, hex, alpha) {
    const cur = colorParts(rel.color);
    rel.color = rgbaString(hex || cur.hex, typeof alpha === 'number' ? alpha : cur.a);
    retintRelation(rel);
  }

  function moveRelation(rel, delta) {
    const i = state.relations.indexOf(rel);
    const j = i + delta;
    if (i < 0 || j < 0 || j >= state.relations.length) return;
    state.relations.splice(i, 1);
    state.relations.splice(j, 0, rel);
    reorderRows();
  }

  function moveRelationTo(fromId, toId, after) {
    const from = relById(fromId);
    const to = relById(toId);
    if (!from || !to || from === to) return;
    const fromIdx = state.relations.indexOf(from);
    state.relations.splice(fromIdx, 1);
    let toIdx = state.relations.indexOf(to);
    if (after) toIdx += 1;
    state.relations.splice(toIdx, 0, from);
    reorderRows();
  }

  // Painting order is the list order (later rows paint on top), so the DOM
  // order must follow state.relations exactly.
  function reorderRows() {
    const list = $('relation-list');
    const active = document.activeElement;
    for (const r of state.relations) if (r.el) list.appendChild(r.el);
    if (active && active.classList && active.classList.contains('rel-grip')) {
      const li = active.closest('li.rel');
      if (li && li.parentNode === list) active.focus();
    }
    drawScene();
    scheduleSave();
  }

  function deleteRelation(rel) {
    if (rel.controller) { rel.controller.abort(); rel.controller = null; }
    const i = state.relations.indexOf(rel);
    if (i >= 0) state.relations.splice(i, 1);
    if (rel.el) rel.el.remove();
    updateCounts();
    drawScene();
    updateRenderPill();
    scheduleSave();
  }

  function relById(id) {
    return state.relations.find((r) => String(r.id) === String(id)) || null;
  }

  // Inline editing: click the relation text, commit with Enter/blur, cancel
  // with Escape. A successfully parsed edit is persisted and re-rendered.
  function startEditRelation(rel) {
    if (!rel.el || rel.el.querySelector('.rel-edit')) return;
    const code = rel.el.querySelector('.rel-text');
    if (!code) return;
    const input = document.createElement('input');
    input.type = 'text';
    input.className = 'rel-edit';
    input.value = rel.relation;
    input.setAttribute('aria-label', '编辑关系 ' + rel.relation);
    input.spellcheck = false;
    code.hidden = true;
    code.parentNode.insertBefore(input, code);
    input.focus();
    input.select();
    let finished = false;
    const close = () => {
      if (input.parentNode) input.parentNode.removeChild(input);
      code.hidden = false;
    };
    const cancel = () => {
      if (finished) return;
      finished = true;
      close();
    };
    const commit = async () => {
      if (finished) return;
      const next = input.value.trim();
      if (!next || next === rel.relation) { cancel(); return; }
      finished = true;
      input.disabled = true;
      const result = await runParse(next, { silent: true });
      if (!result || !result.ok) {
        // Keep the input open and highlighted so the user can fix it.
        finished = false;
        input.disabled = false;
        input.classList.add('invalid');
        input.setAttribute('aria-invalid', 'true');
        input.title = (result && result.error && result.error.message) || '解析失败';
        toast('关系有误：' + ((result && result.error && result.error.message) || '解析失败'));
        return;
      }
      close();
      rel.relation = next;
      code.textContent = next;
      code.title = '点击编辑：' + next;
      const del = rel.el.querySelector('.del');
      if (del) del.setAttribute('aria-label', '删除关系 ' + next);
      rel.bitmap = null;
      rel.mask = null;
      rel.source = null;
      rel.tintBounds = null;
      rel.partial = false;
      rel.error = null;
      rel.status = 'idle';
      if (rel.visible) renderRelation(rel); else drawScene();
      scheduleSave();
    };
    input.addEventListener('keydown', (e) => {
      const GE = globalThis.GraphestEditor;
      if (GE && GE.handleAltShortcut(input, e)) { e.preventDefault(); return; }
      if (e.key === 'Enter') { e.preventDefault(); commit(); }
      else if (e.key === 'Escape') { e.preventDefault(); cancel(); }
    });
    input.addEventListener('input', () => {
      input.classList.remove('invalid');
      input.removeAttribute('aria-invalid');
    });
    input.addEventListener('blur', () => { if (!finished) commit(); });
  }

  function bindRelationList() {
    const list = $('relation-list');
    list.addEventListener('click', (e) => {
      const li = e.target.closest('li.rel');
      if (!li) return;
      const rel = relById(li.dataset.id);
      if (!rel) return;
      if (e.target.closest('.del')) { deleteRelation(rel); return; }
      if (e.target.closest('.rel-text')) { startEditRelation(rel); return; }
      if (e.target.closest('.retry-btn')) { renderRelation(rel); }
    });
    list.addEventListener('change', (e) => {
      const li = e.target.closest('li.rel');
      if (!li) return;
      const rel = relById(li.dataset.id);
      if (!rel) return;
      if (e.target.matches('.swatch input')) {
        setRelationColor(rel, e.target.value);
        return;
      }
      if (e.target.matches('.alpha input')) {
        setRelationColor(rel, null, clamp(Number(e.target.value) / 100, 0, 1));
        return;
      }
      if (e.target.matches('.vis input')) { setVisibility(rel, e.target.checked); return; }
      if (e.target.matches('.thickness')) {
        const raw = e.target.value.trim();
        const n = Number(raw);
        if (raw === '' || !Number.isFinite(n) || n < 0 || n > 1000) {
          e.target.classList.add('invalid');
          e.target.setAttribute('aria-invalid', 'true');
          e.target.title = '线宽须为 0–1000 的整数';
          return;
        }
        setThickness(rel, Math.round(n));
      }
    });
    list.addEventListener('blur', (e) => {
      const li = e.target.closest && e.target.closest('li.rel');
      if (!li) return;
      const rel = relById(li.dataset.id);
      if (!rel) return;
      if (e.target.matches('.thickness')) syncRowControls(rel);
    }, true);

    // Drag to reorder (handle only), plus Alt+Arrow keyboard reordering.
    let dragId = null;
    list.addEventListener('dragstart', (e) => {
      const li = e.target.closest && e.target.closest('li.rel');
      if (!li || !e.target.closest('.rel-grip')) return;
      dragId = li.dataset.id;
      li.classList.add('dragging');
      if (e.dataTransfer) {
        e.dataTransfer.effectAllowed = 'move';
        try { e.dataTransfer.setData('text/plain', dragId); } catch (err) { /* ignore */ }
      }
    });
    list.addEventListener('dragend', () => {
      dragId = null;
      for (const li of list.querySelectorAll('li.rel.dragging')) li.classList.remove('dragging');
      for (const li of list.querySelectorAll('li.rel.drop-before, li.rel.drop-after')) li.classList.remove('drop-before', 'drop-after');
    });
    list.addEventListener('dragover', (e) => {
      if (dragId == null) return;
      const li = e.target.closest && e.target.closest('li.rel');
      if (!li || li.dataset.id === dragId) return;
      e.preventDefault();
      if (e.dataTransfer) e.dataTransfer.dropEffect = 'move';
      const rect = li.getBoundingClientRect();
      const after = (e.clientY || 0) > rect.top + rect.height / 2;
      li.classList.toggle('drop-after', after);
      li.classList.toggle('drop-before', !after);
    });
    list.addEventListener('dragleave', (e) => {
      const li = e.target.closest && e.target.closest('li.rel');
      if (li) li.classList.remove('drop-before', 'drop-after');
    });
    list.addEventListener('drop', (e) => {
      if (dragId == null) return;
      const li = e.target.closest && e.target.closest('li.rel');
      if (!li) return;
      e.preventDefault();
      const rect = li.getBoundingClientRect();
      const after = (e.clientY || 0) > rect.top + rect.height / 2;
      const from = dragId;
      dragId = null;
      moveRelationTo(from, li.dataset.id, after);
    });
    list.addEventListener('keydown', (e) => {
      const grip = e.target.closest && e.target.closest('.rel-grip');
      if (!grip || !e.altKey) return;
      if (e.key !== 'ArrowUp' && e.key !== 'ArrowDown') return;
      e.preventDefault();
      const li = grip.closest('li.rel');
      const rel = relById(li.dataset.id);
      if (rel) moveRelation(rel, e.key === 'ArrowUp' ? -1 : 1);
    });
  }

  // ---------------------------------------------------------------- examples
  async function loadExamples() {
    let examples = FALLBACK_EXAMPLES.map((e) => ({ ...e }));
    try {
      const res = await request(API.examples, { timeoutMs: 5000 });
      const data = await res.json();
      if (data && Array.isArray(data.examples) && data.examples.length) {
        const seen = Object.create(null);
        const merged = [];
        for (const ex of data.examples) {
          if (!ex || typeof ex.relation !== 'string' || !ex.relation.trim()) continue;
          if (seen[ex.relation]) continue;
          seen[ex.relation] = true;
          merged.push({ name: String(ex.name || ex.relation).slice(0, 40), relation: ex.relation });
        }
        if (merged.length) examples = merged;
      }
    } catch (err) { /* keep the built-in list */ }
    const sel = $('examples-select');
    sel.textContent = '';
    const placeholder = document.createElement('option');
    placeholder.value = '';
    placeholder.textContent = '选择示例…';
    placeholder.disabled = true;
    placeholder.selected = true;
    sel.appendChild(placeholder);
    for (const ex of examples) {
      const o = document.createElement('option');
      o.value = ex.relation;
      o.textContent = ex.name;
      sel.appendChild(o);
    }
    sel.addEventListener('change', () => {
      const relation = sel.value;
      sel.value = '';
      if (!relation) return;
      addRelation(relation, nextColor());
      toast('已添加示例：' + relation);
    });
  }

  // ---------------------------------------------------------------- view interaction
  // Upstream model (GraphView.tsx): zoom is a whole level, the view is a centre
  // plus a level, and one coordinate length spans 2^level CSS pixels. Bounds
  // stay the internal representation because the render API takes them.
  function maxCoordinate(level) {
    return MAX_PIXEL_COORDINATE * Math.pow(2, -level);
  }

  function currentZoomLevel() {
    const span = state.view.xmax - state.view.xmin;
    if (!(span > 0) || !(cssW > 0)) return INITIAL_ZOOM_LEVEL;
    return clamp(Math.round(Math.log2(cssW / span)), MIN_ZOOM_LEVEL, MAX_ZOOM_LEVEL);
  }

  function viewForCenterLevel(cx, cy, level) {
    const scale = Math.pow(2, -level);
    const m = maxCoordinate(level);
    const x = clamp(Number(cx) || 0, -m, m);
    const y = clamp(Number(cy) || 0, -m, m);
    const hw = cssW * scale / 2;
    const hh = cssH * scale / 2;
    return { xmin: x - hw, xmax: x + hw, ymin: y - hh, ymax: y + hh };
  }

  function applyView(view) {
    if (!view || sameView(view, state.view)) return false;
    state.view = view;
    drawScene();
    scheduleRender();
    scheduleSave();
    return true;
  }

  // Zoom to an exact level keeping the world point under (px, py) in place.
  function setZoomLevel(level, px, py) {
    const lv = clamp(Math.round(level), MIN_ZOOM_LEVEL, MAX_ZOOM_LEVEL);
    const ax = Number.isFinite(px) ? px : cssW / 2;
    const ay = Number.isFinite(py) ? py : cssH / 2;
    const wx = worldX(ax);
    const wy = worldY(ay);
    const scale = Math.pow(2, -lv);
    return applyView(viewForCenterLevel(wx - (ax - cssW / 2) * scale, wy + (ay - cssH / 2) * scale, lv));
  }

  function zoomBy(delta, px, py) {
    return setZoomLevel(currentZoomLevel() + delta, px, py);
  }

  // Home: centre on the origin at the initial zoom level (INITIAL_ZOOM_LEVEL).
  function homeView() {
    return applyView(viewForCenterLevel(0, 0, INITIAL_ZOOM_LEVEL));
  }

  function resetView() { return homeView(); }

  function goTo(center, zoomLevel) {
    const lv = clamp(Math.round(zoomLevel), MIN_ZOOM_LEVEL, MAX_ZOOM_LEVEL);
    return applyView(viewForCenterLevel(center[0], center[1], lv));
  }

  function panByPixels(dx, dy) {
    const v = state.view;
    const wx = dx / cssW * (v.xmax - v.xmin);
    const wy = dy / cssH * (v.ymax - v.ymin);
    v.xmin -= wx; v.xmax -= wx;
    v.ymin += wy; v.ymax += wy;
    drawScene();
    scheduleRender();
  }

  function bindCanvas() {
    let drag = null;
    // Touch pointers are tracked so two of them can pinch-zoom (upstream's
    // Leaflet map supports pinch zoom on touch).
    const pointers = new Map();
    let pinch = null;
    canvas.addEventListener('pointerdown', (e) => {
      if (e.pointerType === 'mouse' && e.button !== 0) return;
      try { canvas.setPointerCapture(e.pointerId); } catch (err) { /* synthetic pointer */ }
      pointers.set(e.pointerId, { x: e.clientX, y: e.clientY });
      if (pointers.size === 2) {
        drag = null; // a pinch replaces the pan
        const pts = Array.from(pointers.values());
        pinch = {
          startDist: Math.hypot(pts[0].x - pts[1].x, pts[0].y - pts[1].y) || 1,
          startLevel: currentZoomLevel(),
        };
        canvas.focus({ preventScroll: true });
        return;
      }
      drag = { id: e.pointerId, x: e.clientX, y: e.clientY };
      canvas.classList.add('dragging');
      canvas.focus({ preventScroll: true });
    });
    canvas.addEventListener('pointermove', (e) => {
      updateCursorReadout(e);
      if (pointers.has(e.pointerId)) pointers.set(e.pointerId, { x: e.clientX, y: e.clientY });
      if (pinch && pointers.size >= 2) {
        const pts = Array.from(pointers.values());
        const dist = Math.hypot(pts[0].x - pts[1].x, pts[0].y - pts[1].y) || 1;
        const rect = canvas.getBoundingClientRect();
        const mx = (pts[0].x + pts[1].x) / 2 - rect.left;
        const my = (pts[0].y + pts[1].y) / 2 - rect.top;
        const target = pinch.startLevel + Math.round(Math.log2(dist / pinch.startDist));
        if (target !== currentZoomLevel()) setZoomLevel(target, mx, my);
        return;
      }
      if (!drag || e.pointerId !== drag.id) return;
      const dx = e.clientX - drag.x;
      const dy = e.clientY - drag.y;
      drag.x = e.clientX; drag.y = e.clientY;
      panByPixels(dx, dy); // drag right => view moves left, content follows the cursor
    });
    const endDrag = (e) => {
      pointers.delete(e.pointerId);
      if (pointers.size < 2) pinch = null;
      if (drag && e.pointerId === drag.id) drag = null;
      canvas.classList.remove('dragging');
    };
    canvas.addEventListener('pointerup', endDrag);
    canvas.addEventListener('pointercancel', endDrag);
    canvas.addEventListener('pointerleave', () => { $('cursor-readout').textContent = ''; });
    canvas.addEventListener('dblclick', (e) => {
      const rect = canvas.getBoundingClientRect();
      zoomBy(1, e.clientX - rect.left, e.clientY - rect.top);
    });
    canvas.addEventListener('wheel', (e) => {
      e.preventDefault();
      const dir = -Math.sign(e.deltaY);
      if (!dir) return;
      const rect = canvas.getBoundingClientRect();
      const px = e.clientX - rect.left;
      const py = e.clientY - rect.top;
      zoomBy(dir, px, py);
    }, { passive: false });
    canvas.addEventListener('keydown', (e) => {
      const v = state.view;
      const stepX = (v.xmax - v.xmin) / 10;
      const stepY = (v.ymax - v.ymin) / 10;
      const pxX = stepX * cssW / (v.xmax - v.xmin); // world step expressed in pixels
      const pxY = stepY * cssH / (v.ymax - v.ymin);
      let handled = true;
      switch (e.key) {
        case 'ArrowLeft': panByPixels(pxX, 0); break;
        case 'ArrowRight': panByPixels(-pxX, 0); break;
        case 'ArrowUp': panByPixels(0, pxY); break;
        case 'ArrowDown': panByPixels(0, -pxY); break;
        case '+': case '=': zoomBy(1, cssW / 2, cssH / 2); break;
        case '-': case '_': zoomBy(-1, cssW / 2, cssH / 2); break;
        case '0': resetView(); break;
        case 'g': case 'G': toggleGrid(); break;
        case 'm': case 'M': toggleMinorGrid(); break;
        case 'a': case 'A': toggleAxes(); break;
        default: handled = false;
      }
      if (handled) e.preventDefault();
    });
  }

  // ---------------------------------------------------------------- readouts
  function updateViewReadout() {
    const v = state.view;
    const lv = currentZoomLevel();
    $('view-readout').textContent = 'x ∈ [' + fmt(v.xmin) + ', ' + fmt(v.xmax) + ']  y ∈ [' + fmt(v.ymin) + ', ' + fmt(v.ymax) + ']  缩放级别 = ' + lv;
    $('btn-zoom-in').disabled = lv >= MAX_ZOOM_LEVEL;
    $('btn-zoom-out').disabled = lv <= MIN_ZOOM_LEVEL;
  }

  function updateCursorReadout(e) {
    const rect = canvas.getBoundingClientRect();
    const px = e.clientX - rect.left;
    const py = e.clientY - rect.top;
    if (px < 0 || py < 0 || px > cssW || py > cssH) return;
    $('cursor-readout').textContent = 'x = ' + fmt(worldX(px)) + '   y = ' + fmt(worldY(py));
  }

  function updateRenderPill() {
    let rendering = 0, errors = 0;
    for (const rel of state.relations) {
      if (!rel.visible) continue;
      if (rel.status === 'rendering') rendering++;
      else if (rel.status === 'error') errors++;
    }
    const pill = $('render-pill');
    const statusEl = $('render-status');
    if (rendering > 0) {
      pill.hidden = false;
      $('render-pill-text').textContent = '正在渲染…（' + rendering + ' 条）';
      statusEl.textContent = '正在渲染…';
      statusEl.style.color = 'var(--accent)';
    } else if (errors > 0) {
      pill.hidden = true;
      statusEl.textContent = errors + ' 条渲染失败';
      statusEl.style.color = 'var(--danger)';
    } else {
      pill.hidden = true;
      statusEl.textContent = state.relations.length ? '已完成' : '待添加关系';
      statusEl.style.color = '';
    }
  }

  function toast(message) {
    const wrap = $('canvas-wrap');
    const t = document.createElement('div');
    t.className = 'toast';
    t.textContent = message;
    wrap.appendChild(t);
    $('live-region').textContent = message;
    setTimeout(() => t.remove(), 2600);
  }

  async function checkHealth() {
    try {
      const res = await request(API.health, { timeoutMs: 5000 });
      const data = await res.json();
      if (!data || data.ok !== true) throw new Error('health payload invalid');
      const partsText = [data.core && data.version ? data.core + ' ' + data.version : '', data.upstream ? 'upstream ' + data.upstream : ''].filter(Boolean).join(' · ');
      $('backend-readout').textContent = partsText || '后端正常';
    } catch (err) {
      $('backend-readout').textContent = '后端未连接：' + (err && err.message ? err.message : '无法访问 /api/health');
    }
  }

  // ---------------------------------------------------------------- document save / open / export
  function docSnapshot() {
    const v = state.view;
    const w = Math.max(1, cssW || 640);
    const graphs = state.relations.map((r) => ({
      color: r.color,
      relation: r.relation,
      show: r.visible,
      thickness: r.thickness,
    }));
    const zl = Math.log2(w / (v.xmax - v.xmin));
    return {
      // Upstream graphest schema (common/document.ts): writing these keys keeps
      // the file openable in the desktop app, and they are read back when
      // opening one of its .graphest files.
      version: 1,
      background: graphBg(),
      foreground: graphFg(),
      center: [(v.xmin + v.xmax) / 2, (v.ymin + v.ymax) / 2],
      zoomLevel: isFinite(zl) ? Math.round(zl) : 6,
      graphs,
      // Our own extras (unknown keys are ignored upstream): exact bounds, theme
      // and the view options that upstream stores outside the document.
      theme: state.theme,
      showGrid: state.showMajorGrid,
      showMajorGrid: state.showMajorGrid,
      showMinorGrid: state.showMinorGrid,
      showAxes: state.showAxes,
      highRes: state.highRes,
      view: { ...v },
      relations: graphs.map((g) => ({
        relation: g.relation, color: g.color, visible: g.show, thickness: g.thickness,
      })),
    };
  }

  // Upstream stores the viewport as a Leaflet-style center + zoom level, where
  // 1 coordinate length = 2^zoomLevel pixels (common/constants.ts).
  function viewFromCenterZoom(center, zoomLevel) {
    const cx = Number(center[0]);
    const cy = Number(center[1]);
    const z = clamp(Math.round(Number(zoomLevel) || 0), -512, 511);
    const w = Math.max(1, cssW || 640);
    const h = Math.max(1, cssH || 480);
    const sx = w / Math.pow(2, z);
    const sy = h / Math.pow(2, z);
    if (!isFinite(cx) || !isFinite(cy) || !(sx > 0) || !(sy > 0)) return null;
    return { xmin: cx - sx / 2, xmax: cx + sx / 2, ymin: cy - sy / 2, ymax: cy + sy / 2 };
  }

  // Picks a theme from an upstream background colour (luminance threshold).
  function themeFromBackground(bg) {
    const m = /^#([0-9a-fA-F]{6})$/.exec(String(bg || ''));
    if (!m) return null;
    const n = parseInt(m[1], 16);
    const lum = (0.2126 * ((n >> 16) & 255) + 0.7152 * ((n >> 8) & 255) + 0.0722 * (n & 255)) / 255;
    return lum < 0.5 ? 'dark' : 'light';
  }

  function download(filename, blob) {
    const a = document.createElement('a');
    const url = URL.createObjectURL(blob);
    a.href = url;
    a.download = filename;
    document.body.appendChild(a);
    a.click();
    a.remove();
    setTimeout(() => URL.revokeObjectURL(url), 5000);
  }

  function saveDoc() {
    try {
      const name = state.filename || DEFAULT_FILENAME;
      download(name, new Blob([JSON.stringify(docSnapshot(), null, 2)], { type: 'application/json' }));
      toast('文档已保存为 ' + name);
      setDirty(false);
    } catch (err) {
      toast('保存失败：' + (err && err.message ? err.message : String(err)));
    }
  }

  function openDocFile(file) {
    file.text().then((text) => {
      let data = null;
      try { data = JSON.parse(text); } catch (e) { data = null; }
      if (!data || typeof data !== 'object') { toast('打开失败：不是有效的文档 JSON'); return; }
      applyDoc(data);
      state.filename = file.name || DEFAULT_FILENAME;
      setDirty(false);
      toast('已打开 ' + baseName(state.filename));
    }).catch((err) => { toast('打开失败：' + (err && err.message ? err.message : String(err))); });
  }

  function applyDoc(data) {
    state.graphBackground = validColor(data.background) ? data.background.trim() : null;
    state.graphForeground = validColor(data.foreground) ? data.foreground.trim() : null;
    if (data.theme === 'light' || data.theme === 'dark') {
      setTheme(data.theme);
    } else {
      // Upstream files carry background/foreground instead of a theme name.
      const inferred = themeFromBackground(data.background);
      if (inferred) setTheme(inferred);
    }
    if (Array.isArray(data.view) && data.view.length === 4 && data.view.every((n) => typeof n === 'number' && isFinite(n))) {
      state.view = { xmin: data.view[0], xmax: data.view[1], ymin: data.view[2], ymax: data.view[3] };
    } else if (Array.isArray(data.center) && data.center.length === 2 && typeof data.zoomLevel === 'number') {
      const v = viewFromCenterZoom(data.center, data.zoomLevel);
      if (v) state.view = v;
    }
    if (typeof data.showMajorGrid === 'boolean') {
      setGridToggle('major', data.showMajorGrid);
    } else if (typeof data.showGrid === 'boolean') {
      setGridToggle('major', data.showGrid);
      setGridToggle('minor', data.showGrid);
    }
    if (typeof data.showMinorGrid === 'boolean') setGridToggle('minor', data.showMinorGrid);
    if (typeof data.showAxes === 'boolean') toggleAxes(data.showAxes);
    if (typeof data.highRes === 'boolean') state.highRes = data.highRes;
    for (const rel of state.relations) { // abort anything still in flight for removed rows
      if (rel.controller) { rel.controller.abort(); rel.controller = null; }
    }
    $('relation-list').textContent = '';
    state.relations = [];
    const GE = globalThis.GraphestEditor;
    // Our own files list "relations"; upstream .graphest files list "graphs".
    const rels = Array.isArray(data.relations) ? data.relations
      : (Array.isArray(data.graphs) ? data.graphs : []);
    for (const r of rels) {
      if (!r || typeof r.relation !== 'string' || !r.relation.trim()) continue;
      // Upstream normalizes every relation while parsing a document (document.ts:22),
      // so aliases such as asin() and ln() are shown in their canonical spelling.
      const text = GE && GE.normalizeRelation ? GE.normalizeRelation(r.relation.trim()) : r.relation.trim();
      addRelation(text, validColor(r.color) ? r.color : nextColor());
      const rel = state.relations[state.relations.length - 1];
      const show = typeof r.visible === 'boolean' ? r.visible
        : (typeof r.show === 'boolean' ? r.show : null);
      if (show !== null) setVisibility(rel, show);
      if (typeof r.thickness === 'number' && isFinite(r.thickness)) {
        setThickness(rel, clamp(Math.round(r.thickness), 0, 1000));
      }
    }
    drawScene();
    scheduleRender();
    updateCounts();
    syncMenuChecks();
  }

  // ---------------------------------------------------------------- persistence
  function scheduleSave() {
    markDirty();
    if (saveTimer) clearTimeout(saveTimer);
    saveTimer = setTimeout(() => {
      saveTimer = null;
      try { localStorage.setItem(STORAGE_KEY, JSON.stringify(docSnapshot())); } catch (e) { /* storage full or blocked */ }
    }, 400);
  }

  function restoreDoc() {
    try {
      const raw = localStorage.getItem(STORAGE_KEY);
      if (!raw) return false;
      applyDoc(JSON.parse(raw));
      return true;
    } catch (e) {
      return false;
    }
  }

  // ---------------------------------------------------------------- toolbar
  // ---------------------------------------------------------------- document lifecycle
  // Upstream shows the file name and an unsaved-edit marker in the title bar and
  // asks before throwing away unsaved work; the same state drives #doc-title.
  function baseName(path) {
    const s = String(path || '');
    const i = Math.max(s.lastIndexOf('/'), s.lastIndexOf('\\'));
    return i >= 0 ? s.slice(i + 1) : s;
  }

  function updateDocTitle() {
    const name = baseName(state.filename || DEFAULT_FILENAME);
    const el = $('doc-title');
    if (el) {
      el.textContent = name + (state.dirty ? ' \u2022' : '');
      el.title = (state.filename || DEFAULT_FILENAME) + (state.dirty ? '（有未保存的修改）' : '');
      el.classList.toggle('dirty', !!state.dirty);
    }
    document.title = (state.dirty ? '\u25cf ' : '') + name + ' \u2014 Graphest';
  }

  function setDirty(dirty) {
    state.dirty = !!dirty;
    updateDocTitle();
  }

  function markDirty() {
    if (!state.dirty) setDirty(true);
  }

  // ---------------------------------------------------------------- dialogs
  // Shared plumbing for the four modal windows: focus restore, Escape, and a
  // Tab trap so keyboard focus cannot wander into the page behind the dialog.
  const MODAL_IDS = ['export-modal', 'settings-modal', 'name-modal', 'confirm-modal', 'goto-modal', 'colors-modal'];
  let lastFocus = null;
  let nameAction = null;
  let confirmAction = null;

  function openModal(el, focusSel) {
    lastFocus = document.activeElement;
    el.hidden = false;
    const target = (focusSel && el.querySelector(focusSel)) || el.querySelector('.modal button, .modal input');
    if (target && target.focus) target.focus();
  }

  function closeModal(el) {
    if (!el || el.hidden) return;
    el.hidden = true;
    const back = lastFocus;
    lastFocus = null;
    if (back && back.focus && document.body.contains(back)) {
      try { back.focus(); } catch (e) { /* ignore */ }
    }
  }

  function trapTab(e, box) {
    const items = Array.prototype.slice.call(box.querySelectorAll('button, [href], input, select, textarea'))
      .filter((n) => !n.disabled && !n.hidden && n.offsetParent !== null);
    if (!items.length) return;
    const first = items[0];
    const last = items[items.length - 1];
    if (e.shiftKey && document.activeElement === first) { e.preventDefault(); last.focus(); }
    else if (!e.shiftKey && document.activeElement === last) { e.preventDefault(); first.focus(); }
  }

  function cancelModal(id) {
    if (id === 'export-modal') closeExportDialog();
    else if (id === 'settings-modal') closeSettingsDialog();
    else if (id === 'name-modal') { closeModal($('name-modal')); nameAction = null; }
    else if (id === 'confirm-modal') { closeModal($('confirm-modal')); confirmAction = null; }
    else if (id === 'goto-modal') closeModal($('goto-modal'));
    else if (id === 'colors-modal') closeColorsDialog(true);
  }

  function bindModalKeys() {
    for (const id of MODAL_IDS) {
      const el = $(id);
      el.addEventListener('keydown', (e) => {
        if (e.key === 'Escape') { e.preventDefault(); e.stopPropagation(); cancelModal(id); }
        else if (e.key === 'Tab') trapTab(e, el.querySelector('.modal'));
      });
    }
  }

  // --- save-as / rename
  function openNameDialog(title, label, value, onOk) {
    $('name-title').textContent = title;
    $('name-label').textContent = label;
    $('name-msg').textContent = '';
    $('name-input').value = value || '';
    nameAction = onOk;
    openModal($('name-modal'), '#name-input');
    $('name-input').select();
  }

  function confirmNameDialog() {
    const raw = $('name-input').value.trim();
    if (!raw) { $('name-msg').textContent = '文件名不能为空。'; return; }
    const act = nameAction;
    closeModal($('name-modal'));
    nameAction = null;
    if (act) act(raw);
  }

  function bindNameDialog() {
    $('name-ok').addEventListener('click', confirmNameDialog);
    $('name-cancel').addEventListener('click', () => cancelModal('name-modal'));
    $('name-input').addEventListener('keydown', (e) => {
      if (e.key === 'Enter') { e.preventDefault(); confirmNameDialog(); }
    });
    $('name-modal').addEventListener('click', (e) => { if (e.target === $('name-modal')) cancelModal('name-modal'); });
  }

  // --- unsaved-changes confirmation
  function confirmDiscard(message, onConfirm) {
    $('confirm-text').textContent = message;
    confirmAction = onConfirm;
    openModal($('confirm-modal'), '#confirm-cancel');
  }

  function bindConfirmDialog() {
    $('confirm-ok').addEventListener('click', () => {
      const act = confirmAction;
      confirmAction = null;
      closeModal($('confirm-modal'));
      if (act) act();
    });
    $('confirm-cancel').addEventListener('click', () => cancelModal('confirm-modal'));
    $('confirm-modal').addEventListener('click', (e) => { if (e.target === $('confirm-modal')) cancelModal('confirm-modal'); });
  }

  function unsavedGuard(message, action) {
    if (state.dirty) confirmDiscard(message, action); else action();
  }

  // --- settings (upstream common/settings.ts)
  function fillSettingsDialog() {
    const si = systemInfo();
    const cpu = $('set-cpu');
    cpu.max = String(si.logicalCores);
    cpu.value = String(appSettings.cpuLimit);
    $('set-cpu-unit').textContent = '核（共 ' + si.logicalCores + ' 核）';
    const mem = $('set-mem');
    mem.max = String(si.memory);
    mem.value = String(appSettings.memoryLimit);
    const par = $('set-parallel');
    par.max = String(maxRenderingParallelism());
    par.value = String(renderingParallelism());
    $('set-parallel-unit').textContent = '条（默认 ' + defaultRenderingParallelism() + '）';
    $('settings-note').textContent = 'CPU 上限同时限制预览与导出的线程数；并行处理决定同时渲染多少条关系。'
      + '预览渲染超时为 ' + Math.round(PREVIEW_RENDER_TIMEOUT_MS / 1000) + ' 秒，导出为 '
      + Math.round(EXPORT_RENDER_TIMEOUT_MS / 1000) + ' 秒。';
  }

  function openSettingsDialog() {
    fillSettingsDialog();
    openModal($('settings-modal'), '#set-cpu');
  }

  function closeSettingsDialog() {
    applySettingsDialog();
    closeModal($('settings-modal'));
  }

  function applySettingsDialog() {
    const si = systemInfo();
    const cpu = clamp(Math.round(Number($('set-cpu').value)) || appSettings.cpuLimit, 1, si.logicalCores);
    const mem = clamp(Math.round(Number($('set-mem').value)) || appSettings.memoryLimit, 1, si.memory);
    const par = clamp(Math.round(Number($('set-parallel').value)) || renderingParallelism(), 1, maxRenderingParallelism());
    if (cpu === appSettings.cpuLimit && mem === appSettings.memoryLimit && par === appSettings.renderingParallelism) return;
    appSettings.cpuLimit = cpu;
    appSettings.memoryLimit = mem;
    appSettings.renderingParallelism = par;
    saveSettings();
    scheduleRender();
  }

  function bindSettingsDialog() {
    $('settings-close').addEventListener('click', () => cancelModal('settings-modal'));
    $('settings-modal').addEventListener('click', (e) => { if (e.target === $('settings-modal')) cancelModal('settings-modal'); });
    for (const id of ['set-cpu', 'set-mem', 'set-parallel']) {
      $(id).addEventListener('keydown', (e) => {
        if (e.key === 'Enter') { e.preventDefault(); cancelModal('settings-modal'); }
      });
    }
  }

  // ---------------------------------------------------------------- menu bar
  // --- go to (upstream GoToDialog.tsx): x, y and zoom level, validated per field
  const GOTO_NUMBER_RE = /^\s*[+-]?(\d+(\.\d*)?|\.\d+)([Ee][+-]?\d+)?\s*$/;
  const GOTO_INTEGER_RE = /^\s*[+-]?\d+\s*$/;

  function parseGoTo(xText, yText, zText) {
    let z = null;
    if (GOTO_INTEGER_RE.test(zText)) {
      const n = Number(zText);
      if (Number.isFinite(n) && n >= MIN_ZOOM_LEVEL && n <= MAX_ZOOM_LEVEL) z = n;
    }
    const parseCoord = (text) => {
      if (!GOTO_NUMBER_RE.test(text) || !Number.isFinite(Number(text))) {
        return { ok: null, err: '请输入数字。' };
      }
      const n = Number(text);
      if (z !== null) {
        const m = maxCoordinate(z);
        if (n < -m || n > m) return { ok: null, err: '请输入 ' + (-m) + ' 到 ' + m + ' 之间的数。' };
      }
      return { ok: n, err: null };
    };
    return {
      x: parseCoord(xText),
      y: parseCoord(yText),
      z: { ok: z, err: z === null ? '请输入 ' + MIN_ZOOM_LEVEL + ' 到 ' + MAX_ZOOM_LEVEL + ' 之间的整数。' : null },
    };
  }

  function updateGoToDialog() {
    const p = parseGoTo($('goto-x').value, $('goto-y').value, $('goto-z').value);
    $('goto-x-err').textContent = p.x.err || '';
    $('goto-y-err').textContent = p.y.err || '';
    $('goto-z-err').textContent = p.z.err || '';
    $('goto-ok').disabled = !!(p.x.err || p.y.err || p.z.err);
    return p;
  }

  function openGoToDialog() {
    $('goto-x').value = String((state.view.xmin + state.view.xmax) / 2);
    $('goto-y').value = String((state.view.ymin + state.view.ymax) / 2);
    $('goto-z').value = String(currentZoomLevel());
    updateGoToDialog();
    openModal($('goto-modal'), '#goto-x');
  }

  function applyGoToDialog() {
    const p = updateGoToDialog();
    if (p.x.err || p.y.err || p.z.err) return;
    closeModal($('goto-modal'));
    goTo([p.x.ok, p.y.ok], p.z.ok);
  }

  function bindGoToDialog() {
    for (const id of ['goto-x', 'goto-y', 'goto-z']) $(id).addEventListener('input', updateGoToDialog);
    $('goto-ok').addEventListener('click', applyGoToDialog);
    $('goto-cancel').addEventListener('click', () => closeModal($('goto-modal')));
    $('goto-modal').addEventListener('click', (e) => { if (e.target === $('goto-modal')) closeModal($('goto-modal')); });
    for (const id of ['goto-x', 'goto-y', 'goto-z']) {
      $(id).addEventListener('keydown', (e) => {
        if (e.key === 'Enter') { e.preventDefault(); applyGoToDialog(); }
      });
    }
  }

  // --- colours (upstream ColorsDialog.tsx): the graph background and the axes /
  // grid colour, stored in the document and shared by the preview and the export.
  let colorsBefore = null;

  function syncColorsDialog() {
    $('col-bg').value = colorParts(graphBg()).hex;
    $('col-fg').value = colorParts(graphFg()).hex;
    $('col-bg-text').value = graphBg();
    $('col-fg-text').value = graphFg();
  }

  function applyColorsDialog() {
    const bgText = $('col-bg-text').value.trim();
    const fgText = $('col-fg-text').value.trim();
    if (validColor(bgText)) state.graphBackground = bgText;
    if (validColor(fgText)) state.graphForeground = fgText;
    $('col-bg').value = colorParts(graphBg()).hex;
    $('col-fg').value = colorParts(graphFg()).hex;
    drawScene();
    scheduleSave();
  }

  function openColorsDialog() {
    colorsBefore = { bg: state.graphBackground, fg: state.graphForeground };
    syncColorsDialog();
    openModal($('colors-modal'), '#col-bg');
  }

  function closeColorsDialog(revert) {
    if (revert && colorsBefore) {
      state.graphBackground = colorsBefore.bg;
      state.graphForeground = colorsBefore.fg;
      drawScene();
      scheduleSave();
    }
    colorsBefore = null;
    closeModal($('colors-modal'));
  }

  function bindColorsDialog() {
    $('col-bg').addEventListener('input', () => {
      $('col-bg-text').value = $('col-bg').value;
      applyColorsDialog();
    });
    $('col-fg').addEventListener('input', () => {
      $('col-fg-text').value = $('col-fg').value;
      applyColorsDialog();
    });
    for (const id of ['col-bg-text', 'col-fg-text']) {
      $(id).addEventListener('input', applyColorsDialog);
      $(id).addEventListener('keydown', (e) => {
        if (e.key === 'Enter') { e.preventDefault(); closeColorsDialog(false); }
      });
    }
    $('colors-ok').addEventListener('click', () => closeColorsDialog(false));
    $('colors-cancel').addEventListener('click', () => closeColorsDialog(true));
    $('colors-modal').addEventListener('click', (e) => { if (e.target === $('colors-modal')) closeColorsDialog(true); });
  }

  // Mirrors upstream renderer/MenuBar.tsx: File / Graph / Window / Help, with the
  // same commands and accelerators, all keyboard reachable.
  const menuState = { open: null };

  function menuIds() {
    return Array.prototype.map.call(document.querySelectorAll('.menu-btn'), (b) => b.id.replace('menu-', ''));
  }

  function closeMenus() {
    if (!menuState.open) return;
    const btn = $('menu-' + menuState.open);
    const pop = $('menu-' + menuState.open + '-pop');
    if (btn) btn.setAttribute('aria-expanded', 'false');
    if (pop) pop.hidden = true;
    menuState.open = null;
  }

  function openMenu(id, focusFirst) {
    closeMenus();
    const btn = $('menu-' + id);
    const pop = $('menu-' + id + '-pop');
    if (!btn || !pop) return;
    btn.setAttribute('aria-expanded', 'true');
    pop.hidden = false;
    menuState.open = id;
    if (focusFirst) {
      const first = pop.querySelector('.menu-item');
      if (first) first.focus();
    }
  }

  function stepMenu(dir) {
    const ids = menuIds();
    const i = ids.indexOf(menuState.open);
    const next = ids[(i + dir + ids.length) % ids.length];
    openMenu(next, true);
  }

  function runCommand(cmd) {
    const fn = COMMANDS[cmd];
    if (fn) fn();
  }

  function syncMenuChecks() {
    const byCmd = {};
    for (const el of document.querySelectorAll('.menu-item[data-command]')) byCmd[el.dataset.command] = el;
    const check = (cmd, on) => { if (byCmd[cmd]) byCmd[cmd].setAttribute('aria-checked', String(!!on)); };
    check('major', state.showMajorGrid);
    check('minor', state.showMinorGrid);
    check('axes', state.showAxes);
    check('hires', state.highRes);
    if (byCmd.abort) {
      const busy = state.relations.some((r) => r.status === 'rendering');
      byCmd.abort.setAttribute('aria-disabled', String(!busy));
    }
  }

  function bindMenuBar() {
    const nav = $('menubar');
    for (const btn of nav.querySelectorAll('.menu-btn')) {
      const id = btn.id.replace('menu-', '');
      btn.addEventListener('click', (e) => {
        e.stopPropagation();
        if (menuState.open === id) closeMenus(); else openMenu(id);
      });
      btn.addEventListener('mouseenter', () => { if (menuState.open && menuState.open !== id) openMenu(id); });
      btn.addEventListener('keydown', (e) => {
        const ids = menuIds();
        const i = ids.indexOf(id);
        if (e.key === 'ArrowDown' || e.key === 'Enter' || e.key === ' ') {
          e.preventDefault();
          openMenu(id, true);
        } else if (e.key === 'ArrowRight') {
          e.preventDefault();
          const n = ids[(i + 1) % ids.length];
          if (menuState.open) openMenu(n, true); else $('menu-' + n).focus();
        } else if (e.key === 'ArrowLeft') {
          e.preventDefault();
          const n = ids[(i - 1 + ids.length) % ids.length];
          if (menuState.open) openMenu(n, true); else $('menu-' + n).focus();
        } else if (e.key === 'Escape') {
          closeMenus();
        }
      });
    }

    nav.addEventListener('click', (e) => {
      const item = e.target.closest('.menu-item');
      if (!item || item.getAttribute('aria-disabled') === 'true') return;
      const cmd = item.dataset.command;
      const openId = menuState.open;
      closeMenus();
      // Return focus to the menu button before the command runs so a dialog it
      // opens restores focus there on close, not to a hidden item.
      if (openId) { const b = $('menu-' + openId); if (b) b.focus(); }
      runCommand(cmd);
    });

    nav.addEventListener('keydown', (e) => {
      const item = e.target.closest('.menu-item');
      if (!item) return;
      const pop = item.closest('.menu-pop');
      const items = Array.prototype.slice.call(pop.querySelectorAll('.menu-item'));
      const i = items.indexOf(item);
      if (e.key === 'ArrowDown') { e.preventDefault(); items[(i + 1) % items.length].focus(); }
      else if (e.key === 'ArrowUp') { e.preventDefault(); items[(i - 1 + items.length) % items.length].focus(); }
      else if (e.key === 'Home') { e.preventDefault(); items[0].focus(); }
      else if (e.key === 'End') { e.preventDefault(); items[items.length - 1].focus(); }
      else if (e.key === 'ArrowRight') { e.preventDefault(); stepMenu(1); }
      else if (e.key === 'ArrowLeft') { e.preventDefault(); stepMenu(-1); }
      else if (e.key === 'Escape') {
        e.preventDefault();
        const id = menuState.open;
        closeMenus();
        if (id) $('menu-' + id).focus();
      } else if (e.key === 'Enter' || e.key === ' ') {
        e.preventDefault();
        item.click();
      } else if (e.key === 'Tab') {
        closeMenus();
      }
    });

    document.addEventListener('click', (e) => {
      if (menuState.open && !e.target.closest('#menubar')) closeMenus();
    });
  }

  // ---------------------------------------------------------------- commands
  function toggleHighRes(force) {
    state.highRes = typeof force === 'boolean' ? force : !state.highRes;
    syncMenuChecks();
    scheduleRender();
    scheduleSave();
  }

  function newDocument() {
    unsavedGuard('当前文档有未保存的修改，确定要新建吗？', () => {
      applyDoc({
        version: 1,
        theme: state.theme,
        showMajorGrid: true,
        showMinorGrid: true,
        showAxes: true,
        view: { ...DEFAULT_VIEW },
        relations: [{ relation: DEFAULT_RELATION, color: PALETTE[0], visible: true, thickness: 1 }],
      });
      state.filename = null;
      setDirty(false);
      toast('已新建文档');
    });
  }

  function openDocument() {
    unsavedGuard('当前文档有未保存的修改，确定要打开其他文档吗？', () => $('doc-file').click());
  }

  function saveDocumentAs() {
    openNameDialog('另存为', '文件名', state.filename || DEFAULT_FILENAME, (name) => {
      state.filename = /\.(graphest|json)$/i.test(name) ? name : name + '.graphest';
      saveDoc();
    });
  }

  function abortAll() {
    let n = 0;
    for (const rel of state.relations) {
      if (rel.controller) { rel.controller.abort(); rel.controller = null; n++; }
      if (rel.status === 'rendering') { rel.status = 'idle'; rel.partial = false; updateRow(rel); }
    }
    updateRenderPill();
    syncMenuChecks();
    if (n) toast('已中止 ' + n + ' 条计算');
  }

  function goOrigin() {
    const v = state.view;
    const cx = (v.xmin + v.xmax) / 2;
    const cy = (v.ymin + v.ymax) / 2;
    setViewRange({ xmin: v.xmin - cx, xmax: v.xmax - cx, ymin: v.ymin - cy, ymax: v.ymax - cy });
    syncViewInputs();
  }

  function setViewRange(v) {
    state.view = { xmin: v.xmin, xmax: v.xmax, ymin: v.ymin, ymax: v.ymax };
    drawScene();
    scheduleRender();
    scheduleSave();
  }

  function toggleFullscreen() {
    if (!document.fullscreenElement) {
      if (document.documentElement.requestFullscreen) {
        document.documentElement.requestFullscreen().catch(() => { /* denied by the browser */ });
      }
    } else if (document.exitFullscreen) {
      document.exitFullscreen().catch(() => { /* ignore */ });
    }
  }

  function openHelp(kind) {
    const url = HELP_URLS[kind] || HELP_URLS.guide;
    window.open(url, '_blank', 'noopener');
  }

  const COMMANDS = {
    new: newDocument,
    open: openDocument,
    save: saveDoc,
    saveas: saveDocumentAs,
    export: openExportDialog,
    settings: openSettingsDialog,
    axes: () => toggleAxes(),
    major: () => toggleGrid(),
    minor: () => toggleMinorGrid(),
    hires: () => toggleHighRes(),
    abort: abortAll,
    goto: openGoToDialog,
    colors: openColorsDialog,
    fullscreen: toggleFullscreen,
    guide: () => openHelp('guide'),
    releases: () => openHelp('releases'),
    examples: () => openHelp('examples'),
  };

  // ---------------------------------------------------------------- global keys
  function isTextEntry(el) {
    if (!el) return false;
    const tag = el.tagName;
    return tag === 'INPUT' || tag === 'TEXTAREA' || tag === 'SELECT' || !!el.isContentEditable;
  }

  function openModalElement() {
    for (const id of MODAL_IDS) {
      const el = $(id);
      if (el && !el.hidden) return el;
    }
    return null;
  }

  function bindGlobalKeys() {
    document.addEventListener('keydown', (e) => {
      if (openModalElement()) return; // the dialog owns the keyboard while it is open
      if (e.key === 'F1') { e.preventDefault(); openHelp('guide'); return; }
      if (e.key === 'F11') { e.preventDefault(); toggleFullscreen(); return; }
      // Menu bar access keys (MenuBar.tsx:239,342-347): F10 toggles the first menu,
      // Alt+letter opens the menu whose label has that underlined letter. Alt+letter
      // inside a text entry stays with the editor (symbol shortcuts).
      if (e.key === 'F10') {
        e.preventDefault();
        if (menuState.open) { const id = menuState.open; closeMenus(); $('menu-' + id).focus(); }
        else openMenu('file', true);
        return;
      }
      if (e.altKey && !e.ctrlKey && !e.metaKey && !isTextEntry(e.target)) {
        const byKey = { KeyF: 'file', KeyG: 'graph', KeyW: 'window', KeyH: 'help' };
        const id = byKey[e.code];
        if (id) { e.preventDefault(); openMenu(id, true); return; }
      }
      const mod = e.ctrlKey || e.metaKey;
      if (!mod) return;
      const k = e.key.length === 1 ? e.key.toLowerCase() : e.key;
      if (k === 'n') { e.preventDefault(); newDocument(); }
      else if (k === 'o') { e.preventDefault(); openDocument(); }
      else if (k === 's') { e.preventDefault(); if (e.shiftKey) saveDocumentAs(); else saveDoc(); }
      else if (k === 'e') { e.preventDefault(); openExportDialog(); }
      else if (k === ',') { e.preventDefault(); openSettingsDialog(); }
      else if (k === '.') { e.preventDefault(); abortAll(); }
      else if (k === '1') { e.preventDefault(); toggleAxes(); }
      else if (k === '2') { e.preventDefault(); toggleGrid(); }
      else if (k === '3') { e.preventDefault(); toggleMinorGrid(); }
    });
  }


  function setGridToggle(which, force) {
    if (which === 'minor') {
      state.showMinorGrid = typeof force === 'boolean' ? force : !state.showMinorGrid;
      $('btn-grid-minor').setAttribute('aria-pressed', String(state.showMinorGrid));
    } else {
      state.showMajorGrid = typeof force === 'boolean' ? force : !state.showMajorGrid;
      $('btn-grid').setAttribute('aria-pressed', String(state.showMajorGrid));
    }
  }

  function toggleGrid(force) {
    setGridToggle('major', force);
    drawScene();
    scheduleSave();
  }

  function toggleMinorGrid(force) {
    setGridToggle('minor', force);
    drawScene();
    scheduleSave();
  }

  function toggleAxes(force) {
    state.showAxes = typeof force === 'boolean' ? force : !state.showAxes;
    $('btn-axes').setAttribute('aria-pressed', String(state.showAxes));
    drawScene();
    scheduleSave();
  }

  function bindToolbar() {
    $('btn-add').addEventListener('click', submitRelation);
    $('add-btn').addEventListener('click', submitRelation);
    $('clear-btn').addEventListener('click', () => {
      $('relation-input').value = '';
      state.parse = { text: '', ok: false, type: null, error: null };
      setParseStatus({ ok: null });
      $('relation-input').focus();
      renderEditor();
    });
    $('btn-reset').addEventListener('click', resetView);
    $('btn-zoom-in').addEventListener('click', (e) => zoomBy(e.shiftKey ? 3 : 1, cssW / 2, cssH / 2));
    $('btn-zoom-out').addEventListener('click', (e) => zoomBy(e.shiftKey ? -3 : -1, cssW / 2, cssH / 2));
    $('btn-grid').addEventListener('click', () => toggleGrid());
    $('btn-grid-minor').addEventListener('click', () => toggleMinorGrid());
    $('btn-axes').addEventListener('click', () => toggleAxes());
    $('btn-theme').addEventListener('click', () => setTheme(state.theme === 'dark' ? 'light' : 'dark'));
    $('btn-save').addEventListener('click', saveDoc);
    $('btn-open').addEventListener('click', () => $('doc-file').click());
    $('doc-file').addEventListener('change', (e) => {
      const file = e.target.files && e.target.files[0];
      if (file) openDocFile(file);
      e.target.value = '';
    });
    $('btn-export').addEventListener('click', openExportDialog);
    $('ex-run').addEventListener('click', () => { runExport(); });
    $('ex-retry').addEventListener('click', () => { runExport(); });
    $('ex-cancel').addEventListener('click', cancelExport);
    $('ex-close').addEventListener('click', closeExportDialog);
    $('export-modal').addEventListener('click', (e) => {
      if (e.target === $('export-modal')) closeExportDialog(); // backdrop click closes
    });
    for (const id of ['ex-width', 'ex-height', 'ex-xmin', 'ex-xmax', 'ex-ymin', 'ex-ymax', 'ex-ssaa', 'ex-threads']) {
      $(id).addEventListener('input', () => {
        const w = Math.round(Number($('ex-width').value));
        const h = Math.round(Number($('ex-height').value));
        if (isFinite(w) && isFinite(h)) $('ex-pixels').textContent = (w * h).toLocaleString() + ' px';
      });
    }
    $('btn-rail').addEventListener('click', () => {
      const rail = $('rail');
      const open = rail.classList.toggle('open');
      $('btn-rail').setAttribute('aria-expanded', String(open));
    });
    const relationInput = $('relation-input');
    relationInput.addEventListener('keydown', (e) => {
      const GE = globalThis.GraphestEditor;
      if (GE && GE.handleAltShortcut(relationInput, e)) { e.preventDefault(); return; }
      if (e.key === 'Enter') { e.preventDefault(); submitRelation(); }
    });
    relationInput.addEventListener('input', scheduleParse);
    if (globalThis.GraphestEditor) {
      relationEditor = globalThis.GraphestEditor.attachRelationEditor(relationInput, {
        getError: currentEditorError,
      });
      populateSymbols();
    }
  }

  function currentEditorError() {
    const st = state.parse;
    if (!st || st.ok !== false || !st.error) return null;
    if (st.text !== $('relation-input').value.trim()) return null;
    return st.error;
  }

  function renderEditor() {
    if (relationEditor) relationEditor.render();
  }

  function populateSymbols() {
    const row = $('symbols-row');
    if (!row) return;
    row.textContent = '';
    const input = $('relation-input');
    const GE = globalThis.GraphestEditor;
    const symbols = (GE && GE.SYMBOLS) || [];
    for (const sym of symbols) {
      const btn = document.createElement('button');
      btn.type = 'button';
      btn.textContent = sym.label;
      btn.title = sym.title || sym.label;
      btn.setAttribute('aria-label', '插入 ' + (sym.title || sym.label));
      btn.addEventListener('mousedown', (e) => e.preventDefault());
      btn.addEventListener('click', () => {
        if (sym.left !== undefined) GE.insertPairAtSelection(input, sym.left, sym.right);
        else GE.insertTextAtSelection(input, sym.text !== undefined ? sym.text : sym.label);
        input.focus();
        renderEditor();
      });
      row.appendChild(btn);
    }
  }


  // ---------------------------------------------------------------- view range panel
  function round6(v) { return parseFloat(v.toPrecision(6)); }

  function syncViewInputs() {
    const host = document.activeElement && document.activeElement.closest
      ? document.activeElement.closest('.view-range-block')
      : null;
    if (host) return; // don't clobber values while the user is editing them
    const v = state.view;
    $('vr-xmin').value = round6(v.xmin);
    $('vr-xmax').value = round6(v.xmax);
    $('vr-ymin').value = round6(v.ymin);
    $('vr-ymax').value = round6(v.ymax);
  }

  function applyViewInputs() {
    const box = $('vr-status');
    box.textContent = '';
    box.className = 'parse-status';
    const nums = [$('vr-xmin').value, $('vr-xmax').value, $('vr-ymin').value, $('vr-ymax').value];
    if (nums.some((s) => !isFinite(Number(s)))) {
      box.classList.add('err');
      box.textContent = '请输入四个有效数字。';
      return;
    }
    const xmin = Number(nums[0]), xmax = Number(nums[1]);
    const ymin = Number(nums[2]), ymax = Number(nums[3]);
    if (!(xmin < xmax) || !(ymin < ymax)) {
      box.classList.add('err');
      box.textContent = '需要 xmin < xmax 且 ymin < ymax。';
      return;
    }
    state.view = { xmin, xmax, ymin, ymax };
    drawScene();
    scheduleRender();
    scheduleSave();
    box.classList.add('ok');
    box.textContent = '视图范围已应用';
    toast('视图范围已应用');
  }

  function bindViewRange() {
    $('vr-apply').addEventListener('click', applyViewInputs);
    $('vr-reset').addEventListener('click', () => {
      state.view = { ...DEFAULT_VIEW };
      drawScene();
      scheduleRender();
      scheduleSave();
      syncViewInputs();
    });
    for (const id of ['vr-xmin', 'vr-xmax', 'vr-ymin', 'vr-ymax']) {
      $(id).addEventListener('keydown', (e) => {
        if (e.key === 'Enter') { e.preventDefault(); applyViewInputs(); }
      });
    }
  }

  // ---------------------------------------------------------------- export dialog
  const LIGHT_GRID = { '--grid-minor': 'rgba(27,34,48,0.055)', '--grid-major': 'rgba(27,34,48,0.11)', '--axis': 'rgba(27,34,48,0.45)', '--muted': '#57616f' };
  const DARK_GRID = { '--grid-minor': 'rgba(231,235,242,0.07)', '--grid-major': 'rgba(231,235,242,0.14)', '--axis': 'rgba(231,235,242,0.55)', '--muted': '#9aa4b5' };
  const exportRun = { running: false, aborted: false, controllers: [] };

  function exportColorsFor(bg) {
    if (bg === 'document') return graphColorMap();
    return bg === 'dark' ? DARK_GRID : LIGHT_GRID;
  }

  function exportBgColor(bg) {
    if (bg === 'document') return graphBg();
    if (bg === 'white') return '#ffffff';
    if (bg === 'dark') return '#0d1117';
    if (bg === 'theme') return themeVars['--canvas-bg'] || (state.theme === 'dark' ? '#0d1117' : '#ffffff');
    return null; // transparent
  }

  // ---- export helpers (per-tile timeout, linear alpha, per-tile messages)
  const EXPORT_NAME_BAD = '\\/:*?"<>|';
  function defaultExportName() {
    const d = new Date();
    const pad = (n) => String(n).padStart(2, '0');
    return 'graphest-' + d.getFullYear() + pad(d.getMonth() + 1) + pad(d.getDate()) + '-' + pad(d.getHours()) + pad(d.getMinutes()) + '.png';
  }
  function exportFileName(value) {
    let name = typeof value === 'string' ? value.trim() : '';
    for (const ch of EXPORT_NAME_BAD) name = name.split(ch).join('_');
    if (!name) return defaultExportName();
    if (!/\.png$/i.test(name)) name += '.png';
    return name;
  }

  function renderExportMessages(rows) {
    const list = $('export-messages');
    if (!list) return;
    list.textContent = '';
    list.hidden = !rows.length;
    for (const row of rows) {
      const li = document.createElement('li');
      const rel = document.createElement('span');
      rel.className = 'ex-rel';
      rel.textContent = row.relation;
      rel.title = row.message || row.relation;
      const state = document.createElement('span');
      state.className = 'ex-state' + (row.tone ? ' ex-state--' + row.tone : '');
      state.textContent = row.state;
      li.appendChild(rel);
      li.appendChild(state);
      list.appendChild(li);
    }
  }

  // Linear-light sRGB compositing (upstream correctAlpha): blend the stroke
  // layer over the background in linear space, then encode back to sRGB.
  let srgbToLinearLut = null;
  let linearToSrgbLut = null;
  function linearLuts() {
    if (srgbToLinearLut) return;
    srgbToLinearLut = new Float32Array(256);
    for (let i = 0; i < 256; i++) {
      const c = i / 255;
      srgbToLinearLut[i] = c <= 0.04045 ? c / 12.92 : Math.pow((c + 0.055) / 1.055, 2.4);
    }
    linearToSrgbLut = new Uint8Array(4097);
    for (let i = 0; i <= 4096; i++) {
      const v = i / 4096;
      const s = v <= 0.0031308 ? v * 12.92 : 1.055 * Math.pow(v, 1 / 2.4) - 0.055;
      linearToSrgbLut[i] = Math.round(clamp(s, 0, 1) * 255);
    }
  }
  function compositeLinear(dstCtx, srcCanvas, W, H) {
    linearLuts();
    const d = dstCtx.getImageData(0, 0, W, H);
    const s = srcCanvas.getContext('2d').getImageData(0, 0, W, H);
    const dd = d.data;
    const ss = s.data;
    for (let i = 0; i < dd.length; i += 4) {
      const a = ss[i + 3] / 255;
      if (a === 0) continue;
      const ia = 1 - a;
      for (let k = 0; k < 3; k++) {
        const v = srgbToLinearLut[ss[i + k]] * a + srgbToLinearLut[dd[i + k]] * ia;
        dd[i + k] = linearToSrgbLut[Math.max(0, Math.min(4096, Math.round(v * 4096)))];
      }
      dd[i + 3] = Math.round((a + (dd[i + 3] / 255) * ia) * 255);
    }
    dstCtx.putImageData(d, 0, 0);
  }

  function defaultExportSettings() {
    let saved = null;
    try { saved = JSON.parse(localStorage.getItem(EXPORT_SETTINGS_KEY) || 'null'); } catch (e) { saved = null; }
    const v = state.view;
    const s = saved || {};
    return {
      width: clamp(Math.round(s.width) || cssW, 1, 4096),
      height: clamp(Math.round(s.height) || cssH, 1, 4096),
      xmin: isFinite(s.xmin) ? s.xmin : v.xmin,
      xmax: isFinite(s.xmax) ? s.xmax : v.xmax,
      ymin: isFinite(s.ymin) ? s.ymin : v.ymin,
      ymax: isFinite(s.ymax) ? s.ymax : v.ymax,
      ssaa: clamp(Math.round(s.ssaa) || 1, 1, 4),
      threads: clamp(Math.round(s.threads) || 1, 1, maxThreads()),
      timeout: clamp(Math.round(s.timeout) || EXPORT_RENDER_TIMEOUT_MS, 100, 600000),
      correctAlpha: typeof s.correctAlpha === 'boolean' ? s.correctAlpha : false,
      filename: exportFileName(s.filename),
      background: ['document', 'transparent', 'white', 'dark', 'theme'].includes(s.background) ? s.background : 'document',
      showGrid: typeof s.showGrid === 'boolean' ? s.showGrid : state.showMajorGrid,
      showMinorGrid: typeof s.showMinorGrid === 'boolean' ? s.showMinorGrid : state.showMinorGrid,
      showAxes: typeof s.showAxes === 'boolean' ? s.showAxes : state.showAxes,
    };
  }

  function fillExportDialog() {
    const s = defaultExportSettings();
    $('ex-width').value = String(s.width);
    $('ex-height').value = String(s.height);
    $('ex-xmin').value = round6(s.xmin);
    $('ex-xmax').value = round6(s.xmax);
    $('ex-ymin').value = round6(s.ymin);
    $('ex-ymax').value = round6(s.ymax);
    $('ex-ssaa').value = String(s.ssaa);
    const threadsSel = $('ex-threads');
    threadsSel.textContent = '';
    for (let t = 1; t <= maxThreads(); t++) {
      const o = document.createElement('option');
      o.value = String(t);
      o.textContent = String(t);
      threadsSel.appendChild(o);
    }
    threadsSel.value = String(s.threads);
    $('ex-timeout').value = String(s.timeout);
    $('ex-timeout-err').textContent = '';
    $('ex-alpha').checked = s.correctAlpha;
    $('ex-filename').value = s.filename;
    $('ex-filename-err').textContent = '';
    renderExportMessages([]);
    $('ex-bg').value = s.background;
    $('ex-grid').checked = s.showGrid;
    $('ex-minor-grid').checked = s.showMinorGrid;
    $('ex-axes').checked = s.showAxes;
    $('ex-pixels').textContent = (s.width * s.height).toLocaleString() + ' px';
    $('export-error').textContent = '';
    $('export-error').className = 'modal-error';
    updateExportButtons();
  }

  function readExportSettings() {
    const box = $('export-error');
    box.textContent = '';
    box.className = 'modal-error';
    $('ex-timeout-err').textContent = '';
    $('ex-filename-err').textContent = '';
    const width = Math.round(Number($('ex-width').value));
    const height = Math.round(Number($('ex-height').value));
    const xmin = Number($('ex-xmin').value), xmax = Number($('ex-xmax').value);
    const ymin = Number($('ex-ymin').value), ymax = Number($('ex-ymax').value);
    const ssaa = Math.round(Number($('ex-ssaa').value));
    const threads = Math.round(Number($('ex-threads').value));
    const timeout = Math.round(Number($('ex-timeout').value));
    const rawName = $('ex-filename').value.trim();
    let cleanedName = rawName;
    for (const ch of EXPORT_NAME_BAD) cleanedName = cleanedName.split(ch).join('_');
    $('ex-filename-err').textContent = cleanedName !== rawName ? '已替换文件名中的非法字符。' : '';
    if (!isFinite(width) || !isFinite(height) || width < 1 || width > 4096 || height < 1 || height > 4096) {
      box.textContent = '像素尺寸必须是 1..4096 之间的整数。';
      return null;
    }
    if (!isFinite(xmin) || !isFinite(xmax) || !isFinite(ymin) || !isFinite(ymax) || !(xmin < xmax) || !(ymin < ymax)) {
      box.textContent = 'XY 范围必须是数字，且 xmin < xmax、ymin < ymax。';
      return null;
    }
    if (!(ssaa >= 1 && ssaa <= 4)) {
      box.textContent = 'SSAA 必须是 1..4。';
      return null;
    }
    if (!(threads >= 1 && threads <= maxThreads())) {
      box.textContent = '线程数必须是 1..' + maxThreads() + '。';
      return null;
    }
    if (!isFinite(timeout) || timeout < 100 || timeout > 600000) {
      $('ex-timeout-err').textContent = '每块超时必须是 100..600000 毫秒之间的整数。';
      return null;
    }
    return { width, height, xmin, xmax, ymin, ymax, ssaa, threads, timeout,
             correctAlpha: $('ex-alpha').checked, filename: exportFileName(rawName),
             background: $('ex-bg').value,
             showGrid: $('ex-grid').checked, showMinorGrid: $('ex-minor-grid').checked,
             showAxes: $('ex-axes').checked };
  }

  function updateExportButtons() {
    const running = exportRun.running;
    $('ex-run').disabled = running;
    $('ex-cancel').hidden = !running;
    $('ex-close').hidden = running;
    $('ex-retry').hidden = true;
    $('export-progress').hidden = !running;
    if (!running) $('export-progress-text').textContent = '';
  }

  function setExportProgress(done, total, message) {
    $('export-progress').hidden = false;
    $('export-progress-text').textContent = message;
    const pct = total ? Math.round(done / total * 100) : 0;
    $('export-bar').style.width = pct + '%';
    $('export-pct').textContent = pct + '%';
  }

  function openExportDialog() {
    fillExportDialog();
    openModal($('export-modal'), '#ex-width');
  }

  function closeExportDialog() {
    if (exportRun.running) cancelExport();
    closeModal($('export-modal'));
  }

  function cancelExport() {
    exportRun.aborted = true;
    for (const c of exportRun.controllers) { try { c.abort(); } catch (e) { /* already gone */ } }
    setExportProgress(0, 0, '正在取消…');
  }

  function saveExportSettings(s) {
    try { localStorage.setItem(EXPORT_SETTINGS_KEY, JSON.stringify(s)); } catch (e) { /* ignore */ }
  }

  // Render every visible relation at export resolution, then composite and download.
  async function runExport() {
    const settings = readExportSettings();
    if (!settings) return;
    const rels = state.relations.filter((r) => r.visible);
    if (!rels.length) {
      const box = $('export-error');
      box.textContent = '没有可见关系可导出。';
      return;
    }
    saveExportSettings(settings);
    exportRun.running = true;
    exportRun.aborted = false;
    exportRun.controllers = [];
    const controllers = exportRun.controllers;
    const W = settings.width, H = settings.height;
    const scale = W / Math.max(1, cssW); // keep line/font proportions like the preview
    const off = document.createElement('canvas');
    off.width = W; off.height = H;
    const g = off.getContext('2d');
    const bgColor = exportBgColor(settings.background);
    if (bgColor) {
      g.fillStyle = bgColor;
      g.fillRect(0, 0, W, H);
    }
    if (settings.showGrid || settings.showMinorGrid || settings.showAxes) {
      drawGridAndAxes(g, W, H, { xmin: settings.xmin, xmax: settings.xmax, ymin: settings.ymin, ymax: settings.ymax },
        exportColorsFor(settings.background), {
          scale, showMajorGrid: settings.showGrid, showMinorGrid: settings.showMinorGrid, showAxes: settings.showAxes,
        });
    }
    updateExportButtons();
    setExportProgress(0, rels.length, '正在渲染 0/' + rels.length + '…');
    const errors = [];
    const warnings = [];
    const tiles = rels.map((rel) => ({ relation: rel.relation, state: '等待', tone: '', message: '' }));
    const refreshTiles = () => renderExportMessages(tiles);
    refreshTiles();
    let done = 0;

    async function renderOne(rel, index) {
      const ctrl = new AbortController();
      controllers.push(ctrl);
      const tile = tiles[index];
      tile.state = '渲染中';
      tile.tone = '';
      refreshTiles();
      try {
        const res = await request(API.render, {
          method: 'POST',
          signal: ctrl.signal,
          timeoutMs: settings.timeout + 5000,
          body: {
            relation: rel.relation,
            bounds: [settings.xmin, settings.xmax, settings.ymin, settings.ymax],
            width: W,
            height: H,
            ssaa: settings.ssaa,
            threads: settings.threads,
            timeout_ms: settings.timeout,
          },
        });
        const ct = res.headers.get('content-type') || '';
        if (ct.indexOf('image/png') < 0) {
          let msg = '后端未返回图像（Content-Type: ' + ct + '）';
          try {
            const data = await res.json();
            if (data && data.error && data.error.message) msg = data.error.message;
          } catch (e) { /* ignore */ }
          throw new ApiError(msg, res.status);
        }
        const img = await loadImage(await res.blob());
        if (res.headers.get('X-Graphest-Timed-Out') === '1') {
          warnings.push(rel.relation);
          tile.state = '部分结果';
          tile.tone = 'warn';
          tile.message = '渲染超时，已导出部分结果';
        } else {
          tile.state = '完成';
          tile.tone = 'ok';
        }
        // alpha mask (uncertain coverage included) tinted with the relation colour
        const tinted = tintToCanvas(img, W, H, rel.color);
        if (settings.correctAlpha) {
          const layer = document.createElement('canvas');
          layer.width = W;
          layer.height = H;
          const lg = layer.getContext('2d');
          drawRelationBitmap({ bitmap: tinted, thickness: rel.thickness }, lg, W, H, scale, { full: true });
          compositeLinear(g, layer, W, H);
        } else {
          drawRelationBitmap({ bitmap: tinted, thickness: rel.thickness }, g, W, H, scale, { full: true });
        }
      } catch (err) {
        if (err && err.cancelled && exportRun.aborted) { tile.state = '已取消'; return; }
        errors.push({ relation: rel.relation, message: err && err.message ? err.message : String(err) });
        tile.state = '失败';
        tile.tone = 'err';
        tile.message = err && err.message ? err.message : String(err);
      } finally {
        done++;
        refreshTiles();
        setExportProgress(done, rels.length, '正在渲染 ' + done + '/' + rels.length + '…');
      }
    }

    // limited concurrency so big exports never freeze the UI
    const queue = rels.map((rel, i) => () => renderOne(rel, i));
    const workers = [];
    for (let w = 0; w < Math.min(exportConcurrency(), rels.length); w++) {
      workers.push((async () => {
        while (queue.length && !exportRun.aborted) {
          await queue.shift()();
        }
      })());
    }
    await Promise.all(workers);

    exportRun.running = false;
    exportRun.controllers = [];
    if (exportRun.aborted) {
      const box = $('export-error');
      box.textContent = '导出已取消。';
      updateExportButtons();
      return;
    }
    if (errors.length) {
      const box = $('export-error');
      box.textContent = errors.length + ' 条渲染失败：' + errors[0].relation + ' — ' + errors[0].message;
      updateExportButtons();
      $('ex-retry').hidden = false;
      return;
    }
    off.toBlob((blob) => {
      if (!blob) {
        const box = $('export-error');
      box.textContent = '导出失败：无法编码 PNG。';
        updateExportButtons();
        return;
      }
      const name = settings.filename;
      download(name, blob);
      toast('已导出 ' + name + '（' + W + '×' + H + '）' + (warnings.length ? '，' + warnings.length + ' 条为超时部分结果' : ''));
      closeModal($('export-modal'));
    }, 'image/png');
  }
  // ---------------------------------------------------------------- init
  function init() {
    // Follow the OS preference until the user picks a theme; the choice is then
    // remembered per browser (upstream also defaults to the system theme).
    let theme = null;
    try { theme = localStorage.getItem(THEME_KEY); } catch (e) { /* ignore */ }
    const storedTheme = theme === 'light' || theme === 'dark';
    if (!storedTheme) {
      theme = (typeof window.matchMedia === 'function' && window.matchMedia('(prefers-color-scheme: dark)').matches)
        ? 'dark' : 'light';
    }
    setTheme(theme, storedTheme);
    refreshThemeVars();
    bindToolbar();
    bindRelationList();
    bindViewRange();
    bindCanvas();
    bindMenuBar();
    bindGlobalKeys();
    bindModalKeys();
    bindNameDialog();
    bindConfirmDialog();
    bindSettingsDialog();
    bindGoToDialog();
    bindColorsDialog();
    if (typeof ResizeObserver === 'function') {
      new ResizeObserver(() => resizeCanvas()).observe($('canvas-wrap'));
    } else {
      window.addEventListener('resize', resizeCanvas);
    }
    resizeCanvas();
    loadExamples();
    checkHealth();
    if (!restoreDoc()) { addRelation(DEFAULT_RELATION, PALETTE[0]); homeView(); }
    updateCounts();
    updateRenderPill();
    updateDocTitle();
    drawScene();
  }

  init();
})();
