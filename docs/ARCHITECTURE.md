# Architecture

```
Browser (web/)
  Canvas UI, relation list, pan/zoom, PNG export
        │  same-origin HTTP: JSON + image/png
        ▼
Python backend (backend/server.py + backend/core_bridge.py)
  static file serving, REST API, request validation, ctypes bridge
        │  C ABI (utf8 C strings, malloc-owned buffers)
        ▼
C++20 core (core/) ── FLINT / Arb interval arithmetic
  parser → typed AST → real interval evaluator → reliable rasterizer → RGBA PNG
```

## C++ core (`core/`)

| File | Responsibility |
|---|---|
| `include/graphest_core.h` | Stable C API: `gp_parse`, `gp_render_png`, `gp_free`, `gp_free_png`, `gp_version`, `gp_upstream_commit`. |
| `src/arb_util.hpp` | RAII `Arb`, interval construction (`make_interval`), bounds conversion, exact comparisons, clipping. `PREC = 80` bits. |
| `src/expr.hpp` | AST node types, relation metadata, `ValType`, `Def` (full/partial/none), `Tri` (false/uncertain/true), `RenderResult`. |
| `src/parser.cpp` | UTF-8 lexer, recursive-descent parser, implicit multiplication, Unicode operators, chain comparisons, function table, relation classification, polar/parametric normalization. |
| `src/eval.cpp` | Interval evaluation with domain tracking; three-valued comparisons and Kleene logic; elementary and special functions. |
| `src/render.hpp/.cpp` | `ImplicitRenderer`, `ParametricRenderer`, RGBA PNG encoder, SSAA downsampling, render timeout. |
| `src/api.cpp` | C API implementation, JSON serialization for parse/render statistics. |
| `src/main.cpp` | `graphest-core parse|render|version` CLI for debugging and smoke tests. |

### Relation kinds

- **Explicit x**: `y = f(x)` (the AST is kept as an equation; `explicit_f` enables a fast pole detector).
- **Explicit y**: `x = f(y)` (classified for API information; rendered by the implicit path).
- **Implicit**: any Boolean relation using `x`, `y`, `r`, `theta`; polar variables are expanded into an `Or` of two Cartesian branches (positive and negative `r`).
- **Parametric**: `x = f(t) && y = g(t)` or polar `r = f(t) && theta = g(t)`; `t` range is inferred from view bounds and periodicity, falling back to `[0, 2π]`.

### Reliable implicit rasterization

1. **Region quadtree (pass 1).** A box is evaluated with Arb intervals. `TRUE`/`FALSE` marks the whole rectangle; undecided boxes recurse until a pixel, which is queued.
2. **Per-pixel refinement (pass 2).** For each queued pixel:
   - evaluate the relation on the pixel box;
   - sample a 3×3 grid of points and, for equations, try an interval **intermediate value test** (`check_ivt`) when both sides are continuous on the box;
   - otherwise split into four children at ratio `0.47` (avoids repeatedly splitting exactly on common domain boundaries such as `x = 0`);
   - stop after `MAX_DEPTH = 9` or `MAX_NODES_PER_PIXEL = 96` nodes.
3. **Pixels** are `true` (alpha 255), `false` (alpha 0) or `uncertain` (alpha 105). A false/true result is only produced when interval arithmetic proves it; undecided pixels are exposed explicitly instead of guessed.

Explicit `y = f(x)` relations additionally evaluate `f` per pixel in pass 2. An exact domain-none marks the pixel false immediately; a two-sided unbounded partial value (interior pole) is marked uncertain immediately instead of spending the refinement budget.

### Domain handling

- `make_interval(lo, hi)` builds midpoint/radius directly rather than via `arb_set_interval_arf`; zero-anchored intervals keep lower bound exactly `0` (or upper bound exactly `0`) so `sqrt`/`log` do not see spurious negative endpoints from the 30-bit `mag` radius rounding.
- `sqrt`, `log`, `div`/`inv`, `tan`/`cot`/`sec`/`csc` handle one-sided domains. For example, `1/x` over `[-0.2, 0]` yields `(-∞, -5]` instead of the whole real line, and `log(x)` over `[0, 0.2]` yields `(-∞, log(0.2)]`.
- `continuous_on_box` handles division, log, sqrt, trig poles, atan2, powers, `If` (only when the condition is decided) and integer-order Bessel functions, allowing IVT where it is sound.
- `If` continuity lets piecewise explicit relations (e.g. `y = if(x < 0, x^2, sin(3x))`) use IVT on each side of the branch boundary.

### Parametric renderer

`t` is split into 128 chunks and recursively bisected. Each interval maps to a pixel rectangle; the rectangle is marked true when it resolves to a single pixel or when it covers at most 4 pixels and the predicate is true (the ≤4 allowance avoids infinite recursion when a curve runs along a pixel-grid boundary at `x = 0`/`y = 0`). Maximum recursion depth is 60. Unlike the implicit path, the state starts as `false` and only uncertain predicate pixels are marked uncertain.

### Output

RGBA8 PNG with transparent background, true alpha 255, uncertain alpha 105. Optional SSAA (`1..4`) averages alpha. `RenderResult` reports `eval_count`, `pixels`, `pixels_complete`, `pixels_true`, `pixels_uncertain`, `complete`, `timed_out`, `time_ms`, `t_min`, `t_max`.

## Python backend (`backend/`)

- `core_bridge.py` locates `build/core/graphest_core.dll` (or `libgraphest_core.so` / env `GRAPHEST_CORE_DLL`), registers its directory with `os.add_dll_directory` and `PATH`, loads it with `ctypes`, validates arguments, copies PNG bytes before freeing native memory, and parses statistics JSON.
- Native calls are limited by a `Semaphore(min(4, cpu_count))` so concurrent browser requests do not oversubscribe the machine. FLINT/Arb calls operate on separate objects and were stress-tested with 8 concurrent renders (matching sequential output).
- `server.py` is a `ThreadingHTTPServer`: serves `web/` (excluding `tests/` and dotfiles, with path-traversal checks), exposes `/api/health`, `/api/examples`, `/api/parse`, `/api/render`, returns JSON errors with messages/offsets, and adds `X-Graphest-*` diagnostic headers to PNG responses. Defaults to `127.0.0.1`.

## Web frontend (`web/`)

No bundler, no npm runtime dependencies, no CDN. `app.js` handles API calls, live parse validation, per-relation render staleness (`rel.renderSeq` + `AbortController`), alpha-mask tinting, grid/axes, pan/zoom, document JSON, localStorage, PNG export, and light/dark themes. `RENDER_TIMEOUT_MS` is 3000 ms; stale responses are discarded instead of overwriting a newer view.

Accessibility/visual verification performed: Playwright (Edge) at 1440×900 and 390×844, axe-core 0 violations, desktop/mobile/dark screenshots in `docs/screenshots/`.
