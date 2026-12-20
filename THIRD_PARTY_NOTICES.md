# Third-party notices

This project is a C++/Web port of the core ideas and relation language of
[unageek/graphest](https://github.com/unageek/graphest) (MIT, Copyright (c) 2020
Masashi Mizuno). The upstream snapshot used is recorded in `upstream.lock.json`.

## Native libraries staged under `third_party/msys2_local/ucrt64`

| Component | Version | License | Source |
|---|---|---|---|
| FLINT (Arb, ARF, MAG, GMP/MPFR wrappers) | 3.6.0-3 | LGPL-2.1-or-later | MSYS2 `mingw-w64-ucrt-x86_64-flint` |
| OpenBLAS | 0.3.34-1 | BSD-3-Clause | MSYS2 `mingw-w64-ucrt-x86_64-openblas` |
| GMP | MSYS2 UCRT64 | LGPL-3.0-or-later | local MSYS2 installation |
| MPFR | MSYS2 UCRT64 | LGPL-2.1-or-later | local MSYS2 installation |
| zlib | MSYS2 UCRT64 | zlib license | local MSYS2 installation |
| GCC runtime (`libgcc_s`, `libstdc++`, `libgfortran`, `libquadmath`) | 16.2.0-6 | GPL-3.0-or-later with GCC Runtime Library Exception | MSYS2 `mingw-w64-ucrt-x86_64-libgcc` / `libgfortran` / `libquadmath` |
| `libgomp` | MSYS2 UCRT64 | GPL-3.0-or-later with GCC Runtime Library Exception | local MSYS2 installation |
| `libwinpthread` | MSYS2 UCRT64 | MIT / BSD-style | local MSYS2 installation |

These components are dynamically linked (or loaded at runtime by the Python
`ctypes` bridge). Their full license texts and package metadata are kept in
`third_party/msys2_local/ucrt64/share/licenses/` (where shipped by the package)
and inside the original `.pkg.tar.zst` archives under `third_party/msys2_pkgs/`.

## Frontend

`web/` is original code written for this project and has no npm/CDN runtime
dependencies. It uses the browser standard Canvas 2D API and system fonts.
