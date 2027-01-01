#!/usr/bin/env python3
"""Compare our parser's builtin function table with upstream context.rs.

Extracts every `.def("name", Def::...)` from the upstream snapshot, synthesizes
a call for each callable definition and asks our CLI to parse it.  Reports
functions that upstream defines but our parser rejects.
"""
from __future__ import annotations

import json
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CONTEXT = ROOT / "upstream" / "graphest-4e55c28" / "rust" / "src" / "context.rs"
CLI = ROOT / "build" / "core" / "graphest-core.exe"

IDENT = re.compile(r"^[A-Za-z_\u0370-\u03ff√][A-Za-z0-9_'\u0370-\u03ff]*$|^[\u0370-\u03ff√]+$")


def extract() -> list[dict]:
    src = CONTEXT.read_text(encoding="utf-8")
    defs: list[dict] = []
    pat = re.compile(r'\.def\(\s*(?:\[([^\]]*)\]|"((?:[^"\\]|\\.)*)")\s*,', re.S)
    for m in pat.finditer(src):
        names = (re.findall(r'"((?:[^"\\]|\\.)*)"', m.group(1))
                 if m.group(1) is not None else [m.group(2)])
        tail = src[m.end(): m.end() + 500]
        kind = "unknown"
        arity = 0
        if "Def::unary_of_recip" in tail:
            kind, arity = "unary_of_recip", 1
        elif "Def::recip_of_unary" in tail:
            kind, arity = "recip_of_unary", 1
        elif "Def::recip_of_binary" in tail:
            kind, arity = "recip_of_binary", 2
        elif "Def::unary(" in tail:
            kind, arity = "unary", 1
        elif "Def::binary_of_recip" in tail:
            kind, arity = "binary_of_recip", 2
        elif "Def::binary(" in tail:
            kind, arity = "binary", 2
        elif "Def::ternary(" in tail:
            kind, arity = "ternary", 3
        elif "Def::nullary(" in tail:
            kind, arity = "nullary", 0
        elif "Def::bool_constant(" in tail:
            kind, arity = "bool_constant", 0
        elif "Def::constant(" in tail:
            kind, arity = "constant", 0
        elif "Def::Constant" in tail:
            kind, arity = "Constant", 0
        elif "Def::var(" in tail:
            kind, arity = "var", 0
        elif "Def::Function" in tail:
            am = re.search(r"arity:\s*(\d+)", tail)
            kind = "Function"
            arity = int(am.group(1)) if am else 1
        for name in names:
            defs.append({"name": name, "kind": kind, "arity": arity})
    return defs


def run_parse(expr: str) -> tuple[bool, str]:
    p = subprocess.run([str(CLI), "parse", expr], capture_output=True, text=True,
                       encoding="utf-8", errors="replace", timeout=60)
    out = (p.stdout or "") + (p.stderr or "")
    return p.returncode == 0 and '"ok":true' in out, out.strip()[:200]


def synthesize(name: str, arity: int) -> list[str]:
    """Our parser only accepts relations at the top level, so wrap every call."""
    if name == "if":
        return ["if(true, 1, 2) = 1"]
    real = ", ".join(["0.5"] * arity)
    cx = ", ".join(["(0.5+0.5i)"] * arity)
    cands = [f"y = {name}({real})", f"y = {name}({cx})"]
    if arity >= 2:
        cands.append(f"y = {name}([1, 2, 3], 1)")
    return cands


def main() -> int:
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except Exception:
        pass
    defs = extract()
    callable_defs = [d for d in defs if d["kind"] not in ("var", "nullary", "constant", "Constant", "bool_constant")
                     and IDENT.match(d["name"])]
    missing, ok = [], []
    for d in callable_defs:
        parsed = False
        last = ""
        for cand in synthesize(d["name"], d["arity"]):
            good, out = run_parse(cand)
            if good:
                parsed = True
                break
            last = out
        (ok if parsed else missing).append({**d, "error": last if not parsed else ""})
    print(f"{len(callable_defs)} callable upstream definitions; {len(ok)} parse, {len(missing)} missing")
    for d in missing:
        print(f"  MISSING {d['name']!r} kind={d['kind']} arity={d['arity']}  {d['error']}")
    data = {"defs": defs, "callable": callable_defs, "missing": missing}
    (ROOT / "tests" / "data" / "upstream_functions.json").write_text(
        json.dumps(data, ensure_ascii=False, indent=1), encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
