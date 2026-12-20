# Third-party runtime libraries (MSYS2 UCRT64)

`msys2_local/ucrt64/` is a trimmed local copy of the FLINT/OpenBLAS runtime and
development files used by `core/CMakeLists.txt`, so the project builds without
upgrading the system MSYS2 installation.

## Staged packages

Downloaded from the MSYS2 `mingw/ucrt64` repository (aliyun mirror or the official
mirror) and unpacked into `msys2_local/ucrt64`:

- `mingw-w64-ucrt-x86_64-flint-3.6.0-3-any.pkg.tar.zst` (FLINT 3.6.0, LGPL-2.1-or-later)
- `mingw-w64-ucrt-x86_64-openblas-0.3.34-1-any.pkg.tar.zst` (OpenBLAS 0.3.34, BSD-3-Clause)
- `mingw-w64-ucrt-x86_64-libgfortran-16.2.0-6-any.pkg.tar.zst`
- `mingw-w64-ucrt-x86_64-libquadmath-16.2.0-6-any.pkg.tar.zst`
- `mingw-w64-ucrt-x86_64-libgcc-16.2.0-6-any.pkg.tar.zst`

The `.pkg.tar.zst` archives are kept in `../msys2_pkgs/` (ignored by git).
Additional runtime DLLs (`libstdc++-6.dll`, `zlib1.dll`, `libgmp-10.dll`,
`libmpfr-6.dll`, `libgomp-1.dll`, `libwinpthread-1.dll`) were copied from the
local MSYS2 UCRT64 installation so `build/core` is self-contained for the Python
`ctypes` bridge. GMP and MPFR are LGPL-3.0-or-later / LGPL-2.1-or-later; zlib is
zlib-licensed. See `share/licenses/` inside the unpacked packages for full texts.

Large static archives (`libopenblas.a`, `libgfortran.a`) are intentionally not
kept; the build links against the import libraries (`*.dll.a`) and the runtime DLLs.

## Rebuilding with the vendored files

```bash
cmake -S core -B build/core -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/core
```

The build also needs the normal MSYS2 UCRT64 toolchain and base libraries
(gcc/g++ 16, cmake, ninja, zlib, GMP, MPFR) under `C:/msys64/ucrt64`.
