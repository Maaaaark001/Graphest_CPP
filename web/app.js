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
  const RENDER_TIMEOUT_MS = 3000;
  const ZOOM_FACTOR = 1.15;
  const DPR_CAP = 2;
  const STORAGE_KEY = 'graphest.web.doc.v1';
  const THEME_KEY = 'graphest.web.theme';
  const MONO = 'ui-monospace, Cascadia Mono, Consolas, monospace';

  // ---------------------------------------------------------------- dom state
  const $ = (id) => document.getElementById(id);
  const canvas = $('graph');
  const ctx = canvas.getContext('2d');

  const state = {
    relations: [],
    view: { ...DEFAULT_VIEW },
    showGrid: true,
    showAxes: true,
    theme: 'light',
    seq: 0,
    parse: { text: '', ok: false, type: null, error: null },
  };

  let cssW = 0, cssH = 0, dpr = 1;
  let uid = 0;
  let renderTimer = null;
  let parseTimer = null;
  let parseController = null;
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

  function niceStep(raw) {
    if (!(raw > 0) || !isFinite(raw)) return 1;
    const mag = Math.pow(10, Math.floor(Math.log10(raw)));
    const norm = raw / mag;
    const n = norm < 1.5 ? 1 : norm < 3.5 ? 2 : norm < 7.5 ? 5 : 10;
    return n * mag;
  }

  function sameView(a, b) {
    return !!a && !!b && a.xmin === b.xmin && a.xmax === b.xmax && a.ymin === b.ymin && a.ymax === b.ymax;
  }

  function validColor(s) {
    return typeof s === 'string' && /^#[0-9a-fA-F]{6}$/.test(s);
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

  function setTheme(theme) {
    state.theme = theme === 'dark' ? 'dark' : 'light';
    document.documentElement.setAttribute('data-theme', state.theme);
    try { localStorage.setItem(THEME_KEY, state.theme); } catch (e) { /* private mode */ }
    refreshThemeVars();
    drawScene();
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
    for (const rel of state.relations) rel.bitmap = null;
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
    ctx.fillStyle = themeVars['--canvas-bg'] || '#ffffff';
    ctx.fillRect(0, 0, cssW, cssH);
    if (state.showGrid || state.showAxes) drawGridAndAxes();
    for (const rel of state.relations) {
      if (!rel.visible || rel.status !== 'ok' || !rel.bitmap) continue;
      if (!sameView(rel.tintBounds, state.view)) continue; // view moved: discard stale result
      drawRelationBitmap(rel);
    }
    updateViewReadout();
  }

  function drawGridAndAxes() {
    const w = cssW, h = cssH;
    const v = state.view;
    const pxPerUnitX = w / (v.xmax - v.xmin);
    const pxPerUnitY = h / (v.ymax - v.ymin);
    const step = niceStep(80 / Math.min(pxPerUnitX, pxPerUnitY));
    const minor = (step / 5) * Math.min(pxPerUnitX, pxPerUnitY) >= 13 ? step / 5 : null;
    ctx.lineWidth = 1;
    ctx.font = '11px ' + MONO;
    // minor grid
    if (minor) {
      ctx.strokeStyle = themeVars['--grid-minor'];
      ctx.beginPath();
      for (let x = Math.ceil(v.xmin / minor) * minor; x <= v.xmax + 1e-9; x += minor) {
        const sx = Math.round(screenX(x)) + 0.5;
        ctx.moveTo(sx, 0); ctx.lineTo(sx, h);
      }
      for (let y = Math.ceil(v.ymin / minor) * minor; y <= v.ymax + 1e-9; y += minor) {
        const sy = Math.round(screenY(y)) + 0.5;
        ctx.moveTo(0, sy); ctx.lineTo(w, sy);
      }
      ctx.stroke();
    }
    // major grid + tick values
    ctx.strokeStyle = themeVars['--grid-major'];
    ctx.beginPath();
    const xs = [], ys = [];
    for (let x = Math.ceil(v.xmin / step) * step; x <= v.xmax + 1e-9; x += step) {
      const sx = Math.round(screenX(x)) + 0.5;
      xs.push(x);
      ctx.moveTo(sx, 0); ctx.lineTo(sx, h);
    }
    for (let y = Math.ceil(v.ymin / step) * step; y <= v.ymax + 1e-9; y += step) {
      const sy = Math.round(screenY(y)) + 0.5;
      ys.push(y);
      ctx.moveTo(0, sy); ctx.lineTo(w, sy);
    }
    ctx.stroke();
    drawAxes(v, step, xs, ys);
  }

  function drawAxes(v, step, xs, ys) {
    const w = cssW, h = cssH;
    const y0 = screenY(0);
    const x0 = screenX(0);
    const xIn = y0 >= 0 && y0 <= h;   // x axis (world y = 0) visible?
    const yIn = x0 >= 0 && x0 <= w;   // y axis (world x = 0) visible?
    const axY = xIn ? Math.round(y0) + 0.5 : (y0 < 0 ? 0.5 : h - 0.5);
    const axX = yIn ? Math.round(x0) + 0.5 : (x0 < 0 ? 0.5 : w - 0.5);
    const dashed = !xIn || !yIn;
    ctx.strokeStyle = themeVars['--axis'];
    ctx.fillStyle = themeVars['--axis'];
    if (state.showAxes) {
      ctx.lineWidth = 1.2;
      if (dashed) ctx.setLineDash([4, 4]);
      ctx.beginPath();
      ctx.moveTo(0, axY); ctx.lineTo(w, axY);
      ctx.moveTo(axX, 0); ctx.lineTo(axX, h);
      ctx.stroke();
      ctx.setLineDash([]);
      // arrow heads
      ctx.beginPath();
      ctx.moveTo(w - 1, axY); ctx.lineTo(w - 9, axY - 3.5); ctx.lineTo(w - 9, axY + 3.5); ctx.closePath(); ctx.fill();
      ctx.beginPath();
      ctx.moveTo(axX, 1); ctx.lineTo(axX - 3.5, 9); ctx.lineTo(axX + 3.5, 9); ctx.closePath(); ctx.fill();
      ctx.font = 'italic 12px ' + MONO;
      ctx.textAlign = 'right'; ctx.textBaseline = 'middle';
      ctx.fillText('x', w - 12, axY - 9);
      ctx.textAlign = 'center'; ctx.textBaseline = 'top';
      ctx.fillText('y', axX + 9, 4);
    }
    // tick labels along both axes
    ctx.font = '10.5px ' + MONO;
    ctx.fillStyle = themeVars['--muted'];
    ctx.textAlign = 'center';
    const labelAbove = axY > h - 26; // axis pinned to bottom edge: labels above the line
    for (const x of xs) {
      const sx = screenX(x);
      const ly = clamp(xIn ? axY + 6 : (y0 < 0 ? 4 : h - 16), 4, h - 16);
      ctx.textBaseline = labelAbove ? 'bottom' : 'top';
      ctx.fillText(fmt(x), sx, xIn ? (labelAbove ? ly - 0 : ly) : ly);
    }
    ctx.textAlign = 'right';
    const labelLeft = axX < 26;
    for (const y of ys) {
      const sy = screenY(y);
      const lx = clamp(yIn ? axX - 6 : (x0 < 0 ? w - 4 : 4), 16, w - 4);
      ctx.textBaseline = 'middle';
      ctx.fillText(fmt(y), yIn ? (labelLeft ? lx + 0 : lx) : lx, sy);
    }
    ctx.textAlign = 'left'; ctx.textBaseline = 'alphabetic';
  }

  // thickness is a frontend concern: the backend PNG carries coverage only,
  // so thicker curves are painted as a few sub-pixel-offset copies of the mask.
  function thicknessOffsets(t) {
    const pts = [[0, 0]];
    if (t <= 1) return pts;
    const spacing = 0.8;
    for (let ty = 0; ty < t; ty++) {
      for (let tx = 0; tx < t; tx++) {
        pts.push([(tx - (t - 1) / 2) * spacing, (ty - (t - 1) / 2) * spacing]);
      }
    }
    return pts;
  }

  function drawRelationBitmap(rel) {
    const pts = thicknessOffsets(rel.thickness);
    for (const [dx, dy] of pts) {
      ctx.drawImage(rel.bitmap, dx, dy, cssW, cssH);
    }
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
    // Staleness is tracked per relation; a global counter would drop all but
    // the last concurrently-rendered relation when several rows are visible.
    const seq = (rel.renderSeq = (rel.renderSeq || 0) + 1);
    const viewAtRequest = { ...state.view };
    rel.status = 'rendering';
    rel.error = null;
    updateRow(rel);
    updateRenderPill();
    try {
      const res = await request(API.render, {
        method: 'POST',
        signal: ctrl.signal,
        timeoutMs: RENDER_TIMEOUT_MS,
        body: {
          relation: rel.relation,
          bounds: [viewAtRequest.xmin, viewAtRequest.xmax, viewAtRequest.ymin, viewAtRequest.ymax],
          width: cssW,
          height: cssH,
          ssaa: 1,
          timeout_ms: RENDER_TIMEOUT_MS,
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
      const blob = await res.blob();
      const img = await loadImage(blob);
      if (rel.controller !== ctrl || seq !== rel.renderSeq) return; // superseded
      if (!sameView(viewAtRequest, state.view)) return;        // view moved: drop, do not misdraw
      tintRelation(rel, img);
      rel.status = 'ok';
      rel.error = null;
    } catch (err) {
      if (err && err.cancelled) return;            // aborted because a newer render won
      if (rel.controller === ctrl) rel.controller = null;
      rel.status = 'error';
      rel.error = err && err.message ? err.message : String(err);
    }
    updateRow(rel);
    updateRenderPill();
    drawScene();
  }

  // The PNG is a coverage mask (transparent background, curve drawn in any RGB).
  // Keep only its alpha, then fill the relation colour through that mask.
  function tintRelation(rel, img) {
    const off = document.createElement('canvas');
    off.width = Math.max(1, Math.round(cssW));
    off.height = Math.max(1, Math.round(cssH));
    const octx = off.getContext('2d');
    octx.drawImage(img, 0, 0, off.width, off.height);
    octx.globalCompositeOperation = 'source-in';
    octx.fillStyle = rel.color;
    octx.fillRect(0, 0, off.width, off.height);
    rel.source = img;
    rel.bitmap = off;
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

  async function runParse(text) {
    const relation = (text || '').trim();
    if (!relation) {
      state.parse = { text: '', ok: false, type: null, error: null };
      setParseStatus({ ok: null });
      return;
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
      if (parseController !== ctrl) return; // superseded by newer input
      if (data && data.ok) {
        state.parse = { text: relation, ok: true, type: data.type, error: null };
        setParseStatus({ ok: true, type: data.type });
      } else {
        state.parse = { text: relation, ok: false, type: null, error: (data && data.error) || {} };
        setParseStatus({ ok: false, error: (data && data.error) || {} });
      }
    } catch (err) {
      if (parseController !== ctrl) return;
      if (err && err.cancelled) return; // superseded
      state.parse = { text: relation, ok: false, type: null, error: { message: err.message } };
      setParseStatus({ ok: false, error: { message: err.message } });
    }
  }

  function scheduleParse() {
    if (parseTimer) clearTimeout(parseTimer);
    parseTimer = setTimeout(() => {
      parseTimer = null;
      runParse($('relation-input').value);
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
  }

  function buildRow(rel) {
    const li = document.createElement('li');
    li.className = 'rel';
    li.dataset.id = String(rel.id);

    const top = document.createElement('div');
    top.className = 'rel-top';

    const swatch = document.createElement('label');
    swatch.className = 'swatch';
    swatch.title = '曲线颜色';
    const colorInput = document.createElement('input');
    colorInput.type = 'color';
    colorInput.value = rel.color;
    colorInput.title = '曲线颜色';
    swatch.appendChild(colorInput);
    top.appendChild(swatch);

    const text = document.createElement('code');
    text.className = 'rel-text';
    text.textContent = rel.relation; // textContent: no HTML injection
    text.title = rel.relation;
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

    const thickness = document.createElement('select');
    thickness.className = 'thickness';
    thickness.title = '线宽（像素）';
    for (let t = 1; t <= 4; t++) {
      const o = document.createElement('option');
      o.value = String(t);
      o.textContent = String(t);
      thickness.appendChild(o);
    }
    thickness.value = String(rel.thickness);
    top.appendChild(thickness);

    const del = document.createElement('button');
    del.type = 'button';
    del.className = 'icon-btn';
    del.title = '删除';
    del.setAttribute('aria-label', '删除关系 ' + rel.relation);
    del.innerHTML = '<svg viewBox=\'0 0 16 16\' aria-hidden=\'true\'><path d=\'M4 4l8 8M12 4l-8 8\' fill=\'none\' stroke=\'currentColor\' stroke-width=\'1.6\' stroke-linecap=\'round\'/></svg>';
    top.appendChild(del);

    const bottom = document.createElement('div');
    bottom.className = 'rel-bottom';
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
    bottom.appendChild(retry);

    li.appendChild(top);
    li.appendChild(bottom);
    rel.el = li;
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
      error: null,
      bitmap: null,
      source: null,
      tintBounds: null,
      controller: null,
      el: null, dotEl: null, statusEl: null, retryEl: null,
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
    dot.className = 'dot' + (rel.status === 'ok' ? ' dot--ok' : rel.status === 'error' ? ' dot--error' : rel.status === 'rendering' ? ' dot--rendering' : '');
    const t = rel.statusEl;
    t.className = 'rel-status-text' + (rel.status === 'error' ? ' err' : '');
    if (rel.status === 'rendering') t.textContent = '正在渲染…';
    else if (rel.status === 'ok') t.textContent = '已完成';
    else if (rel.status === 'error') t.textContent = rel.error || '渲染失败';
    else t.textContent = rel.visible ? '待渲染' : '已隐藏';
    rel.retryEl.hidden = rel.status !== 'error';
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
      rel.bitmap = null;
    }
    updateRow(rel);
    drawScene();
    updateRenderPill();
    scheduleSave();
  }

  function setThickness(rel, t) {
    rel.thickness = clamp(Math.round(t) || 1, 1, 4);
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

  function bindRelationList() {
    const list = $('relation-list');
    list.addEventListener('click', (e) => {
      const li = e.target.closest('li.rel');
      if (!li) return;
      const rel = relById(li.dataset.id);
      if (!rel) return;
      if (e.target.closest('.del')) { deleteRelation(rel); return; }
      if (e.target.closest('.retry-btn')) { renderRelation(rel); }
    });
    list.addEventListener('change', (e) => {
      const li = e.target.closest('li.rel');
      if (!li) return;
      const rel = relById(li.dataset.id);
      if (!rel) return;
      if (e.target.matches('.swatch input')) {
        rel.color = e.target.value;
        if (rel.source && rel.status === 'ok' && sameView(rel.tintBounds, state.view)) {
          tintRelation(rel, rel.source); // re-tint locally, no network round-trip
          drawScene();
        }
        scheduleSave();
        return;
      }
      if (e.target.matches('.vis input')) { setVisibility(rel, e.target.checked); return; }
      if (e.target.matches('.thickness')) { setThickness(rel, parseInt(e.target.value, 10)); }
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
  function resetView() {
    state.view = { ...DEFAULT_VIEW };
    drawScene();
    scheduleRender();
    scheduleSave();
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

  function zoomAt(px, py, factor) {
    const v = state.view;
    const w = v.xmax - v.xmin;
    const h = v.ymax - v.ymin;
    if (!(w > 0) || !(h > 0)) return;
    const nw = w / factor;
    const nh = h / factor;
    const wx = worldX(px);
    const wy = worldY(py);
    v.xmin = wx - px / cssW * nw;
    v.xmax = v.xmin + nw;
    v.ymax = wy + py / cssH * nh;
    v.ymin = v.ymax - nh;
    drawScene();
    scheduleRender();
    scheduleSave();
  }

  function bindCanvas() {
    let drag = null;
    canvas.addEventListener('pointerdown', (e) => {
      if (e.pointerType === 'mouse' && e.button !== 0) return;
      canvas.setPointerCapture(e.pointerId);
      drag = { id: e.pointerId, x: e.clientX, y: e.clientY };
      canvas.classList.add('dragging');
      canvas.focus({ preventScroll: true });
    });
    canvas.addEventListener('pointermove', (e) => {
      updateCursorReadout(e);
      if (!drag || e.pointerId !== drag.id) return;
      const dx = e.clientX - drag.x;
      const dy = e.clientY - drag.y;
      drag.x = e.clientX; drag.y = e.clientY;
      panByPixels(dx, dy); // drag right => view moves left, content follows the cursor
    });
    const endDrag = (e) => {
      if (drag && e.pointerId === drag.id) drag = null;
      canvas.classList.remove('dragging');
    };
    canvas.addEventListener('pointerup', endDrag);
    canvas.addEventListener('pointercancel', endDrag);
    canvas.addEventListener('pointerleave', () => { $('cursor-readout').textContent = ''; });
    canvas.addEventListener('dblclick', () => resetView());
    canvas.addEventListener('wheel', (e) => {
      e.preventDefault();
      const rect = canvas.getBoundingClientRect();
      const px = e.clientX - rect.left;
      const py = e.clientY - rect.top;
      const factor = Math.pow(ZOOM_FACTOR, -Math.sign(e.deltaY));
      zoomAt(px, py, factor);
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
        case '+': case '=': zoomAt(cssW / 2, cssH / 2, ZOOM_FACTOR); break;
        case '-': case '_': zoomAt(cssW / 2, cssH / 2, 1 / ZOOM_FACTOR); break;
        case '0': resetView(); break;
        case 'g': case 'G': toggleGrid(); break;
        case 'a': case 'A': toggleAxes(); break;
        default: handled = false;
      }
      if (handled) e.preventDefault();
    });
  }

  // ---------------------------------------------------------------- readouts
  function updateViewReadout() {
    const v = state.view;
    $('view-readout').textContent = 'x ∈ [' + fmt(v.xmin) + ', ' + fmt(v.xmax) + ']  y ∈ [' + fmt(v.ymin) + ', ' + fmt(v.ymax) + ']';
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
    return {
      version: 1,
      theme: state.theme,
      showGrid: state.showGrid,
      showAxes: state.showAxes,
      view: { ...state.view },
      relations: state.relations.map((r) => ({
        relation: r.relation,
        color: r.color,
        visible: r.visible,
        thickness: r.thickness,
      })),
    };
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
      download('graphest-doc.json', new Blob([JSON.stringify(docSnapshot(), null, 2)], { type: 'application/json' }));
      toast('文档已保存为 graphest-doc.json');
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
      toast('文档已打开');
    }).catch((err) => { toast('打开失败：' + (err && err.message ? err.message : String(err))); });
  }

  function applyDoc(data) {
    if (data.theme === 'light' || data.theme === 'dark') setTheme(data.theme);
    if (Array.isArray(data.view) && data.view.length === 4 && data.view.every((n) => typeof n === 'number' && isFinite(n))) {
      state.view = { xmin: data.view[0], xmax: data.view[1], ymin: data.view[2], ymax: data.view[3] };
    }
    if (typeof data.showGrid === 'boolean') toggleGrid(data.showGrid);
    if (typeof data.showAxes === 'boolean') toggleAxes(data.showAxes);
    $('relation-list').textContent = '';
    state.relations = [];
    const rels = Array.isArray(data.relations) ? data.relations : [];
    for (const r of rels) {
      if (!r || typeof r.relation !== 'string' || !r.relation.trim()) continue;
      addRelation(r.relation.trim(), validColor(r.color) ? r.color : nextColor());
      const rel = state.relations[state.relations.length - 1];
      if (typeof r.visible === 'boolean') setVisibility(rel, r.visible);
      if (typeof r.thickness === 'number') setThickness(rel, Math.max(1, Math.min(4, r.thickness)));
    }
    drawScene();
    scheduleRender();
    updateCounts();
  }

  function exportPng() {
    if (!canvas.width || !canvas.height) { toast('画布还没有内容'); return; }
    const off = document.createElement('canvas');
    off.width = canvas.width;
    off.height = canvas.height;
    off.getContext('2d').drawImage(canvas, 0, 0);
    off.toBlob((blob) => {
      if (!blob) { toast('导出失败'); return; }
      const d = new Date();
      const pad = (n) => String(n).padStart(2, '0');
      const name = 'graphest-' + d.getFullYear() + pad(d.getMonth() + 1) + pad(d.getDate()) + '-' + pad(d.getHours()) + pad(d.getMinutes()) + '.png';
      download(name, blob);
      toast('已导出 ' + name);
    }, 'image/png');
  }

  // ---------------------------------------------------------------- persistence
  function scheduleSave() {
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
  function toggleGrid(force) {
    state.showGrid = typeof force === 'boolean' ? force : !state.showGrid;
    $('btn-grid').setAttribute('aria-pressed', String(state.showGrid));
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
    });
    $('btn-reset').addEventListener('click', resetView);
    $('btn-zoom-in').addEventListener('click', () => zoomAt(cssW / 2, cssH / 2, ZOOM_FACTOR));
    $('btn-zoom-out').addEventListener('click', () => zoomAt(cssW / 2, cssH / 2, 1 / ZOOM_FACTOR));
    $('btn-grid').addEventListener('click', () => toggleGrid());
    $('btn-axes').addEventListener('click', () => toggleAxes());
    $('btn-theme').addEventListener('click', () => setTheme(state.theme === 'dark' ? 'light' : 'dark'));
    $('btn-save').addEventListener('click', saveDoc);
    $('btn-open').addEventListener('click', () => $('doc-file').click());
    $('doc-file').addEventListener('change', (e) => {
      const file = e.target.files && e.target.files[0];
      if (file) openDocFile(file);
      e.target.value = '';
    });
    $('btn-export').addEventListener('click', exportPng);
    $('btn-rail').addEventListener('click', () => {
      const rail = $('rail');
      const open = rail.classList.toggle('open');
      $('btn-rail').setAttribute('aria-expanded', String(open));
    });
    $('relation-input').addEventListener('keydown', (e) => {
      if (e.key === 'Enter') { e.preventDefault(); submitRelation(); }
    });
    $('relation-input').addEventListener('input', scheduleParse);
  }

  // ---------------------------------------------------------------- init
  function init() {
    let theme = 'light';
    try { theme = localStorage.getItem(THEME_KEY) || 'light'; } catch (e) { /* ignore */ }
    setTheme(theme);
    refreshThemeVars();
    bindToolbar();
    bindRelationList();
    bindCanvas();
    if (typeof ResizeObserver === 'function') {
      new ResizeObserver(() => resizeCanvas()).observe($('canvas-wrap'));
    } else {
      window.addEventListener('resize', resizeCanvas);
    }
    resizeCanvas();
    loadExamples();
    checkHealth();
    if (!restoreDoc()) addRelation(DEFAULT_RELATION, PALETTE[0]);
    updateCounts();
    updateRenderPill();
    drawScene();
  }

  init();
})();
