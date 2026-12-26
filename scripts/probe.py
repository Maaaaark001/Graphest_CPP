"""Probe the interval evaluator directly through graphest_core.dll.

Usage:  python scripts/probe.py "expr" xlo xhi [ylo yhi]
        python scripts/probe.py --x "expr" x0 x1 step      (sweep x)
"""
import ctypes, os, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CORE = os.path.join(ROOT, "build", "core")
os.add_dll_directory(CORE)
_lib = ctypes.CDLL(os.path.join(CORE, "graphest_core.dll"))
_lib.gp_eval_probe.argtypes = [ctypes.c_char_p, ctypes.c_int,
                               ctypes.c_double, ctypes.c_double,
                               ctypes.c_double, ctypes.c_double,
                               ctypes.POINTER(ctypes.c_int),
                               ctypes.POINTER(ctypes.c_double),
                               ctypes.POINTER(ctypes.c_double)]
_lib.gp_eval_probe.restype = None


def probe(expr, xlo=None, xhi=None, ylo=None, yhi=None):
    mask = 0
    if xlo is not None:
        mask |= 1
    if ylo is not None:
        mask |= 2
    d = ctypes.c_int(0)
    lo = ctypes.c_double(0.0)
    hi = ctypes.c_double(0.0)
    _lib.gp_eval_probe(expr.encode("utf-8"), mask,
                       float(xlo or 0.0), float(xhi if xhi is not None else (xlo or 0.0)),
                       float(ylo or 0.0), float(yhi if yhi is not None else (ylo or 0.0)),
                       ctypes.byref(d), ctypes.byref(lo), ctypes.byref(hi))
    return d.value, lo.value, hi.value


def main(argv):
    if len(argv) < 1:
        print(__doc__)
        return 2
    if argv[0] == "--x":
        expr, x0, x1, step = argv[1], float(argv[2]), float(argv[3]), float(argv[4])
        x = x0
        while x <= x1 + 1e-12:
            d, lo, hi = probe(expr, x - step / 2, x + step / 2)
            print("x=%12.6g def=%d [%.10g, %.10g]" % (x, d, lo, hi))
            x += step
        return 0
    expr = argv[0]
    xlo = float(argv[1]) if len(argv) > 1 else None
    xhi = float(argv[2]) if len(argv) > 2 else None
    ylo = float(argv[3]) if len(argv) > 3 else None
    yhi = float(argv[4]) if len(argv) > 4 else None
    d, lo, hi = probe(expr, xlo, xhi, ylo, yhi)
    print("def=%d [%.17g, %.17g]" % (d, lo, hi))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
