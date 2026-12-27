# Graphest C++ / Web Port

**English** | [中文](README.md)

A port of the reliable 2D graphing core of [unageek/graphest](https://github.com/unageek/graphest) (the Rust open-source implementation of GraFEQ) to **C++20**, with a **Python local server + native web frontend** replacing Electron/WebView.

![Desktop light theme](docs/screenshots/desktop-light.png)

| Desktop (dark) | Mobile (390px) |
|---|---|
| ![Dark](docs/screenshots/desktop-dark.png) | ![Mobile](docs/screenshots/mobile-light.png) |

[Export dialog screenshot](docs/screenshots/export-dialog.png) (size, bounds, SSAA, threads, background, grid/axes).

## Features

- **Reliable plotting**: interval arithmetic (FLINT/Arb at 80-bit precision) + quadtree region classification + per-pixel subdivision + sampling + interval intermediate value theorem (IVT). Only proven true/false pixels are labeled; uncertain pixels are explicitly exposed with alpha=105 (semi-transparent blue) instead of guessing. Implicit rendering splits by horizontal strips and parametric rendering by t chunks for 1..32 threads; cheap relations automatically get a second higher-budget pass for a few unresolved boundary pixels.
- **Relation types**: `y = f(x)`, `x = f(y)`, arbitrary implicit `F(x,y) = 0` / inequalities / logical combinations, polar `r, theta` (4-branch expansion with half-plane guards to avoid atan2 branch-cut uncertainty bands), parametric `x = f(t) && y = g(t)` and polar parametric equations; complex expressions with `Re/Im/arg/~/i` and complex special functions; upstream-semantics free parameters ∃t∈ℝ, ∃m,n∈ℤ (`x + i y = exp(i t)` automatically becomes a parametric circle; `m/n` integer-domain inference and enumeration; exact elimination of `t = E(x,y)`).
- **Parser**: UTF-8, implicit multiplication, chained comparisons, `if`, `rankedMin/rankedMax`, `list/[]`, Unicode math operators and `π θ √ ≤ ≥ ≠ − × ÷`, etc.; functions cover all names in upstream docs plus common aliases (algebra, trig/inverse trig, hyperbolic, exp/log, floor/ceil/sign/mod, Gamma/Beta/incomplete Gamma/Beta, Bessel/Airy/elliptic integrals/LambertW/Fresnel/Si/Ci/Ei/li/Li/En, etc.) with complex AST normalization (`exp(i r)`, `Re/Im/Conj` expansion).
- **Domains and boundaries**: `sqrt/log/inverse trig/hyperbolic` domain endpoints are evaluated as interval endpoint unions; pole columns of `1/x` and `tan/cot/sec/csc` are conservatively marked uncertain; grid micro-shift avoids `y=0`, `x=0`, slope ±1 curves landing on pixel boundaries and turning whole rows/columns uncertain; structurally equal comparisons short-circuit (`A=A`, `A=|A|`), while hash-consing + evaluation caching significantly accelerate complex examples.
- **Frontend**: zero build, zero npm dependencies, no CDN; light/dark themes, relation list (color, line width, visibility, delete, click expression for inline editing), toggling visibility renders immediately, live parse validation, 120ms debounced rendering, pan/wheel zoom/reset, editable preview bounds panel, working grid and axes toggles, JSON save/open, localStorage, detailed PNG export dialog (size, viewport bounds, SSAA, thread count, background, grid/axes), partial-result notice on timeout, mobile drawer layout.
- **Local backend**: Python standard-library `http.server` + `ctypes`, no third-party Python dependencies; listens on `127.0.0.1` by default; `run.py` automatically switches to system Python 3.13 if available.
- **Upstream tracking**: `upstream.lock.json` + `scripts/track_upstream.py` (status/check/download); `/api/health` exposes upstream commit/version, Python version, and concurrency configuration.
- **Footprint**: web + Python backend + C++ source total about 350 KB; runtime total about 75 MB, mainly OpenBLAS 42 MB and FLINT 20 MB, replacing the Electron/WebView runtime.

## Quick Start

### One-click launch

- Windows: double-click `start.bat` (or run `start.bat` in a terminal). If `build/core/graphest_core.dll` is missing, the script tries to build it automatically with MSYS2 UCRT64, prefers system Python 3.13, then starts the server and opens the browser.
- MSYS2 / Git Bash / POSIX: run `bash start.sh` (or `./start.sh`).
- Extra arguments can be passed (e.g. `start.bat --port 8000`); set `GRAPHEST_NO_OPEN=1` in automation to skip opening the browser.

### Requirements

- Windows + MSYS2 UCRT64: gcc/g++ 16, CMake ≥ 3.20, Ninja (verified on this machine);
- Python ≥ 3.9 (system Python 3.13 recommended; if `python` on PATH is not 3.13 and system Python313 exists, `run.py` automatically re-execs into it);
- Runtime and headers are staged in `third_party/msys2_local/ucrt64/`; builds also use base libraries from `C:/msys64/ucrt64` (GMP/MPFR/zlib, etc.), see `third_party/README.md`.

### Build the C++ core

In an MSYS2 UCRT64 shell (or Git Bash with `cmake`/`ninja`/`g++` on PATH):

```bash
cmake -S core -B build/core -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER_LAUNCHER=ccache
cmake --build build/core
# or simply: bash scripts/build_core.sh
```

Artifacts:

- `build/core/graphest_core.dll` (about 513 KB, C ABI shared library);
- `build/core/graphest-core.exe` (about 83 KB, debug/smoke CLI);
- Required runtime DLLs are automatically copied to the same directory (`libflint-24.dll`, `libopenblas.dll`, `libgfortran-5.dll`, `libquadmath-0.dll`, `libgmp-10.dll`, `libmpfr-6.dll`, `libstdc++-6.dll`, `zlib1.dll`, `libgomp-1.dll`, `libgcc_s_seh-1.dll`, `libwinpthread-1.dll`), so Python can load the library directly.

### Start the application

```bash
python run.py --port 8000
# optional: auto-open browser / change port / listen address
python run.py --port 8000 --open
python run.py --host 127.0.0.1 --port 0
```

Open <http://127.0.0.1:8000/> in a browser. Startup prints the core version, upstream commit, and loaded DLL path. If the DLL has not been built, the server exits with a clear error.

### Tests

```bash
bash scripts/test.sh
# equivalent to:
node --check web/app.js
PYTHONIOENCODING=utf-8 python -m unittest discover -s tests -v
```

Current tests: **30** (backend API/static hosting/path traversal/ctypes bridge/multithreading/SSAA/quiet client disconnect/plot quality regressions/partial PNG on timeout/quiet server timeout logs/full 48-entry Examples.md regression/free parameters and complex expressions/26 upstream function-name coverage + 4 CLI), all passing in about 13 seconds. `tests/data/examples_md.json` is the 48-entry snapshot extracted from upstream `Examples.md`; regenerate it with `python scripts/extract_examples_md.py` after upstream updates.

Optional real-browser interaction test (requires system Python 3.13 + Playwright + Edge; verified on this machine):

```bash
# first start: python run.py --port 8765
/c/Users/Administrator/AppData/Local/Programs/Python/Python313/python.exe tests/ui_smoke.py http://127.0.0.1:8765/
python.exe tests/ui_editor.py http://127.0.0.1:8765/
python.exe tests/ui_document.py http://127.0.0.1:8765/
python.exe tests/ui_nav.py http://127.0.0.1:8765/
```

The script verifies: default relation rendering, grid/axes toggles visibly change the canvas, invalid input validation, Enter to add, re-checking visibility renders immediately, inline expression editing (Enter commit / Esc cancel), example dropdown, deleting a relation, applying/resetting preview bounds, zoom re-rendering, theme switching, JSON save, export dialog (custom 640×480, SSAA=2, multiple threads, checking the POST request body and PNG download), and no console/network errors. `tests/ui_editor.py` covers inline editing (decorations, error highlighting, Alt symbols), `tests/ui_document.py` the menu bar/settings/document lifecycle, and `tests/ui_nav.py` zoom levels, Home and the Go To dialog. Playwright + axe also verified **0 axe violations** at 1440×900 and 390×844 (screenshots in `docs/screenshots/`).

## Directory Structure

```text
core/                 C++20 core (C ABI + CLI)
  include/graphest_core.h
  src/{api,parser,eval,render,main}.cpp, expr.hpp, arb_util.hpp
backend/              Python local server and ctypes bridge
  core_bridge.py, server.py, examples.json, __init__.py
web/                  native HTML/CSS/JS frontend (zero build)
  index.html, styles.css, app.js, favicon.svg, tests/mock_server.py
tests/                unittest suite + optional Playwright UI smoke test
scripts/              build_core.sh, test.sh, track_upstream.py, extract_examples_md.py
tests/data/           examples_md.json (full upstream Examples.md regression snapshot)
docs/                 ARCHITECTURE.md, UPSTREAM.md, screenshots/
third_party/          FLINT/OpenBLAS/GCC runtime and headers (local staging)
upstream/             upstream snapshots and archives (development reference)
upstream.lock.json    upstream version lock and verification metadata
run.py                launch entry point
start.bat / start.sh  one-click launch scripts
```

## HTTP API

| Method | Path | Request | Response |
|---|---|---|---|
| GET | `/api/health` | — | `{ok:true, core:"graphest_core", version, upstream:"03e878aa", upstream_commit, upstream_version, library, python, cpu_count, max_threads}`; 503 JSON if the core is unavailable. |
| GET | `/api/examples` | — | `{ok:true, examples:[{name, relation}]}` (26 examples, including complex/free parameters/Euler's formula). |
| POST | `/api/parse` | `{"relation":"y = sin(x)"}` | Success: `{ok:true, type:"explicit_x"|"explicit_y"|"implicit"|"parametric", ast, normalized, vars:[...]}`; syntax errors also return **HTTP 200**: `{ok:false, error:{message, start, end}}` (for frontend range highlighting). Invalid JSON returns 400. |
| POST | `/api/render` | `{"relation":"y = sin(x)", "bounds":[xmin,xmax,ymin,ymax], "width":800, "height":600, "ssaa":1, "threads":1, "timeout_ms":2000}` | Success: `image/png`, transparent-background RGBA (alpha=0 false / 255 true / 105 uncertain); with `ssaa>1` the output is averaged coverage alpha (intermediate values possible). Errors: 400/500 JSON `{ok:false, error:{message,...}}`. |
| POST | `/api/render-stream` | same as `/api/render` | Success: `application/x-ndjson` (chunked), one JSON object per line: `{"type":"frame","kind":"preview"|"band"|"full","x","y","w","h","W","H","png":<base64>,"stats":{...}}`, last line `{"type":"done","stats":{...},"complete","timed_out","relation_type"}`. Used by the frontend's progressive preview: a 1/4-resolution preview frame first, then up to 8 full-resolution horizontal bands (parametric/free-parameter relations arrive as one full frame); the bands are pixel-identical to `/api/render`. Errors before the stream starts are still 400 JSON; errors inside the stream are `{"type":"error","message":...}`. |

`/api/render` responses include diagnostic headers: `X-Graphest-Type`, `X-Graphest-Complete`, `X-Graphest-Timed-Out`, `X-Graphest-Time-Ms`, `X-Graphest-Pixels-True`, `X-Graphest-Pixels-Uncertain`, `X-Graphest-Threads`. On timeout it still returns HTTP 200 with a partial PNG (`X-Graphest-Timed-Out: 1`), and the frontend shows “Partial result (computation timed out)” on the relation row.

Limits: `width/height` 1..4096, `ssaa` 1..4, `threads` 1..32 (default 1; frontend preview uses min(4, hardwareConcurrency), export max min(8, hardwareConcurrency)), `timeout_ms` 1..60000 (frontend preview 12000, client timeout 18000; export 60000, client timeout 65000), `bounds` must be finite with `xmin<xmax, ymin<ymax`, relation string max 8192 chars, request body max 128 KB. Client cancellations or idle keep-alive timeouts are handled quietly without printing WinError 10053 / `Request timed out` stack traces; unknown POST paths drain the request body first to keep the connection in sync.

## Performance and Reliability

At 512×512, viewport `[-10,10]×[-10,10]`, `ssaa=1` (4-core release build on this machine, single independent render including PNG encoding):

| Relation | Type | 1 thread | 4 threads | Complete | Notes |
|---|---|---|---|---|---|
| `y = sin(x)` | explicit_x | ~15 ms | ~9 ms | yes | |
| `x^2 + y^2 = 25` | implicit | ~25 ms | ~14 ms | yes | |
| `sin(x) = cos(y)` | implicit | ~140 ms | ~48 ms | yes | |
| `y = 1/x` | explicit_x | ~20 ms | ~11 ms | no | entire column at the pole conservatively uncertain (512 pixels) |
| `y = tan(x)` | explicit_x | ~106 ms | ~39 ms | no | pixel column at each pole conservatively marked uncertain (6 columns) |
| `y = sqrt(x)` | explicit_x | ~7 ms | ~9 ms | no | only 1 uncertain pixel |
| `y = log(x)` | explicit_x | ~11 ms | ~9 ms | yes | complete after boundary fix |
| `r = 1 + cos(theta)` | implicit | ~60 ms | ~38 ms | no | polar expansion, only 1 uncertain pixel |
| `theta = pi/2` | implicit | ~44 ms | ~18 ms | yes | |
| `x = cos(t) && y = sin(t)` | parametric | ~1 ms | ~3 ms | yes | multithreading has fixed overhead for small images |
| `\|x\| + \|y\| = 1` | implicit | ~4 ms | ~3 ms | yes | |
| `y = sin(x^2)` | explicit_x | ~84 ms | ~48 ms | yes | |
| `y = Re(exp(i x))` | explicit_x | ~15 ms | ~11 ms | yes | rendered as a real curve after complex normalization |
| `x + i y = exp(i t)` | parametric | ~1 ms | ~3 ms | yes | automatically converted to `x=cos(t), y=sin(t)` |

These are CLI/bridge measurements for single independent renders. Concurrent web preview renders are limited by a backend semaphore (≤4 at once); preview render timeout is 12000 ms (client 18000 ms), and timeouts return partial results marked “Partial result (computation timed out)”. The export dialog can set resolution, viewport, SSAA, and thread count independently (timeout 60000 ms / client 65000 ms). Higher resolution, complex polar curves, or special functions (e.g. `BesselJ`) take longer; increase `timeout_ms` and accept blue uncertain regions or conservative partial results on timeout.

## Scope and Known Limitations

- **No full Tupper interval-set / static term cache**: uses AST interval evaluation + hash-consing/evaluation cache + quadtree subdivision. Code is small and easy to port, but it is slower than the upstream Rust implementation on pathological oscillations/polar curves/special functions and may leave more uncertain pixels.
- **Uncertain pixels are honest results**: `alpha=105` means interval arithmetic and finite subdivision could not prove true/false; it does not mean an error. Improve with higher resolution, adjusted viewport, or larger timeout; `MAX_DEPTH=12`, per-pixel base budget `32` nodes, and cheap relations (first pass under 5% of timeout and ≤100 ms) get one second pass for unresolved pixels with up to `256` nodes and a short deadline.
- **Poles/boundaries**: the pixel column at a pole of `1/x` or `tan/cot/sec/csc` may be conservatively marked uncertain for the whole column (e.g. about 1 column per pole in a 512-high image, i.e. 512 pixels); `sqrt/log/asin/acos/acosh/atanh` now use endpoint-union evaluation, usually leaving 0–a few uncertain pixels near the curve, though `atanh` near ±1 may still have more.
- **Free parameters**: implicit relations support ∃t∈ℝ, ∃m,n∈ℤ. `x=f(t) ∧ y=g(t)` (including normalized `x + i y = exp(i t)`) uses exact parametric rendering; `t = E(x,y)` uses exact substitution elimination; other implicit relations with free `t` sample 64 points over the inferred range/period and merge (a conservative approximation, not full symbolic projection). Integer `m/n` parameters infer finite ranges (clamped to ±64) from predicate constraints and coordinate coupling, then enumerate integers; free `m/n` in parametric equations is still unsupported (reports an error).
- **SSAA and statistics**: with `ssaa>1` the backend renders at high resolution then downsamples; output alpha is averaged coverage (intermediate 0–255 values possible), while diagnostic pixel statistics still count the high-resolution render stage.
- **Complex numbers**: complex arithmetic, `Re/Im/arg/Conj/~/i`, and complex special functions (via FLINT Acb) are supported; `exp(i r)` and linear `Re/Im/Conj` normalize to real expressions; a few complex special functions without explicit implementations return conservative intervals (uncertain) rather than failing. Special functions such as `BesselJ` are slow to render (not included in default examples).
- **Platform**: currently built and verified only on Windows MSYS2 UCRT64; `C:/msys64/ucrt64` paths in `CMakeLists.txt` are Windows-specific. Linux/macOS need adjusted library paths and a locally built `libgraphest_core.so/.dylib`.
- **Concurrency**: multithreading applies only to implicit rendering and parametric t chunks; explicit `y=f(x)` rendering is already fast and benefits little from more threads. Thread count is capped at 32; threads beyond CPU cores will not speed things up.
- **Security**: local tool with no authentication/rate limiting; binds `127.0.0.1` by default. Add access control yourself if binding `0.0.0.0`.
- **PNG output**: transparent alpha mask; the frontend recolors by relation color, so the backend does not output colored curves.

## Upstream Tracking

The upstream snapshot is locked in `upstream.lock.json` (commit `03e878aa176f141c90af264ba5a3a6a70ce6ff47`, upstream version `2.3.1`).

```bash
python scripts/track_upstream.py status
python scripts/track_upstream.py check --proxy http://127.0.0.1:7897
```

`check` exit codes: 0 = remote matches lock and core commit matches, 2 = upstream has new commits, 1 = network/local inconsistency. Direct GitHub access may require a local proxy (MSYS2 git's direct schannel handshake has failed before); the script reports errors clearly rather than false success. See [docs/UPSTREAM.md](docs/UPSTREAM.md) for the detailed update workflow and upstream module mapping.

## Documentation and License

- [docs/KERNEL_PRINCIPLES_ZH.md](docs/KERNEL_PRINCIPLES_ZH.md): kernel principles report in Chinese (why Graphest plots reliably).
- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md): core algorithms, domain handling, API, and frontend rendering pipeline.
- [docs/UPSTREAM.md](docs/UPSTREAM.md): upstream module mapping and rolling update workflow.
- [web/README.md](web/README.md): frontend interaction and development details.
- `LICENSE`: MIT (retains upstream Masashi Mizuno copyright notice).
- `THIRD_PARTY_NOTICES.md`: third-party notices for FLINT/OpenBLAS/GMP/MPFR/zlib/GCC runtime, etc.
