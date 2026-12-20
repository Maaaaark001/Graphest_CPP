# Architecture

```
Browser (web/)
  Canvas UI, relation list, view-range panel, pan/zoom, export dialog
        │  same-origin HTTP: JSON + image/png
        ▼
Python backend (backend/server.py + backend/core_bridge.py)
  static file serving, REST API, request validation, ctypes bridge, worker threads
        │  C ABI (utf8 C strings, malloc-owned buffers)
        ▼
C++20 core (core/) ── FLINT / Arb interval arithmetic
  parser → typed AST → real interval evaluator → reliable rasterizer → RGBA PNG
```

## C++ core (`core/`)

| File | Responsibility |
|---|---|
| `include/graphest_core.h` | Stable C API: `gp_parse`, `gp_render_png`, `gp_render_png_ex` (adds `threads`), `gp_free`, `gp_free_png`, `gp_version`, `gp_upstream_commit`. |
| `src/arb_util.hpp` | RAII `Arb`, interval construction (`make_interval`), safe `arb_clip`, bounds conversion, exact comparisons. `PREC = 80` bits. |
| `src/expr.hpp` | AST node types, relation metadata, `Args` (x/y/t/m/n slots), `ValType`, `Def` (full/partial/none), `Tri` (false/uncertain/true), `RenderOptions`/`RenderResult`. |
| `src/parser.cpp` | UTF-8 lexer, recursive-descent parser, implicit multiplication (with abs-bar context guard), Unicode operators, chain comparisons, function table, relation classification, guarded polar/parametric normalization. |
| `src/eval.cpp` | Interval evaluation with domain tracking; three-valued comparisons and Kleene logic; elementary and special functions; one-sided reciprocal/domain handling. |
| `src/render.hpp/.cpp` | `ImplicitRenderer`, `ParametricRenderer`, thread orchestration, RGBA PNG encoder, SSAA downsampling, render timeout. |
| `src/api.cpp` | C API implementation, JSON serialization for parse/render statistics. |
| `src/main.cpp` | `graphest-core parse|render|version` CLI for debugging and smoke tests (render accepts optional `threads` and `ssaa`). |

### Relation kinds

- **Explicit x**: `y = f(x)` (the AST is kept as an equation; `explicit_f` enables a fast pole detector).
- **Explicit y**: `x = f(y)` (classified for API information; rendered by the implicit path).
- **Implicit**: any Boolean relation using `x`, `y`, `r`, `theta`; polar variables are expanded into an `Or` of four guarded Cartesian branches (r=±hypot, principal/opposite atan2). The guards split at the negative x-axis with an overlap `0.05*|y|` so atan2 never straddles its branch cut and vertical rays remain certifiable. `If` nodes encode the guards.
- **Parametric**: `x = f(t) && y = g(t)` or polar `r = f(t) && theta = g(t)`; `t` range is inferred from view bounds and periodicity, falling back to `[-10, 10]` (renderer also guards with `[0, 2π]` if invalid). Free integer parameters `m/n` are rejected by the parser; implicit free parameters `t/m/n` (∃-quantified) are not implemented yet.

### Reliable implicit rasterization

1. **Region quadtree (pass 1).** A box is evaluated with Arb intervals. `TRUE`/`FALSE` marks the whole rectangle; undecided boxes recurse until a pixel, which is queued.
2. **Per-pixel refinement (pass 2).** For each queued pixel:
   - evaluate the relation on the pixel box;
   - sample a 3×3 grid of points and, for equations, try an interval **intermediate value test** (`check_ivt`) when both sides are continuous on the box;
   - otherwise split into four children at ratio `0.47` (avoids repeatedly splitting exactly on common domain boundaries such as `x = 0`);
   - stop after `MAX_DEPTH = 9` or `MAX_NODES_PER_PIXEL = 96` nodes.
3. **Pixels** are `true` (alpha 255), `false` (alpha 0) or `uncertain` (alpha 105). A false/true result is only produced when interval arithmetic proves it; undecided pixels are exposed explicitly instead of guessed.

Implicit `world_box` nudges the sampling grid by a tiny fraction of a pixel (`xoff = dx*1e-4`, `yoff = dy*2.7e-4`) so curves coinciding with simple coordinates (`y=0`, `x=0`, slope ±1, theta rays) fall inside pixel cells instead of permanently on cell boundaries.

Explicit `y = f(x)` relations additionally evaluate `f` per pixel in pass 2. An exact domain-none marks the pixel false immediately; a two-sided unbounded partial value (interior pole) is marked uncertain immediately instead of spending the refinement budget.

### Domain handling

- `make_interval(lo, hi)` builds midpoint/radius directly rather than via `arb_set_interval_arf`; zero-anchored intervals keep lower bound exactly `0` (or upper bound exactly `0`) so `sqrt`/`log` do not see spurious negative endpoints from the 30-bit `mag` radius rounding.
- `arb_clip` uses the same safe midpoint/radius construction instead of `arb_set_interval_arf`, avoiding tiny negative lower bounds on `[0, h]` and clipping artifacts at ±1.
- `sqrt`, `log`, `div`/`inv`, `tan`/`cot`/`sec`/`csc` handle one-sided domains. `inv` calls `arb_inv` when zero is excluded (bounds are tight; fixes sec/csc interval blow-up); `1/x` over `[-0.2, 0]` yields `(-∞, -5]` instead of the whole real line, and `log(x)` over `[0, 0.2]` yields `(-∞, log(0.2)]`.
- `sqrt`, `asin`, `acos`, `acosh`, `atanh` evaluate directly with unions of endpoint values instead of marking the whole domain partial, keeping interiors/curves precise.
- `continuous_on_box` handles division, log/logbase, sqrt, trig poles, atan2, powers, `If` (only when the condition is decided), inverse/hyperbolic functions, ranked min/max and Bessel functions, allowing IVT where it is sound. `check_ivt` also handles `If` and Or guards.
- `If` continuity lets piecewise explicit relations (e.g. `y = if(x < 0, x^2, sin(3x))`) use IVT on each side of the branch boundary.
- Wildly large intermediate values are represented with a finite `BIG = 1e9` instead of `1e300` (the latter destroyed midpoint/radius precision in `log` columns).

### Parametric renderer

`t` is split into 128 chunks and recursively bisected. Each interval maps to a pixel rectangle; the rectangle is marked true when it resolves to a single pixel or when it covers at most 4 pixels and the predicate is true (the ≤4 allowance avoids infinite recursion when a curve runs along a pixel-grid boundary at `x = 0`/`y = 0`). Maximum recursion depth is 60. Unlike the implicit path, the state starts as `false` and only uncertain predicate pixels are marked uncertain.

### Multi-threading

`gp_render_png_ex` accepts `threads` in `1..32`. `render_relation` clamps the value and dispatches:

- implicit relations split into horizontal strips when `height >= threads*4` and `pixels >= 4096`; each strip gets its own `ImplicitRenderer` with adjusted `ymin`/`ymax`/`height`, then RGBA and statistics are merged. Small images stay single-threaded to avoid overhead.
- parametric relations distribute the 128 `t` chunks across threads, each with an independent `ParametricRenderer`; alpha is merged with max priority `255 > 105 > 0`.
- explicit relations run through the implicit path and therefore also benefit from strip splitting, though single-threaded rendering is already fast.

### Output

RGBA8 PNG with transparent background, true alpha 255, uncertain alpha 105. Optional SSAA (`1..4`) renders at the scaled resolution and averages alpha (producing intermediate coverage values). `RenderResult` reports `eval_count`, `pixels`, `pixels_complete`, `pixels_true`, `pixels_uncertain`, `complete`, `timed_out`, `time_ms`, `threads_used`, `t_min`, `t_max`. When SSAA > 1 the diagnostic pixel counts refer to the high-resolution render stage.

## Python backend (`backend/`)

- `core_bridge.py` locates `build/core/graphest_core.dll` (or `libgraphest_core.so` / env `GRAPHEST_CORE_DLL`), registers its directory with `os.add_dll_directory` and `PATH`, loads it with `ctypes`, validates arguments (including `threads`), copies PNG bytes before freeing native memory, and parses statistics JSON. Native calls are limited by a `Semaphore(min(4, cpu_count))`; FLINT/Arb calls operate on separate objects and were stress-tested with 8 concurrent renders (matching sequential output).
- `server.py` is a `ThreadingHTTPServer`: serves `web/` (excluding `tests/` and dotfiles, with path-traversal checks), exposes `/api/health`, `/api/examples`, `/api/parse`, `/api/render`, returns JSON errors with messages/offsets, reads optional `threads` (default 1) and adds `X-Graphest-*` diagnostic headers (including `X-Graphest-Threads`) to PNG responses. Handler socket timeout is 65 s. `handle_error` suppresses `ConnectionError`/`TimeoutError`/`socket.timeout` (notably Windows WinError 10053 when the browser aborts a debounced request) unless verbose logging is enabled. `health` includes `python`, `cpu_count`, `max_threads`. Defaults to `127.0.0.1`.
- `run.py` re-execs with the system Python 3.13 when the current interpreter is not 3.13 and system Python313 is available (PATH's `python` on this machine is Espressif 3.11), while preserving arguments.

## Web frontend (`web/`)

No bundler, no npm runtime dependencies, no CDN. `app.js` handles API calls, live parse validation, per-relation render staleness (`rel.renderSeq` + `AbortController`, so deleting a relation or changing another one cannot be overwritten by an older response), alpha-mask tinting, grid/axes, pan/zoom, editable view-range panel synchronized with pan/zoom, document JSON, localStorage, light/dark themes, and an export dialog with width/height, bounds, SSAA, threads, background, grid/axes options, progress, cancel, retry, and concurrency limit 2. Export composites per-relation alpha masks on an off-screen canvas with the chosen background/grid/axes and downloads a PNG. `RENDER_TIMEOUT_MS` is 3000 ms; preview requests use 1 thread while the export dialog allows `1..min(8, hardwareConcurrency)`.

Accessibility/visual verification performed: Playwright (Edge) smoke test at desktop size, axe-core 0 violations in earlier audit at 1440×900 and 390×844, desktop/mobile/dark screenshots in `docs/screenshots/`.
