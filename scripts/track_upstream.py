#!/usr/bin/env python3
"""Track the upstream graphest repository and verify this port's pinned commit.

Examples:
  python scripts/track_upstream.py status
  python scripts/track_upstream.py check --proxy http://127.0.0.1:7897
  python scripts/track_upstream.py download --commit <sha> --proxy http://127.0.0.1:7897
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
import urllib.error
import urllib.request
import zipfile
from pathlib import Path
from typing import Any, Dict, Optional, Tuple

ROOT = Path(__file__).resolve().parent.parent
LOCK_PATH = ROOT / "upstream.lock.json"
DEFAULT_REPO = "https://github.com/unageek/graphest.git"
DEFAULT_CODELOAD = "https://codeload.github.com/unageek/graphest/zip/{commit}"


def load_lock() -> Dict[str, Any]:
    data = json.loads(LOCK_PATH.read_text(encoding="utf-8"))
    if not isinstance(data, dict) or not data.get("commit"):
        raise ValueError("upstream.lock.json is missing a commit")
    return data


def local_core_info() -> Dict[str, str]:
    info: Dict[str, str] = {}
    try:
        sys.path.insert(0, str(ROOT))
        from backend import core_bridge  # noqa: PLC0415
        v = core_bridge.version_info()
        info["core_version"] = v.get("version", "")
        info["core_commit"] = v.get("upstream_commit", "")
        info["library"] = v.get("library", "")
    except Exception as exc:  # pragma: no cover - depends on build state
        info["core_error"] = str(exc)
    source = ROOT / "core" / "src" / "api.cpp"
    try:
        text = source.read_text(encoding="utf-8")
        m = re.search(r'kUpstreamCommit\s*=\s*"([0-9a-fA-F]{40})"', text)
        if m:
            info["source_commit"] = m.group(1).lower()
        m = re.search(r'kUpstreamVersion\s*=\s*"([^"]+)"', text)
        if m:
            info["source_upstream_version"] = m.group(1)
    except OSError:
        pass
    return info


def run_git_ls_remote(repo: str, branch: str, proxy: Optional[str], timeout: int = 45) -> str:
    cmd = ["git"]
    if proxy:
        cmd += ["-c", "http.proxy=" + proxy, "-c", "https.proxy=" + proxy]
    cmd += ["ls-remote", repo, "refs/heads/" + branch]
    env = dict(os.environ)
    env.setdefault("GIT_TERMINAL_PROMPT", "0")
    try:
        proc = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout, env=env)
    except FileNotFoundError as exc:
        raise RuntimeError("git executable not found") from exc
    except subprocess.TimeoutExpired as exc:
        raise RuntimeError("git ls-remote timed out after %ss" % timeout) from exc
    if proc.returncode != 0:
        detail = (proc.stderr or proc.stdout or "").strip()
        raise RuntimeError("git ls-remote failed: " + detail)
    for line in proc.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 2 and parts[1] == "refs/heads/" + branch:
            commit = parts[0].strip().lower()
            if re.fullmatch(r"[0-9a-f]{40}", commit):
                return commit
    raise RuntimeError("ref not found: refs/heads/" + branch)


def cmd_status(args: argparse.Namespace) -> int:
    lock = load_lock()
    local = local_core_info()
    expected = lock["commit"].lower()
    core_commit = local.get("core_commit", "") or local.get("source_commit", "")
    payload = {
        "lock_commit": expected,
        "lock_version": lock.get("version"),
        "branch": lock.get("branch"),
        "repository": lock.get("repository"),
        "local": local,
        "core_matches_lock": bool(core_commit) and core_commit == expected,
    }
    if args.json:
        print(json.dumps(payload, ensure_ascii=False, indent=2))
    else:
        print("upstream: %s @ %s (%s)" % (lock.get("repository"), expected, lock.get("version")))
        if core_commit:
            print("core DLL/source commit: %s (%s)" % (core_commit, "MATCH" if core_commit == expected else "MISMATCH"))
        else:
            print("core commit: unavailable")
        if local.get("core_version"):
            print("core version: %s" % local["core_version"])
        if local.get("core_error"):
            print("core load note: %s" % local["core_error"])
    if core_commit and core_commit != expected:
        print("error: core commit differs from upstream.lock.json", file=sys.stderr)
        return 1
    return 0


def cmd_check(args: argparse.Namespace) -> int:
    lock = load_lock()
    repo = args.repo or lock.get("repository") or DEFAULT_REPO
    branch = args.branch or lock.get("branch") or "main"
    proxy = args.proxy or os.environ.get("GRAPHEST_PROXY") or None
    expected = lock["commit"].lower()
    local = local_core_info()
    result: Dict[str, Any] = {
        "lock_commit": expected,
        "lock_version": lock.get("version"),
        "repository": repo,
        "branch": branch,
        "local": local,
        "remote_commit": None,
        "update_available": None,
        "core_matches_lock": bool(local.get("core_commit") or local.get("source_commit")) and (local.get("core_commit") or local.get("source_commit")) == expected,
        "error": None,
    }
    exit_code = 0
    try:
        remote = run_git_ls_remote(repo, branch, proxy)
        result["remote_commit"] = remote
        result["update_available"] = remote != expected
        if remote != expected:
            exit_code = 2
            result["hint"] = "upstream moved: review the new commits, then update core/src/api.cpp and upstream.lock.json"
    except RuntimeError as exc:
        result["error"] = str(exc)
        exit_code = 1
    if not result["core_matches_lock"] and exit_code == 0:
        result["error"] = "local core commit does not match upstream.lock.json"
        exit_code = 1
    if args.json:
        print(json.dumps(result, ensure_ascii=False, indent=2))
    else:
        print("upstream repo: %s (%s)" % (repo, branch))
        print("locked commit: %s" % expected)
        print("remote commit: %s" % (result["remote_commit"] or "unavailable"))
        print("core commit:   %s (%s)" % (local.get("core_commit") or local.get("source_commit") or "unavailable", "MATCH" if result["core_matches_lock"] else "MISMATCH"))
        if result["error"]:
            print("error: " + result["error"], file=sys.stderr)
            if "git ls-remote failed" in result["error"]:
                print("hint: pass --proxy http://127.0.0.1:7897 (or set GRAPHEST_PROXY) if GitHub needs a local proxy", file=sys.stderr)
        elif result["update_available"]:
            print("UPDATE AVAILABLE: remote HEAD differs from the lock file")
        else:
            print("up to date")
    return exit_code


def download_archive(url: str, destination: Path, proxy: Optional[str], timeout: int = 300) -> Tuple[Path, str, int]:
    handlers = []
    if proxy:
        handlers.append(urllib.request.ProxyHandler({"http": proxy, "https": proxy}))
    opener = urllib.request.build_opener(*handlers)
    request = urllib.request.Request(url, headers={"User-Agent": "graphest-tracker/0.1"})
    destination.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=destination.name + ".", suffix=".part", dir=str(destination.parent))
    tmp = Path(tmp_name)
    digest = hashlib.sha256()
    size = 0
    try:
        with os.fdopen(fd, "wb") as out:
            with opener.open(request, timeout=timeout) as resp:
                while True:
                    chunk = resp.read(1024 * 128)
                    if not chunk:
                        break
                    out.write(chunk)
                    digest.update(chunk)
                    size += len(chunk)
        with zipfile.ZipFile(tmp) as zf:
            bad = zf.testzip()
            if bad:
                raise RuntimeError("downloaded archive is corrupt at " + bad)
        os.replace(tmp, destination)
    except Exception:
        try:
            tmp.unlink()
        except OSError:
            pass
        raise
    return destination, digest.hexdigest(), size


def cmd_download(args: argparse.Namespace) -> int:
    lock = load_lock()
    commit = (args.commit or lock["commit"]).lower()
    if not re.fullmatch(r"[0-9a-f]{40}", commit):
        print("error: commit must be a 40-character SHA-1", file=sys.stderr)
        return 1
    proxy = args.proxy or os.environ.get("GRAPHEST_PROXY") or None
    template = args.url_template or DEFAULT_CODELOAD
    url = template.format(commit=commit)
    dest = Path(args.out) if args.out else ROOT / "upstream" / "incoming" / ("graphest-%s.zip" % commit)
    if dest.exists() and not args.force:
        digest = hashlib.sha256(dest.read_bytes()).hexdigest()
        print(json.dumps({"ok": True, "path": str(dest), "sha256": digest, "bytes": dest.stat().st_size, "commit": commit, "cached": True}, indent=2))
        return 0
    try:
        path, digest, size = download_archive(url, dest, proxy, timeout=args.timeout)
    except (urllib.error.URLError, OSError, RuntimeError, zipfile.BadZipFile) as exc:
        print("download failed: " + str(exc), file=sys.stderr)
        return 1
    print(json.dumps({"ok": True, "path": str(path), "sha256": digest, "bytes": size, "commit": commit, "url": url}, indent=2))
    return 0


def main(argv: Optional[list[str]] = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command")

    p_status = sub.add_parser("status", help="show lock/core version information without network access")
    p_status.add_argument("--json", action="store_true")
    p_status.set_defaults(func=cmd_status)

    p_check = sub.add_parser("check", help="compare the lock file with upstream git HEAD (and local core)")
    p_check.add_argument("--repo", default=None)
    p_check.add_argument("--branch", default=None)
    p_check.add_argument("--proxy", default=None, help="HTTP(S) proxy URL for git, e.g. http://127.0.0.1:7897")
    p_check.add_argument("--json", action="store_true")
    p_check.set_defaults(func=cmd_check)

    p_dl = sub.add_parser("download", help="download and verify the codeload archive for a commit")
    p_dl.add_argument("--commit", default=None)
    p_dl.add_argument("--url-template", default=None, help="URL template containing {commit}; default codeload.github.com")
    p_dl.add_argument("--proxy", default=None)
    p_dl.add_argument("--out", default=None)
    p_dl.add_argument("--force", action="store_true")
    p_dl.add_argument("--timeout", type=int, default=300)
    p_dl.set_defaults(func=cmd_download)

    args = parser.parse_args(argv)
    if not getattr(args, "func", None):
        parser.print_help()
        return 2
    return args.func(args)


if __name__ == "__main__":
    raise SystemExit(main())
