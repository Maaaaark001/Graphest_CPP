# Architecture

```
Browser (web/)
  Canvas UI, relation list, inline editor, view-range panel, pan/zoom, export dialog
        │  same-origin HTTP: JSON + image/png
        ▼
Python backend (backend/server.py + backend/core_bridge.py)
  static file serving, REST API, request validation, ctypes bridge, worker threads
        │  C ABI (utf8 C strings, malloc-owned buffers)
        ▼
C++20 core (core/) ── FLINT / Arb interval arithmetic (real) + Acb (complex)
  parser → normalized typed AST → interval evaluator → reliable rasterizer → RGBA PNG
```

## C++ core (`core/`)

| File | Responsibility |
|---|---|
| `include/graphest_core.h` | Stable C API: `gp_parse`, `gp_render_png`, `gp_render_png_ex` (adds `threads`), `gp_free`, `gp_free_png`, `gp_version`, `gp_upstream_commit`. |
| `src/arb_util.hpp` | RAII `Arb`, interval construction (`make_interval`), safe `arb_clip`, bounds conversion, exact comparisons. `PREC = 80` bits. |
| `src/expr.hpp` | AST node types, relation metadata, `Args` (x/y/t/m/n slots), `ValType` (Real/Complex/Bool/List/Error), `CVal`, `Def`, `Tri`, `RenderOptions`/`RenderResult`. |
| `src/parser.cpp` | UTF-8 lexer, recursive-descent parser, implicit multiplication (with abs-bar context guard), Unicode operators, chain comparisons, complete upstream function table + aliases/overloads, complex normalization, relation classification, guarded polar/parametric normalization, free-parameter analysis/elimination, AST interning (hash-cons). |
| `src/eval.cpp` | Real interval evaluation with domain tracking; Acb complex evaluation; three-valued comparisons and Kleene logic; elementary/special functions (Gamma/Beta/elliptic/Bessel/Airy/LambertW/Fresnel/exponential integrals/…); one-sided reciprocal/domain handling; per-top-level-call thread_local evaluation cache. |
| `src/render.hpp/.cpp` | `ImplicitRenderer` (with fixed-parameter support), `ParametricRenderer`, free-parameter implicit orchestration, thread orchestration, RGBA PNG encoder, SSAA downsampling, render timeout. |
| `src/api.cpp` | C API implementation, JSON serialization for parse/render statistics. |
| `src/main.cpp` | `graphest-core parse|render|version` CLI for debugging and smoke tests (render accepts optional `threads` and `ssaa`). |

### Relation kinds and normalization

- **Complex expressions**: the parser propagates `Complex` types through arithmetic/functions, turns complex `=`/`≠` into two real comparisons, and normalizes `Re/Im/Conj` of sums/products/negations/constants plus `exp(i r) → cos(r) + i sin(r)` for real `r`. This makes `x + i y = exp(i t)` become `x = cos(t) ∧ y = sin(t)` (parametric), and `y = Re(exp(i x))` become `y = cos(x)`.
- **Explicit**: `y = f(x)` (`explicit_x`; keeps `explicit_f` for per-pixel domain/pole filtering), `x = f(y)` (`explicit_y`, rendered by the implicit path).
- **Implicit**: any Boolean relation using `x`, `y`, `r`, `theta`, or free parameters. Polar variables expand into an `Or` of four guarded Cartesian branches (`r=±hypot`, principal/opposite `atan2`). Guards split at the negative x-axis with an overlap `0.05*|y|` so `atan2` never straddles its branch cut and vertical rays remain certifiable; `If` nodes encode the guards.
- **Parametric**: `x = f(t) ∧ y = g(t)` or polar `r = f(t) ∧ theta = g(t)`; `t` range is inferred from view bounds and periodicity, falling back to `[-10, 10]` (renderer guards with `[0, 2π]` if invalid). Explicit definitions `t = E(x,y)` are eliminated by substitution even in implicit relations (e.g. `y = t` becomes true everywhere).
- **Free parameters** (upstream semantics `∃t∈ℝ, ∃m,n∈ℤ`):
  - `x + i y = exp(i t)` is normalized and handled by the parametric renderer.
  - Other implicit relations with free `t`: periodicity is detected via a structural `period_of` (supports `Re/Im/Conj`, comparisons, `If`, affine trig arguments); otherwise bounds are extracted from predicate constraints or affine coordinate equations, else the view-scaled range. The renderer samples 64 `t` values (8 if integer parameters are also present), renders each fixed-`t` implicit relation, and unions alpha masks (`255 > 105 > 0`).
  - Free integer `m/n`: bounds come from predicate comparisons (`|n| ≤ K`, `m > c`, …) and coordinate coupling such as `x - c·m`, clamped to ±64. Each integer assignment (and optional `t` sample) is rendered with `ImplicitRenderer` using fixed `Args` parameters and masks are unioned. Total combinations/samples are capped and the overall render timeout is shared.
  - Parametric equations with free `m/n` are still rejected by the parser.

### Reliable implicit rasterization

1. **Region quadtree (pass 1).** A box is evaluated with Arb intervals. `TRUE`/`FALSE` marks the whole rectangle; undecided boxes recurse until a pixel, which is queued.
2. **Per-pixel refinement (pass 2).** For each queued pixel:
   - evaluate the relation on the pixel box;
   - sample the center point and, for equations, try an interval **intermediate value test** (`check_ivt`) with 4 corners + center when both sides are continuous on the box;
   - otherwise split into four children at ratio `0.47` (avoids repeatedly splitting exactly on common domain boundaries such as `x = 0`);
   - stop after `MAX_DEPTH = 12` or `MAX_NODES_PER_PIXEL = 32` nodes.
3. **Adaptive second chance.** If the first pass finished cheaply (elapsed < min(100 ms, 5% of timeout)) and some pixels are still unresolved, they are retried once with a 256-node budget and a secondary deadline of at most 25% of the timeout. This resolves isolated origin/tangent pixels without letting expensive pole-heavy relations blow their time budget.
4. **Pixels** are `true` (alpha 255), `false` (alpha 0) or `uncertain` (alpha 105). A false/true result is only produced when interval arithmetic proves it; undecided pixels are exposed explicitly instead of guessed.

Implicit `world_box` nudges the sampling grid by a tiny fraction of a pixel (`xoff = dx*1e-4`, `yoff = dy*2.7e-4`) so curves coinciding with simple coordinates (`y=0`, `x=0`, slope ±1, theta rays) fall inside pixel cells instead of permanently on cell boundaries.

Explicit `y = f(x)` relations additionally evaluate `f` per pixel in pass 2. An exact domain-none marks the pixel false immediately; a two-sided unbounded partial value (interior pole) is marked uncertain immediately instead of spending the refinement budget.

### Evaluation semantics

- Structural equality short-circuits identical subexpressions (`A = A`, `A ≤ A`, etc.) and `Eq(A, |A|)` is exact when `A` is known non-negative/negative; `And`/`Or` use Kleene short-circuiting.
- `parse_relation` interns structurally identical subtrees (hash-cons), and each top-level `eval_real`/`eval_bool` call memoizes by node pointer in a `thread_local` cache (recreated per call, so changing `Args` cannot return stale values).
- `make_interval(lo, hi)` builds midpoint/radius directly rather than via `arb_set_interval_arf`; zero-anchored intervals keep lower bound exactly `0` (or upper bound exactly `0`) so `sqrt`/`log` do not see spurious negative endpoints from the 30-bit `mag` radius rounding. `arb_clip` uses the same safe construction.
- `sqrt`, `log`, `div`/`inv`, `tan`/`cot`/`sec`/`csc` handle one-sided domains. `inv` calls `arb_inv` when zero is excluded (tight bounds; fixes sec/csc interval blow-up). `sqrt`, `asin`, `acos`, `acosh`, `atanh` evaluate directly with unions of endpoint values. Wildly large intermediate values use finite `BIG = 1e9`.
- `continuous_on_box` handles complex-typed expressions, `Re/Im/Arg/Conj`, division, log/logbase, sqrt, trig poles, atan2, powers, `If` (decided condition), inverse/hyperbolic functions, floor/ceil/round/sign/mod (when locally constant), `List`, ranked min/max, Bessel and generic analytic real functions, allowing IVT where sound. `check_ivt` also handles `If` and Or guards.

### Parametric renderer

`t` is split into 128 chunks and recursively bisected. Each interval maps to a pixel rectangle; the rectangle is marked true when it resolves to a single pixel or when it covers at most 4 pixels and the predicate is true (the ≤4 allowance avoids infinite recursion when a curve runs along a pixel-grid boundary at `x = 0`/`y = 0`). Maximum recursion depth is 60. Unlike the implicit path, the state starts as `false` and only uncertain predicate pixels are marked uncertain.

### Multi-threading

`gp_render_png_ex` accepts `threads` in `1..32`. `render_relation` clamps the value and dispatches:

- implicit relations without free parameters split into horizontal strips when `height >= threads*4` and `pixels >= 4096`; each strip gets its own `ImplicitRenderer` with adjusted `ymin`/`ymax`/`height`, then RGBA and statistics are merged. Small images stay single-threaded to avoid overhead.
- implicit relations with free parameters enumerate parameters single-threaded (sharing one timeout) to avoid redundant work per strip.
- parametric relations distribute the 128 `t` chunks across threads, each with an independent `ParametricRenderer`; alpha is merged with max priority `255 > 105 > 0`.
- explicit relations run through the implicit path and therefore also benefit from strip splitting, though single-threaded rendering is already fast.

### Output

RGBA8 PNG with transparent background, true alpha 255, uncertain alpha 105. Optional SSAA (`1..4`) renders at the scaled resolution and averages alpha (producing intermediate coverage values). `RenderResult` reports `eval_count`, `pixels`, `pixels_complete`, `pixels_true`, `pixels_uncertain`, `complete`, `timed_out`, `time_ms`, `threads_used`, `t_min`, `t_max`. When SSAA > 1 the diagnostic pixel counts refer to the high-resolution render stage. A timeout still returns the partial PNG with the `timed_out` flag/header.

## Python backend (`backend/`)

- `core_bridge.py` locates `build/core/graphest_core.dll` (or `libgraphest_core.so` / env `GRAPHEST_CORE_DLL`), registers its directory with `os.add_dll_directory` and `PATH`, loads it with `ctypes`, validates arguments (including `threads`), copies PNG bytes before freeing native memory, and parses statistics JSON. Native calls are limited by a `Semaphore(min(4, cpu_count))`; FLINT/Arb calls operate on separate objects and were stress-tested with 8 concurrent renders.
- `server.py` is a `ThreadingHTTPServer`: serves `web/` (excluding `tests/` and dotfiles, with path-traversal checks), exposes `/api/health`, `/api/examples`, `/api/parse`, `/api/render`, returns JSON errors with messages/offsets, reads optional `threads` (default 1) and adds `X-Graphest-*` diagnostic headers (including `X-Graphest-Threads`/`X-Graphest-Timed-Out`) to PNG responses. Handler socket timeout is 30 s. `log_error` suppresses normal timeout/connection messages unless verbose; `handle_error` suppresses `ConnectionError`/`TimeoutError`/`socket.timeout` (notably Windows WinError 10053 when the browser aborts a debounced request). Unknown POST paths drain the request body first so HTTP/1.1 keep-alive stays in sync. `health` includes `python`, `cpu_count`, `max_threads`. Defaults to `127.0.0.1`.
- `run.py` re-execs with the system Python 3.13 when the current interpreter is not 3.13 and system Python313 is available (PATH's `python` on this machine is Espressif 3.11), while preserving arguments. `start.bat`/`start.sh` check for the native DLL (building if needed), pick the system Python, start the server and open the browser (`GRAPHEST_NO_OPEN=1` skips opening).

## Web frontend (`web/`)

No bundler, no npm runtime dependencies, no CDN. `app.js` handles API calls, live parse validation, per-relation render staleness (`rel.renderSeq` + `AbortController`), alpha-mask tinting, grid/axes toggles (grid lines/labels follow `showGrid`; axis lines/arrows follow `showAxes`), pan/zoom, editable view-range panel synchronized with pan/zoom, document JSON, localStorage, light/dark themes, and an export dialog with width/height, bounds, SSAA, threads, background, grid/axes options, progress, cancel, retry, and concurrency limit 2.

List interactions: clicking a relation's text opens an inline `.rel-edit` input (Enter/blur commits after silent parse validation, Esc cancels; valid edits persist and re-render); re-checking visibility immediately calls `renderRelation`; deleting aborts in-flight requests.

Timeouts: preview requests use render budget 12000 ms and client timeout 18000 ms with `threads = min(4, hardwareConcurrency)`; export uses 60000/65000 ms with `1..min(8, hardwareConcurrency)`. When the backend reports `X-Graphest-Timed-Out: 1`, the row shows a warning dot and 「部分结果（计算超时）」 while still displaying the partial image; export warns that some layers are partial timeout results.

Accessibility/visual verification: Playwright (Edge) smoke test at desktop size (includes grid/axes canvas hash change, visibility re-render, inline edit, export request body), axe-core 0 violations in earlier audit at 1440×900 and 390×844, desktop/mobile/dark screenshots in `docs/screenshots/`.
