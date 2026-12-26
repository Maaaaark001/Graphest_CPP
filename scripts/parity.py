#!/usr/bin/env python3
"""Run our C++ core against the upstream reference PNGs.

Usage:
    python scripts/parity.py                  # all 282 cases
    python scripts/parity.py --file constant  # only constant.rs cases
    python scripts/parity.py --limit 20       # first N cases
"""
from __future__ import annotations

import argparse
import json
import subprocess
import sys
import time
from pathlib import Path

from PIL import Image, ImageChops, ImageStat

ROOT = Path(__file__).resolve().parent.parent
CLI = ROOT / "build" / "core" / "graphest-core.exe"


def run_one(case: dict, out_dir: Path, timeout_ms: int, threads: int) -> dict:
    out = out_dir / (case["id"] + ".png")
    args = [
        str(CLI), "graph", case["expr"],
        "--bounds", *map(str, case["bounds"]),
        "--size", *map(str, case["size"]),
        "--ssaa", str(case["ssaa"]),
        "--pen-size", str(case["pen_size"]),
        "--dilate", case["dilate"],
        "--pad-bottom", str(case["pad_bottom"]),
        "--pad-left", str(case["pad_left"]),
        "--pad-right", str(case["pad_right"]),
        "--pad-top", str(case["pad_top"]),
        "--timeout", str(timeout_ms),
        "--threads", str(threads),
        "-o", str(out),
    ]
    t0 = time.perf_counter()
    try:
        p = subprocess.run(args, capture_output=True, text=True, encoding="utf-8", errors="replace",
                           timeout=timeout_ms / 1000 + 180)
    except subprocess.TimeoutExpired:
        return {"id": case["id"], "status": "timeout", "dt": time.perf_counter() - t0}
    dt = time.perf_counter() - t0
    if p.returncode != 0 or not out.is_file():
        detail = (p.stdout + p.stderr).strip().replace("\n", " ")[-240:]
        return {"id": case["id"], "status": "error", "detail": detail, "dt": dt}
    try:
        ours = Image.open(out).convert("RGB")
        ref = Image.open(ROOT / case["reference"]).convert("RGB")
    except Exception as e:  # pragma: no cover
        return {"id": case["id"], "status": "decode-error", "detail": str(e), "dt": dt}
    if ours.size != ref.size:
        return {"id": case["id"], "status": "size-mismatch",
                "ours": list(ours.size), "ref": list(ref.size), "dt": dt}
    diff = ImageChops.difference(ours, ref)
    hist = diff.convert("L").histogram()
    npx = ours.size[0] * ours.size[1]
    bad = npx - hist[0]
    mean_abs = sum(ImageStat.Stat(diff).sum) / (npx * 3)
    return {
        "id": case["id"], "status": "ok", "exact": bad == 0,
        "match": 1.0 - bad / npx, "bad": bad,
        "mean_abs": mean_abs, "dt": dt,
    }


def _write_diff(case: dict, ours_path: Path, diff_dir: Path) -> None:
    """Save a side-by-side comparison: reference | ours | diff heat."""
    diff_dir.mkdir(parents=True, exist_ok=True)
    ours = Image.open(ours_path).convert("RGB")
    ref = Image.open(ROOT / case["reference"]).convert("RGB")
    w, h = ref.size
    scale = max(1, min(4, 512 // max(w, 1)))
    if scale > 1:
        ours = ours.resize((w * scale, h * scale), Image.NEAREST)
        ref = ref.resize((w * scale, h * scale), Image.NEAREST)
    w, h = ref.size
    diff = ImageChops.difference(ours, ref).convert("L")
    panel = Image.new("RGB", (w * 3 + 8, h), (255, 0, 255))
    panel.paste(ref, (0, 0))
    panel.paste(ours, (w + 4, 0))
    panel.paste(diff.convert("RGB"), (w * 2 + 8, 0))
    panel.save(diff_dir / (case["id"] + "_diff.png"))


def main(argv: list[str] | None = None) -> int:
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except Exception:
        pass
    ap = argparse.ArgumentParser()
    ap.add_argument("--file", default=None, help="only cases from this graph_tests source file")
    ap.add_argument("--id", default=None, help="comma-separated case ids or id prefixes")
    ap.add_argument("--diff-dir", type=Path, default=None, help="write a diff image for non-exact cases")
    ap.add_argument("--limit", type=int, default=0)
    ap.add_argument("--timeout", type=int, default=10000)
    ap.add_argument("--threads", type=int, default=4)
    ap.add_argument("--out-dir", type=Path, default=ROOT / "build" / "parity")
    ap.add_argument("--json", type=Path, default=None)
    args = ap.parse_args(argv)

    data = json.loads((ROOT / "tests" / "data" / "upstream_cases.json").read_text(encoding="utf-8"))
    cases = data["cases"]
    if args.file:
        cases = [c for c in cases if c["file"].startswith(args.file)]
    if args.id:
        want = [s.strip() for s in args.id.split(",") if s.strip()]
        cases = [c for c in cases if any(c["id"].startswith(w) or w in c["expr"] for w in want)]
    if args.limit:
        cases = cases[: args.limit]
    args.out_dir.mkdir(parents=True, exist_ok=True)

    results = []
    for i, case in enumerate(cases, 1):
        r = run_one(case, args.out_dir, args.timeout, args.threads)
        results.append(r)
        if r["status"] == "ok":
            if args.diff_dir and not r["exact"]:
                _write_diff(case, args.out_dir / (case["id"] + ".png"), args.diff_dir)
            flag = "EXACT" if r["exact"] else f"{r['match'] * 100:.2f}%"
            print(f"[{i}/{len(cases)}] {r['id']} {case['expr'][:40]!r} {flag} bad={r['bad']} {r['dt']:.2f}s", flush=True)
        else:
            print(f"[{i}/{len(cases)}] {r['id']} {case['expr'][:40]!r} {r['status']} {r.get('detail', '')}", flush=True)

    ok = [r for r in results if r["status"] == "ok"]
    exact = sum(1 for r in ok if r["exact"])
    print(f"\n{len(cases)} cases: {len(ok)} rendered, {exact} pixel-exact, "
          f"{len(results) - len(ok)} failed")
    if ok:
        mean_match = sum(r["match"] for r in ok) / len(ok)
        print(f"mean pixel match {mean_match * 100:.3f}%")
    by_file: dict[str, list[dict]] = {}
    for c, r in zip(cases, results):
        by_file.setdefault(c["file"], []).append(r)
    for name, rs in sorted(by_file.items()):
        good = [r for r in rs if r["status"] == "ok"]
        ex = sum(1 for r in good if r["exact"])
        mm = sum(r["match"] for r in good) / len(good) if good else 0.0
        print(f"  {name:16s} {ex:3d}/{len(rs):3d} exact  mean {mm * 100:6.2f}%")
    if args.json:
        args.json.write_text(json.dumps(results, ensure_ascii=False, indent=1), encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
