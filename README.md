# Graphest C++ / Web 移植版

将 [unageek/graphest](https://github.com/unageek/graphest)（GraFEQ 的 Rust 开源实现）的可靠二维作图内核迁移到 **C++20**，并用 **Python 本地服务器 + 原生 Web 前端** 替代 Electron/WebView。

![桌面端亮色主题](docs/screenshots/desktop-light.png)

| 桌面端（暗色） | 移动端（390px） |
|---|---|
| ![暗色](docs/screenshots/desktop-dark.png) | ![移动端](docs/screenshots/mobile-light.png) |

## 特性

- **可靠作图**：区间算术（FLINT/Arb 80-bit 精度）+ 四叉树区域分类 + 逐像素细分 + 3×3 采样 + 区间中值定理（IVT）。只把被证明的像素标为真/假，不确定像素以 alpha=105 明确暴露（蓝色半透明），不猜测。
- **关系类型**：`y = f(x)`、`x = f(y)`、任意隐式 `F(x,y) = 0` / 不等式 / 逻辑组合、极坐标 `r, theta`（自动展开为两个 Cartesian 分支）、参数方程 `x = f(t) && y = g(t)` 及极坐标参数方程。
- **解析器**：UTF-8、隐式乘法、链式比较、`if`、`rankedMin/rankedMax`、`list/[]`、Unicode 数学运算符与 `π θ √ ≤ ≥ ≠ − × ÷` 等；函数覆盖代数、三角/反三角、双曲、指数/对数、取整/符号/取模、Bessel/Airy/椭圆积分/LambertW/Fresnel/Si/Ci 等（约 100+ 个，见 `parser.cpp` 函数表）。
- **前端**：零构建、零 npm 依赖、无 CDN；亮/暗主题、关系列表（颜色、线宽、显隐、删除）、实时解析校验、120ms 防抖渲染、平移/滚轮缩放/重置、网格与坐标轴、文档 JSON 保存/打开、localStorage、PNG 导出、移动端抽屉布局。
- **本地后端**：Python 标准库 `http.server` + `ctypes`，无第三方 Python 依赖；默认仅监听 `127.0.0.1`。
- **可跟踪上游**：`upstream.lock.json` + `scripts/track_upstream.py`（status/check/download）；`/api/health` 暴露 upstream commit/version。
- **体积**：Web + Python 后端 + C++ 源码合计约 300 KB；运行时总计约 73 MB，主要是 OpenBLAS 42 MB、FLINT 20 MB，替代 Electron/WebView 运行时。

## 快速开始

### 环境要求

- Windows + MSYS2 UCRT64：gcc/g++ 16、CMake ≥ 3.20、Ninja（已在本机验证）；
- Python ≥ 3.9（本机 PATH 上的 `python` 3.11 已验证）；
- 运行时和头文件已放在 `third_party/msys2_local/ucrt64/`，构建时还会用到 `C:/msys64/ucrt64` 的基础库（GMP/MPFR/zlib 等），见 `third_party/README.md`。

### 构建 C++ 内核

在 MSYS2 UCRT64 shell（或 Git Bash 中确保 `cmake`/`ninja`/`g++` 在 PATH）执行：

```bash
cmake -S core -B build/core -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER_LAUNCHER=ccache
cmake --build build/core
# 或直接： bash scripts/build_core.sh
```

产物：

- `build/core/graphest_core.dll`（约 335 KB，C ABI 共享库）；
- `build/core/graphest-core.exe`（约 81 KB，调试/冒烟 CLI）；
- 同目录自动复制所需运行时 DLL（`libflint-24.dll`、`libopenblas.dll`、`libgfortran-5.dll`、`libquadmath-0.dll`、`libgmp-10.dll`、`libmpfr-6.dll`、`libstdc++-6.dll`、`zlib1.dll`、`libgomp-1.dll`、`libgcc_s_seh-1.dll`、`libwinpthread-1.dll`），因此 Python 可直接加载。

### 启动应用

```bash
python run.py --port 8000
# 可选：自动打开浏览器 / 换端口 / 监听地址
python run.py --port 8000 --open
python run.py --host 127.0.0.1 --port 0
```

浏览器访问 <http://127.0.0.1:8000/>。启动时会打印内核版本、上游 commit 和加载的 DLL 路径。若 DLL 未构建，服务器会给出明确错误并退出。

### 测试

```bash
bash scripts/test.sh
# 等价于：
node --check web/app.js
PYTHONIOENCODING=utf-8 python -m unittest discover -s tests -v
```

当前测试：**22 个**（后端 API/静态托管/路径穿越/ctypes 桥 18 个 + CLI 4 个），全部通过，约 1 秒。

可选的真实浏览器交互测试（需要系统 Python 3.13 + Playwright + Edge；本机已验证）：

```bash
# 先启动 python run.py --port 8765
/c/Users/Administrator/AppData/Local/Programs/Python/Python313/python.exe tests/ui_smoke.py http://127.0.0.1:8765/
```

该脚本验证：默认关系渲染、非法输入校验、回车添加、示例下拉、缩放重渲染、主题切换、JSON 保存、PNG 导出，以及无控制台/网络错误。另用 Playwright + axe 在 1440×900 与 390×844 下验证 **0 个 axe 违规**（截图见 `docs/screenshots/`）。

## 目录结构

```text
core/                 C++20 内核（C ABI + CLI）
  include/graphest_core.h
  src/{api,parser,eval,render,main}.cpp, expr.hpp, arb_util.hpp
backend/              Python 本地服务器与 ctypes 桥
  core_bridge.py, server.py, examples.json, __init__.py
web/                  原生 HTML/CSS/JS 前端（零构建）
  index.html, styles.css, app.js, favicon.svg, tests/mock_server.py
tests/                unittest 测试 + 可选 Playwright UI 冒烟测试
scripts/              build_core.sh, test.sh, track_upstream.py
docs/                 ARCHITECTURE.md, UPSTREAM.md, screenshots/
third_party/          FLINT/OpenBLAS/GCC 运行时与头文件（本地暂存）
upstream/             上游快照与归档（开发参考）
upstream.lock.json    上游版本锁定与校验信息
run.py                启动入口
```

## HTTP API

| 方法 | 路径 | 请求 | 响应 |
|---|---|---|---|
| GET | `/api/health` | — | `{ok:true, core:"graphest_core", version, upstream:"03e878aa", upstream_commit, upstream_version, library, python}`；核心不可用时 503 JSON。 |
| GET | `/api/examples` | — | `{ok:true, examples:[{name, relation}]}`（22 个示例）。 |
| POST | `/api/parse` | `{"relation":"y = sin(x)"}` | 成功：`{ok:true, type:"explicit_x"|"explicit_y"|"implicit"|"parametric", ast, normalized, vars:[...]}`；语法错误也返回 **HTTP 200**：`{ok:false, error:{message, start, end}}`（供前端高亮范围）。非法 JSON 返回 400。 |
| POST | `/api/render` | `{"relation":"y = sin(x)", "bounds":[xmin,xmax,ymin,ymax], "width":800, "height":600, "ssaa":1, "timeout_ms":2000}` | 成功：`image/png`，透明底 RGBA（alpha=0 假 / 255 真 / 105 不确定）；错误：400/500 JSON `{ok:false, error:{message,...}}`。 |

`/api/render` 响应附带诊断头：`X-Graphest-Type`、`X-Graphest-Complete`、`X-Graphest-Timed-Out`、`X-Graphest-Time-Ms`、`X-Graphest-Pixels-True`、`X-Graphest-Pixels-Uncertain`。

限制：`width/height` 为 1..4096，`ssaa` 为 1..4，`timeout_ms` 为 1..60000，`bounds` 必须为有限数且 `xmin<xmax, ymin<ymax`，关系字符串最长 8192 字符，请求体最大 128 KB。

## 性能与可靠性实测

在 512×512、视口 `[-10,10]×[-10,10]`、`ssaa=1` 下（本机 release 构建）：

| 关系 | 类型 | 耗时 | 完成 | 备注 |
|---|---|---|---|---|
| `y = sin(x)` | explicit_x | ~20 ms | 是 | |
| `x^2 + y^2 = 1` | implicit | ~5 ms | 是 | |
| `sin(x) = cos(y)` | implicit | ~244 ms | 是 | |
| `y = 1/x` | explicit_x | ~79 ms | 否 | 极点列/边界少量 uncertain |
| `y = tan(x)` | explicit_x | ~169 ms | 否 | 每个极点所在像素列保守标为 uncertain |
| `y = sqrt(x)` | explicit_x | ~6 ms | 是 | |
| `y = log(x)` | explicit_x | ~113 ms | 否 | 边界/曲线少量 uncertain |
| `r = 1 + cos(theta)` | implicit | ~427 ms | 否 | 极坐标展开，少量 uncertain |
| 参数圆 / 利萨如 | parametric | ~2 ms | 是 | |
| `\|x\| + \|y\| = 1` | implicit | ~3 ms | 是 | |

以上为单次独立渲染的 CLI 数据；Web 端并发渲染由后端信号量限制（≤4 个同时），前端超时 3000 ms。更高分辨率、复杂极坐标或特殊函数（如 `BesselJ`）会更慢，可增大 `timeout_ms` 并接受蓝色 uncertain 区域或超时返回的保守结果。

## 支持范围与已知限制

- **不做完整 Tupper interval-set / 静态项缓存**：使用 AST 区间求值 + 四叉树细分，代码量小、易于移植，但在病态振荡/极坐标/特殊函数上比上游 Rust 实现慢，且可能留下更多 uncertain 像素。
- **不确定像素是诚实结果**：`alpha=105` 表示区间算术和有限细分未能证明真/假，不代表错误。可用更高分辨率、调整视图或增大超时改善；`MAX_DEPTH=9`、每像素 `96` 节点预算限制了最坏耗时。
- **极点/倾斜边界**：`y = tan(x)` 等极点所在列通常整列保守标为 uncertain（约每个极点 1 像素列）；`sqrt/log` 曲线附近也可能有少量 uncertain。
- **自由参数**：隐式关系中的 `t/m/n` 自由参数尚未实现（解析报错）；参数方程与极坐标参数方程可用。
- **复数**：仅支持实值关系；解析器/函数表包含特殊函数，但 `BesselJ` 等特殊函数渲染很慢（未放入示例），属于实验性支持。
- **平台**：当前只在 Windows MSYS2 UCRT64 构建验证；`CMakeLists.txt` 中 `C:/msys64/ucrt64` 路径为 Windows 专用，Linux/macOS 需调整库路径并自行构建 `libgraphest_core.so/.dylib`。
- **安全**：本地工具，无认证/限流；默认绑定 `127.0.0.1`。若改为 `0.0.0.0` 请自行加访问控制。
- **PNG 输出**：透明底 alpha 遮罩；前端按关系颜色重新着色，因此后端不输出彩色曲线。

## 上游跟踪

上游快照锁定在 `upstream.lock.json`（commit `03e878aa176f141c90af264ba5a3a6a70ce6ff47`，上游版本 `2.3.1`）。

```bash
python scripts/track_upstream.py status
python scripts/track_upstream.py check --proxy http://127.0.0.1:7897
```

`check` 退出码：0=远端与锁一致且内核 commit 匹配，2=上游有新提交，1=网络/本地不一致。GitHub 直连可能需要本机代理（当前 MSYS2 git 的 schannel 直连握手曾失败），脚本会明确报错而不误报。详细更新流程与上游模块映射见 [docs/UPSTREAM.md](docs/UPSTREAM.md)。

## 文档与许可

- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)：内核算法、域处理、API 与前端渲染管线。
- [docs/UPSTREAM.md](docs/UPSTREAM.md)：上游模块映射、滚动更新流程。
- [web/README.md](web/README.md)：前端交互与开发细节。
- `LICENSE`：MIT（保留上游 Masashi Mizuno 版权声明）。
- `THIRD_PARTY_NOTICES.md`：FLINT/OpenBLAS/GMP/MPFR/zlib/GCC 运行时等第三方组件声明。
