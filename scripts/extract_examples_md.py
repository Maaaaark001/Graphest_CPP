#!/usr/bin/env python3
"""Extract all relation blocks from upstream Examples.md into tests/data JSON."""
from __future__ import annotations
import json, re, sys
from pathlib import Path
ROOT = Path(__file__).resolve().parent.parent
src = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / 'upstream' / 'graphest-main' / 'Examples.md'
out_path = Path(sys.argv[2]) if len(sys.argv) > 2 else ROOT / 'tests' / 'data' / 'examples_md.json'
lines = src.read_text(encoding='utf-8').splitlines()
items = []
section = ''
title = ''
i = 0
while i < len(lines):
    line = lines[i]
    m = re.match(r'^(#{2,4})\s+(.*)', line)
    if m:
        section = m.group(2).strip()
    m = re.search(r'📄\s*([^`]+?)(?:\s+🐌.*)?$', line)
    if m:
        title = m.group(1).strip().replace('.gqs', '')
    m = re.match(r'^[ \t]*```', line)
    if m:
        j = i + 1; body = []
        while j < len(lines) and not re.match(r'^[ \t]*```', lines[j]):
            body.append(lines[j]); j += 1
        text = '\n'.join(body).strip()
        if text:
            items.append({'name': title or section or ('Example %d' % (len(items)+1)), 'section': section, 'relation': text})
            title = ''
        i = j + 1; continue
    i += 1
out_path.parent.mkdir(parents=True, exist_ok=True)
out_path.write_text(json.dumps({'source': 'upstream/graphest-main/Examples.md', 'count': len(items), 'items': items}, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
print('extracted', len(items), '->', out_path)