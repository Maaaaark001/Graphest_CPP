# Intentional divergences from upstream

Upstream reference: `upstream/graphest-f4bab6d` (v2.5.0, commit `f4bab6d`).

These are places where the C++ port does not reproduce upstream Rust code
literally, because the alternative is tighter, faster or more robust while the
observable result is the same or better. They are kept on purpose, not gaps.

| Area | Upstream | Ours | Why | Status |
|---|---|---|---|---|
| Interval arithmetic and decorations | `inari` (Rust crate) `DecInterval` / `TupperIntervalSet` | FLINT `arb_t` / `acb_t` with `Def` levels (`DEF_NONE`/`DEF_PARTIAL`/`DEF_FULL`) | FLINT is already the numeric backend and gives verified enclosures; no separate inari port needed. Same contract: input outside the domain -> empty -> no solution -> white; partially defined -> uncertain -> blue | committed (`core/src/eval.cpp`) |
| Special functions (`psi`, `Li_s` for s>0, incomplete elliptic `F/E/Pi`, `Gamma(a,x)`, `root`) | inari functions + `monotone_over` helpers | FLINT/Arb point evaluations with monotone/parity endpoint enclosures | tighter enclosures, matches upstream reference images (`y = psi(x)` 77.5% -> 99.0%, `Li(3,x)` 2.6% -> 100%, `Pi(2,x,3/10)` 49% -> 99.4%) | committed |
| `root(cs, k)` | `TupperIntervalSet` root finder on Bernstein coefficients (`interval_set_ops/root.rs`, 873 lines) | exact-coefficient root finding + interval Newton and sign bisection for interval coefficients | same root semantics for exact rational coefficients; interval-coefficient certification is slower on three-root disjunctions (see `docs/UPSTREAM.md` remaining gaps) | partial |
| Progressive rendering | Leaflet tile pipeline: one `graph` process per tile, tiles appear as they finish (`src/main/main.ts:700-790`) | `POST /api/render-stream`: one HTTP stream with an optional 1/4-resolution preview frame, then 8 full-resolution row bands as NDJSON (`backend/server.py`, `web/app.js`) | no Leaflet/tile map in a plain web app; row bands are pixel-identical to the plain `/api/render` image for explicit/implicit relations (verified), so the final image is unchanged; parametric/free-parameter relations stream one full frame | implemented |
| `gcd` / `lcm` | interval extension with a Euclid chain over interval sets | exact integers only, `DEF_PARTIAL` otherwise | not ported yet; documented gap | not ported |
| Frontend shell | Electron + native menu bar + `.graphest` documents | dependency-free web UI (`web/`, `backend/`) | browser deliverable; see `docs/FRONTEND_PARITY.md` for the feature-by-feature table | documented |
| Interval precision | inari `f64` intervals: at large `x` (e.g. `y = sin(x)` near `x ≈ 1e15`) upstream widens to a blue (uncertain) band | FLINT/Arb intervals: tight enclosure, white where the value is determined | higher precision is the better behaviour; kept on purpose | committed |
| `Gamma(a, x)` for non-positive integer `a` | upstream evaluates through `monotone_over` after the pole split | FLINT `arb_hypgeom_gamma_upper/lower` directly (no early exit for non-positive integer `a`) | same reference output, simpler code; `Γ(-1,x)` 49.9% -> 99.0% | committed |
| Per-row graph controls (colour / pen) | Fluent colour-picker popover with alpha, thickness presets 1/2/3 (`PenButton.tsx`) | native `<input type=color>` + opacity slider, numeric thickness input 0-1000 | same document fields (`color` as CSS colour with alpha, `thickness`); fewer widgets, no popover focus trap to reproduce | committed |
| Export anti-aliasing | `RenderDialog.tsx` offers 1, 5, 9, 13, 17, 21, 25 (N × N SSAA) | `#ex-ssaa` offers 无 / 2 × 2 / 3 × 3 / 4 × 4 (ssaa 1..4) | the core clamps `ssaa` to 4 (`render.cpp:732`); 25 × 25 supersampling would cost 625 samples per pixel on top of the adaptive coverage renderer | documented |
| Export output path | native save dialog with a remembered directory (`RenderDialog.tsx:586`, `main.ts:810-820`) | `#ex-filename` (persisted) + browser download | a browser tab cannot pick a directory; the filename is remembered in `graphest.web.export.v1` instead of the path | documented |
| Export alpha compositing | `correctAlpha` in the native export (`exportImage.ts:37-69`) | `#ex-alpha` composites each stroke layer in linear light in the browser (`compositeLinear`) | same intent, done on the canvas; per-tile status is listed in `#export-messages` | implemented |
