"""Extract the upstream graph regression cases (rust/tests/graph_tests/*.rs) into JSON.

Upstream declares every case with the `t!` macro from rust/tests/graph.rs. The macro
takes a UUID test id, the graph CLI arguments, and optional `@opt(...)` blocks that are
expanded into `--opt value` pairs:

    t!(t_xxxx, "y = abs(x)", @bounds(-4, 4, -4, 4), @size(64, 64), @ssaa(3))

This script parses those invocations (balanced parens, string aware), applies the
upstream CLI defaults, and records whether a reference PNG exists.
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

DEFAULTS = {
    "bounds": [-10.0, 10.0, -10.0, 10.0],
    "size": [1024, 1024],
    "ssaa": 1,
    "pen_size": 1.0,
    "dilate": "1",
    "pad_left": 0,
    "pad_right": 0,
    "pad_top": 0,
    "pad_bottom": 0,
}

OPTION_NAMES = {
    "bounds": "bounds",
    "size": "size",
    "ssaa": "ssaa",
    "pen_size": "pen_size",
    "dilate": "dilate",
    "pad_left": "pad_left",
    "pad_right": "pad_right",
    "pad_top": "pad_top",
    "pad_bottom": "pad_bottom",
}


def strip_comments(text: str) -> str:
    """Remove // comments outside of string literals."""
    out = []
    i = 0
    n = len(text)
    while i < n:
        c = text[i]
        if c == '"':
            j = i + 1
            while j < n:
                if text[j] == "\\":
                    j += 2
                    continue
                if text[j] == '"':
                    break
                j += 1
            out.append(text[i : j + 1])
            i = j + 1
            continue
        if c == "/" and i + 1 < n and text[i + 1] == "/":
            while i < n and text[i] != "\n":
                i += 1
            continue
        out.append(c)
        i += 1
    return "".join(out)


def split_top_level(body: str) -> list[str]:
    """Split a comma separated argument list, respecting parens and strings."""
    parts: list[str] = []
    depth = 0
    cur: list[str] = []
    i = 0
    n = len(body)
    while i < n:
        c = body[i]
        if c == '"':
            j = i + 1
            while j < n:
                if body[j] == "\\":
                    j += 2
                    continue
                if body[j] == '"':
                    break
                j += 1
            cur.append(body[i : j + 1])
            i = j + 1
            continue
        if c in "([{":
            depth += 1
        elif c in ")]}":
            depth -= 1
        if c == "," and depth == 0:
            parts.append("".join(cur).strip())
            cur = []
            i += 1
            continue
        cur.append(c)
        i += 1
    tail = "".join(cur).strip()
    if tail:
        parts.append(tail)
    return [p for p in parts if p]


def matching_paren(text: str, open_idx: int) -> int:
    """Return the index of the parenthesis closing text[open_idx]."""
    depth = 0
    i = open_idx
    n = len(text)
    while i < n:
        c = text[i]
        if c == '"':
            i += 1
            while i < n:
                if text[i] == "\\":
                    i += 2
                    continue
                if text[i] == '"':
                    break
                i += 1
            i += 1
            continue
        if c == "(":
            depth += 1
        elif c == ")":
            depth -= 1
            if depth == 0:
                return i
        i += 1
    raise ValueError("unbalanced parentheses")


STRING_RE = re.compile(r'^"((?:[^"\\]|\\.)*)"$', re.S)


def unquote(token: str) -> str | None:
    m = STRING_RE.match(token.strip())
    if not m:
        return None
    raw = m.group(1)
    out = []
    i = 0
    while i < len(raw):
        if raw[i] == "\\" and i + 1 < len(raw):
            esc = raw[i + 1]
            out.append({"n": "\n", "t": "\t", "\\": "\\", '"': '"'}.get(esc, esc))
            i += 2
            continue
        out.append(raw[i])
        i += 1
    return "".join(out)


NUMBER_RE = re.compile(r"^[-+]?(\d+(\.\d*)?|\.\d+)([eE][-+]?\d+)?[fF]?$")


def to_number(token: str) -> float | None:
    tok = token.strip().replace("_", "")
    if not NUMBER_RE.match(tok):
        return None
    return float(tok.rstrip("fF"))


def parse_option(name: str, args: list[str]) -> tuple[str, object] | None:
    key = OPTION_NAMES.get(name)
    if key is None:
        return None
    if key == "bounds":
        if len(args) != 4:
            raise ValueError(f"@bounds expects 4 values, got {args}")
        vals = [to_number(a) for a in args]
        if any(v is None for v in vals):
            raise ValueError(f"@bounds needs numeric literals, got {args}")
        return key, [float(v) for v in vals]  # type: ignore[arg-type]
    if key == "size":
        if len(args) != 2:
            raise ValueError(f"@size expects 2 values, got {args}")
        vals = [to_number(a) for a in args]
        if any(v is None for v in vals):
            raise ValueError(f"@size needs numeric literals, got {args}")
        return key, [int(v) for v in vals]  # type: ignore[arg-type]
    if key == "ssaa":
        if len(args) != 1 or to_number(args[0]) is None:
            raise ValueError(f"@ssaa expects one integer, got {args}")
        return key, int(float(args[0]))
    if key == "pen_size":
        if len(args) != 1 or to_number(args[0]) is None:
            raise ValueError(f"@pen_size expects one number, got {args}")
        return key, float(args[0])
    if key == "dilate":
        if len(args) != 1:
            raise ValueError(f"@dilate expects one value, got {args}")
        text = unquote(args[0])
        return key, text if text is not None else args[0].strip()
    if key.startswith("pad_"):
        if len(args) != 1 or to_number(args[0]) is None:
            raise ValueError(f"@{name} expects one integer, got {args}")
        return key, int(float(args[0]))
    raise ValueError(f"unknown option @{name}")


def parse_cases(text: str) -> list[dict]:
    text = strip_comments(text)
    cases: list[dict] = []
    idx = 0
    while True:
        m = re.search(r"\bt!\(", text[idx:])
        if not m:
            break
        open_idx = idx + m.end() - 1
        close_idx = matching_paren(text, open_idx)
        body = text[open_idx + 1 : close_idx]
        idx = close_idx + 1
        parts = split_top_level(body)
        if not parts:
            continue
        case_id = parts[0].strip()
        if not re.fullmatch(r"t_[0-9a-fA-F]+", case_id):
            raise ValueError(f"unexpected case id {case_id!r}")
        args: list[str] = []
        opts: dict = {}
        for part in parts[1:]:
            part = part.strip()
            if part.startswith("@"):
                om = re.match(r"@([a-z_]+)\(", part)
                if not om:
                    raise ValueError(f"bad option {part!r} in {case_id}")
                name = om.group(1)
                inner_open = om.end() - 1
                inner_close = matching_paren(part, inner_open)
                inner = split_top_level(part[inner_open + 1 : inner_close])
                parsed = parse_option(name, inner)
                if parsed is not None:
                    opts[parsed[0]] = parsed[1]
                continue
            literal = unquote(part)
            args.append(literal if literal is not None else part)
        if not args:
            raise ValueError(f"{case_id} has no graph arguments")
        expr = args[0]
        extra = args[1:]
        case = {
            "id": case_id,
            "expr": expr,
            "extra_args": extra,
            "bounds": opts.get("bounds", list(DEFAULTS["bounds"])),
            "size": opts.get("size", list(DEFAULTS["size"])),
            "ssaa": opts.get("ssaa", DEFAULTS["ssaa"]),
            "pen_size": opts.get("pen_size", DEFAULTS["pen_size"]),
            "dilate": opts.get("dilate", DEFAULTS["dilate"]),
            "pad_left": opts.get("pad_left", DEFAULTS["pad_left"]),
            "pad_right": opts.get("pad_right", DEFAULTS["pad_right"]),
            "pad_top": opts.get("pad_top", DEFAULTS["pad_top"]),
            "pad_bottom": opts.get("pad_bottom", DEFAULTS["pad_bottom"]),
        }
        cases.append(case)
    return cases


def default_upstream(root: Path, snaps: list[Path]) -> Path:
    """Pick the snapshot recorded in upstream.lock.json, else the newest snapshot."""
    lock = root / "upstream.lock.json"
    if lock.is_file():
        try:
            commit = json.loads(lock.read_text(encoding="utf-8")).get("commit", "")
        except (OSError, ValueError):
            commit = ""
        if commit:
            candidate = root / "upstream" / f"graphest-{commit[:8]}"
            if candidate in snaps:
                return candidate
    return max(snaps, key=lambda s: s.stat().st_mtime)

def main(argv: list[str] | None = None) -> int:
    root = Path(__file__).resolve().parents[1]
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--upstream", type=Path, default=None, help="upstream checkout (default: latest upstream/graphest-* snapshot)")
    ap.add_argument("--out", type=Path, default=root / "tests" / "data" / "upstream_cases.json")
    args = ap.parse_args(argv)

    upstream = args.upstream
    if upstream is None:
        snaps = sorted((root / "upstream").glob("graphest-*"))
        snaps = [s for s in snaps if (s / "rust" / "tests" / "graph_tests").is_dir()]
        if not snaps:
            print("no upstream snapshot found", file=sys.stderr)
            return 2
        upstream = default_upstream(root, snaps)
    tests_dir = upstream / "rust" / "tests" / "graph_tests"
    ref_dir = tests_dir / "reference"
    cases: list[dict] = []
    for src in sorted(tests_dir.glob("*.rs")):
        for case in parse_cases(src.read_text(encoding="utf-8")):
            case["file"] = src.name
            ref = ref_dir / f"{case['id']}.png"
            case["reference"] = ref.resolve().relative_to(root).as_posix() if ref.is_file() else None
            cases.append(case)
    ids = [c["id"] for c in cases]
    if len(ids) != len(set(ids)):
        dupes = sorted({i for i in ids if ids.count(i) > 1})
        print(f"duplicate case ids: {dupes}", file=sys.stderr)
        return 1
    args.out.parent.mkdir(parents=True, exist_ok=True)
    payload = {
        "upstream": upstream.name,
        "count": len(cases),
        "with_reference": sum(1 for c in cases if c["reference"]),
        "cases": cases,
    }
    args.out.write_text(json.dumps(payload, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    by_file: dict[str, int] = {}
    for c in cases:
        by_file[c["file"]] = by_file.get(c["file"], 0) + 1
    print(f"wrote {args.out} ({payload['count']} cases, {payload['with_reference']} with reference)")
    for name, count in sorted(by_file.items()):
        print(f"  {name}: {count}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
