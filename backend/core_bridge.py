"""ctypes bridge to the C++ graphest core shared library."""

from __future__ import annotations

import ctypes
import json
import math
import os
import sys
import threading
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple


class CoreBridgeError(RuntimeError):
    """Base error raised by the native core bridge."""


class CoreParseError(CoreBridgeError):
    """A relation could not be parsed by the native core."""

    def __init__(self, message: str, start: int = 0, end: int = 0) -> None:
        super().__init__(message)
        self.message = message
        self.start = int(start or 0)
        self.end = int(end or 0)


class GPResult(ctypes.Structure):
    _fields_ = [
        ("ok", ctypes.c_int),
        ("err_start", ctypes.c_int),
        ("err_end", ctypes.c_int),
        ("err_message", ctypes.c_void_p),
        ("payload", ctypes.c_void_p),
    ]


_DLL_DIR_HANDLES: List[Any] = []
_LOAD_LOCK = threading.Lock()
_LIB: Optional[ctypes.CDLL] = None
# FLINT/Arb operations on separate objects are thread-safe here; limit the number
# of simultaneous native renders so a burst of browser requests cannot
# oversubscribe the CPU.
_CORE_SEMAPHORE = threading.Semaphore(max(1, min(4, os.cpu_count() or 2)))
_DLL_PATH: Optional[Path] = None


def _repo_root() -> Path:
    return Path(__file__).resolve().parent.parent


def find_core_library(explicit: Optional[str] = None) -> Path:
    """Locate the native shared library, honoring an explicit path/env override."""
    candidates: List[Path] = []
    if explicit:
        candidates.append(Path(explicit))
    env_path = os.environ.get("GRAPHEST_CORE_DLL")
    if env_path:
        candidates.append(Path(env_path))
    root = _repo_root()
    names = ["graphest_core.dll", "libgraphest_core.so", "graphest_core.so", "libgraphest_core.dylib"]
    for sub in ("build/core", "core/build", "build/Release", "build"):
        for name in names:
            candidates.append(root / sub / name)
    for candidate in candidates:
        try:
            if candidate.is_file():
                return candidate.resolve()
        except OSError:
            continue
    searched = "\n  ".join(str(c) for c in candidates)
    raise CoreBridgeError(
        "graphest core shared library not found. Build it with CMake first "
        "or set GRAPHEST_CORE_DLL. Searched:\n  " + searched
    )


def _add_dll_directory(directory: Path) -> None:
    if sys.platform != "win32":
        return
    # Both mechanisms are used: add_dll_directory is the documented API, and
    # PATH covers older loaders / transitive dependencies.
    try:
        _DLL_DIR_HANDLES.append(os.add_dll_directory(str(directory)))
    except (AttributeError, OSError):
        pass
    current = os.environ.get("PATH", "")
    parts = current.split(os.pathsep) if current else []
    if str(directory) not in parts:
        os.environ["PATH"] = str(directory) + (os.pathsep + current if current else "")


def _load_library() -> ctypes.CDLL:
    global _LIB, _DLL_PATH
    with _LOAD_LOCK:
        if _LIB is not None:
            return _LIB
        path = find_core_library()
        _add_dll_directory(path.parent)
        lib = ctypes.CDLL(str(path))

        lib.gp_parse.argtypes = [ctypes.c_char_p]
        lib.gp_parse.restype = GPResult
        lib.gp_render_png.argtypes = [
            ctypes.c_char_p,
            ctypes.c_double, ctypes.c_double, ctypes.c_double, ctypes.c_double,
            ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
            ctypes.c_char_p, ctypes.c_char_p,
            ctypes.POINTER(ctypes.POINTER(ctypes.c_ubyte)),
            ctypes.POINTER(ctypes.c_size_t),
        ]
        lib.gp_render_png.restype = GPResult
        lib.gp_render_png_ex.argtypes = [
            ctypes.c_char_p,
            ctypes.c_double, ctypes.c_double, ctypes.c_double, ctypes.c_double,
            ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
            ctypes.c_char_p, ctypes.c_char_p,
            ctypes.POINTER(ctypes.POINTER(ctypes.c_ubyte)),
            ctypes.POINTER(ctypes.c_size_t),
        ]
        lib.gp_render_png_ex.restype = GPResult
        lib.gp_render_png_v2.argtypes = [
            ctypes.c_char_p,
            ctypes.c_double, ctypes.c_double, ctypes.c_double, ctypes.c_double,
            ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
            ctypes.c_char_p, ctypes.c_char_p,
            ctypes.c_double, ctypes.c_char_p,
            ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
            ctypes.c_int, ctypes.c_int,
            ctypes.POINTER(ctypes.POINTER(ctypes.c_ubyte)),
            ctypes.POINTER(ctypes.c_size_t),
        ]
        lib.gp_render_png_v2.restype = GPResult
        lib.gp_free.argtypes = [ctypes.c_void_p]
        lib.gp_free.restype = None
        lib.gp_free_png.argtypes = [ctypes.c_void_p]
        lib.gp_free_png.restype = None
        lib.gp_version.argtypes = []
        lib.gp_version.restype = ctypes.c_char_p
        lib.gp_upstream_commit.argtypes = []
        lib.gp_upstream_commit.restype = ctypes.c_char_p
        lib.gp_upstream_version.argtypes = []
        lib.gp_upstream_version.restype = ctypes.c_char_p

        _LIB = lib
        _DLL_PATH = path
        return lib


def _as_bytes(value: Any, name: str) -> bytes:
    if not isinstance(value, str):
        raise CoreBridgeError(name + " must be a string")
    if len(value) > 8192:
        raise CoreBridgeError(name + " is too long (max 8192 characters)")
    return value.encode("utf-8")


def _read_c_string(ptr: Optional[int]) -> str:
    if not ptr:
        return ""
    try:
        return ctypes.string_at(ptr).decode("utf-8", errors="replace")
    except Exception:
        return ""


def _free_result(lib: ctypes.CDLL, result: GPResult) -> None:
    if result.payload:
        lib.gp_free(ctypes.c_void_p(result.payload))
    if result.err_message:
        lib.gp_free(ctypes.c_void_p(result.err_message))


def version_info() -> Dict[str, Any]:
    lib = _load_library()
    version = (lib.gp_version() or b"").decode("utf-8", errors="replace")
    commit = (lib.gp_upstream_commit() or b"").decode("utf-8", errors="replace")
    upstream_version = (lib.gp_upstream_version() or b"").decode("utf-8", errors="replace")
    return {"version": version, "upstream_commit": commit, "upstream_version": upstream_version, "library": str(_DLL_PATH)}


def parse(relation: str) -> Dict[str, Any]:
    """Parse a relation and return the core JSON payload (ok/type/ast/...)."""
    data = _as_bytes(relation, "relation")
    lib = _load_library()
    with _CORE_SEMAPHORE:
        result = lib.gp_parse(data)
        try:
            if not result.ok:
                raise CoreParseError(_read_c_string(result.err_message), result.err_start, result.err_end)
            raw = _read_c_string(result.payload)
        finally:
            _free_result(lib, result)
    try:
        parsed = json.loads(raw)
    except json.JSONDecodeError as exc:
        raise CoreBridgeError("native core returned invalid JSON: " + str(exc)) from exc
    if not isinstance(parsed, dict):
        raise CoreBridgeError("native core returned an unexpected payload")
    return parsed


def _finite_number(value: Any, name: str) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise CoreBridgeError(name + " must be a number")
    number = float(value)
    if not math.isfinite(number):
        raise CoreBridgeError(name + " must be finite")
    return number


def _integer(value: Any, name: str, low: int, high: int) -> int:
    if isinstance(value, bool) or not isinstance(value, int):
        raise CoreBridgeError(name + " must be an integer")
    if value < low or value > high:
        raise CoreBridgeError("%s must be between %d and %d" % (name, low, high))
    return value


def render_png(
    relation: str,
    bounds: Tuple[float, float, float, float],
    width: int,
    height: int,
    ssaa: int = 1,
    timeout_ms: int = 2000,
    threads: int = 1,
    *,
    pen_size: float = 1.0,
    dilate: str = "1",
    pad_bottom: int = 0,
    pad_left: int = 0,
    pad_right: int = 0,
    pad_top: int = 0,
    gray_alpha: bool = False,
    mem_limit_mb: int = 1024,
    background: Optional[str] = "transparent",
    foreground: Optional[str] = None,
) -> Tuple[bytes, Dict[str, Any]]:
    """Render a relation with the upstream graph pipeline.

    width/height are the inner plot size; the output is that plus the four
    paddings. background="transparent" (the web canvas default) yields an RGBA
    alpha mask, background="#rrggbb" a custom ternary palette, background=None
    the upstream black/blue/white palette, and gray_alpha=True the upstream
    16-bit LumaA image.
    """
    data = _as_bytes(relation, "relation")
    if not isinstance(bounds, (list, tuple)) or len(bounds) != 4:
        raise CoreBridgeError("bounds must be [xmin, xmax, ymin, ymax]")
    xmin, xmax, ymin, ymax = (_finite_number(v, "bounds") for v in bounds)
    if not (xmin < xmax and ymin < ymax):
        raise CoreBridgeError("invalid bounds: require xmin < xmax and ymin < ymax")
    width = _integer(width, "width", 1, 4096)
    height = _integer(height, "height", 1, 4096)
    ssaa = _integer(ssaa, "ssaa", 1, 64)
    threads = _integer(threads, "threads", 1, 32)
    timeout_ms = _integer(timeout_ms, "timeout_ms", 1, 60000)
    if isinstance(pen_size, bool) or not isinstance(pen_size, (int, float)):
        raise CoreBridgeError("pen_size must be a number")
    if not (0.0 < float(pen_size) <= 1024.0):
        raise CoreBridgeError("pen_size must be in (0, 1024]")
    if not isinstance(dilate, str):
        raise CoreBridgeError("dilate must be a string")
    for name, value in (("pad_bottom", pad_bottom), ("pad_left", pad_left),
                        ("pad_right", pad_right), ("pad_top", pad_top)):
        _integer(value, name, 0, 4096)
    mem_limit_mb = _integer(mem_limit_mb, "mem_limit_mb", 0, 65536)
    for name, value in (("background", background), ("foreground", foreground)):
        if value is not None and not isinstance(value, str):
            raise CoreBridgeError(name + " must be a string or null")
    lib = _load_library()
    png_ptr = ctypes.POINTER(ctypes.c_ubyte)()
    png_len = ctypes.c_size_t(0)
    bg_b = background.encode("utf-8") if background is not None else None
    fg_b = foreground.encode("utf-8") if foreground is not None else None
    dilate_b = dilate.encode("utf-8")
    with _CORE_SEMAPHORE:
        result = lib.gp_render_png_v2(
            data, xmin, xmax, ymin, ymax, width, height, ssaa, threads, timeout_ms,
            bg_b, fg_b, float(pen_size), dilate_b,
            pad_bottom, pad_left, pad_right, pad_top,
            1 if gray_alpha else 0, mem_limit_mb,
            ctypes.byref(png_ptr), ctypes.byref(png_len),
        )
        try:
            if not result.ok:
                raise CoreParseError(_read_c_string(result.err_message), result.err_start, result.err_end)
            raw_stats = _read_c_string(result.payload)
            if not png_ptr or png_len.value == 0:
                raise CoreBridgeError("native core returned an empty image")
            png_bytes = ctypes.string_at(png_ptr, png_len.value)
        finally:
            if png_ptr:
                lib.gp_free_png(ctypes.cast(png_ptr, ctypes.c_void_p))
            _free_result(lib, result)
    try:
        stats = json.loads(raw_stats) if raw_stats else {}
    except json.JSONDecodeError:
        stats = {}
    if not isinstance(stats, dict):
        stats = {}
    return png_bytes, stats


def dll_path() -> Optional[str]:
    try:
        return str(_load_library() and _DLL_PATH)
    except CoreBridgeError:
        return None
