# Graphest C++ / Web 移植版

**中文** | [English](README.en.md)

将 [unageek/graphest](https://github.com/unageek/graphest)（GraFEQ 的 Rust 开源实现）的可靠二维作图内核迁移到 **C++20**，并用 **Python 本地服务器 + 原生 Web 前端** 替代 Electron/WebView。

![桌面端亮色主题](docs/screenshots/desktop-light.png)

| 桌面端（暗色） | 移动端（390px） |
|---|---|
| ![暗色](docs/screenshots/desktop-dark.png) | ![移动端](docs/screenshots/mobile-light.png) |

[导出对话框截图](docs/screenshots/export-dialog.png)（尺寸、范围、SSAA、线程、背景、网格/坐标轴）。

## 特性

- **可靠作图**：区间算术（FLINT/Arb 80-bit 精度）+ 四叉树区域分类 + 逐像素细分 + 采样 + 区间中值定理（IVT）。只把被证明的像素标为真/假，不确定像素以 alpha=105 明确暴露（蓝色半透明），不猜测。隐式渲染按水平条带、参数渲染按 t 分块支持 1..32 线程；便宜关系会对少量未决边界像素自动做一次更高预算的二次细分。
- **关系类型**：`y = f(x)`、`x = f(y)`、任意隐式 `F(x,y) = 0` / 不等式 / 逻辑组合、极坐标 `r, theta`（带半平面守卫的 4 分支展开，避免 atan2 支割线不确定带）、参数方程 `x = f(t) && y = g(t)` 及极坐标参数方程；支持复数表达式与 `Re/Im/arg/~/i`、复数特殊函数；支持上游语义的自由参数 ∃t∈ℝ、∃m,n∈ℤ（`x + i y = exp(i t)` 自动转参数圆；`m/n` 枚举推断整数域；`t = E(x,y)` 精确消元）。
- **解析器**：UTF-8、隐式乘法、链式比较、`if`、`rankedMin/rankedMax`、`list/[]`、Unicode 数学运算符与 `π θ √ ≤ ≥ ≠ − × ÷` 等；函数覆盖上游文档全部函数名及常用别名（代数、三角/反三角、双曲、指数/对数、取整/符号/取模、Gamma/Beta/不完全 Gamma/Beta、Bessel/Airy/椭圆积分/LambertW/Fresnel/Si/Ci/Ei/li/Li/En 等），并做复数 AST 归一化（`exp(i r)`、`Re/Im/Conj` 展开）。
- **域与边界**：`sqrt/log/反三角/双曲` 的定义域端点按区间端点并集处理；`1/x`、`tan/cot/sec/csc` 的极点列保守标为 uncertain；网格微移避免 `y=0`、`x=0`、斜率 ±1 等曲线落在像素边界造成整行/列不确定；结构相同比较短路（`A=A`、`A=|A|`）与 hash-cons + 求值缓存显著加速复杂例子。
- **前端**：零构建、零 npm 依赖、无 CDN；亮/暗主题、关系列表（颜色、线宽、显隐、删除、点击表达式行内重编辑）、勾选显隐立即渲染、实时解析校验、120ms 防抖渲染、平移/滚轮缩放/重置、可编辑预览范围面板、真正可开关的网格与坐标轴、文档 JSON 保存/打开、localStorage、带细节设置的 PNG 导出对话框（尺寸、视口范围、SSAA、线程数、背景、网格/轴）、超时部分结果提示、移动端抽屉布局。
- **本地后端**：Python 标准库 `http.server` + `ctypes`，无第三方 Python 依赖；默认仅监听 `127.0.0.1`；`run.py` 自动切换到系统 Python 3.13（如可用）。
- **可跟踪上游**：`upstream.lock.json` + `scripts/track_upstream.py`（status/check/download）；`/api/health` 暴露 upstream commit/version、Python 版本和并发配置。
- **体积**：Web + Python 后端 + C++ 源码合计约 350 KB；运行时总计约 75 MB，主要是 OpenBLAS 42 MB、FLINT 20 MB，替代 Electron/WebView 运行时。

## 快速开始

### 一键启动

- Windows：双击 `start.bat`（或在终端运行 `start.bat`）。脚本会在缺少 `build/core/graphest_core.dll` 时尝试用 MSYS2 UCRT64 自动构建，优先选用系统 Python 3.13，然后启动服务器并打开浏览器。
- MSYS2 / Git Bash / POSIX：运行 `bash start.sh`（或 `./start.sh`）。
- 可传额外参数（如 `start.bat --port 8000`）；自动化场景可设环境变量 `GRAPHEST_NO_OPEN=1` 跳过打开浏览器。

### 环境要求

- Windows + MSYS2 UCRT64：gcc/g++ 16、CMake ≥ 3.20、Ninja（已在本机验证）；
- Python ≥ 3.9（推荐系统 Python 3.13；`run.py` 检测到 PATH 上的 `python` 不是 3.13 且系统 Python313 存在时会自动 re-exec 切换）；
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

- `build/core/graphest_core.dll`（约 513 KB，C ABI 共享库）；
- `build/core/graphest-core.exe`（约 83 KB，调试/冒烟 CLI）；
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

当前测试：**33 个**（后端 API/静态托管/路径穿越/ctypes 桥/多线程/SSAA/客户端断开静默/作图质量回归/超时部分 PNG/服务端超时日志静默/Examples.md 全量 48 条回归/自由参数与复数/上游函数名覆盖 26 个 + CLI 4 个），全部通过，约 13 秒。`tests/data/examples_md.json` 是上游 `Examples.md` 的 48 条提取快照，可用 `python scripts/extract_examples_md.py` 在上游更新后重新生成。

可选的真实浏览器交互测试（需要系统 Python 3.13 + Playwright + Edge；本机已验证）：

```bash
# 先启动 python run.py --port 8765
/c/Users/Administrator/AppData/Local/Programs/Python/Python313/python.exe tests/ui_smoke.py http://127.0.0.1:8765/
python.exe tests/ui_editor.py http://127.0.0.1:8765/
python.exe tests/ui_document.py http://127.0.0.1:8765/
python.exe tests/ui_nav.py http://127.0.0.1:8765/
```

该脚本验证：默认关系渲染、网格/坐标轴开关确实改变画布、非法输入校验、回车添加、重新勾选显隐立即渲染、点击表达式行内编辑（Enter 提交 / Esc 取消）、示例下拉、删除关系、预览范围应用/重置、缩放重渲染、主题切换、JSON 保存、导出对话框（自定义 640×480、SSAA=2、多线程并校验 POST 请求体与 PNG 下载），以及无控制台/网络错误。`tests/ui_editor.py` 覆盖行内编辑（装饰、错误高亮、Alt 符号），`tests/ui_document.py` 覆盖菜单栏/设置/文档生命周期，`tests/ui_nav.py` 覆盖缩放级别、Home 与「转到」对话框。另用 Playwright + axe 在 1440×900 与 390×844 下验证 **0 个 axe 违规**（截图见 `docs/screenshots/`）。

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
scripts/              build_core.sh, test.sh, track_upstream.py, extract_examples_md.py
tests/data/           examples_md.json（上游 Examples.md 全量回归快照）
docs/                 ARCHITECTURE.md, UPSTREAM.md, screenshots/
third_party/          FLINT/OpenBLAS/GCC 运行时与头文件（本地暂存）
upstream/             上游快照与归档（开发参考）
upstream.lock.json    上游版本锁定与校验信息
run.py                启动入口
start.bat / start.sh  一键启动脚本
```

## HTTP API

| 方法 | 路径 | 请求 | 响应 |
|---|---|---|---|
| GET | `/api/health` | — | `{ok:true, core:"graphest_core", version, upstream:"03e878aa", upstream_commit, upstream_version, library, python, cpu_count, max_threads}`；核心不可用时 503 JSON。 |
| GET | `/api/examples` | — | `{ok:true, examples:[{name, relation}]}`（26 个示例，含复数/自由参数/欧拉公式）。 |
| POST | `/api/parse` | `{"relation":"y = sin(x)"}` | 成功：`{ok:true, type:"explicit_x"|"explicit_y"|"implicit"|"parametric", ast, normalized, vars:[...]}`；语法错误也返回 **HTTP 200**：`{ok:false, error:{message, start, end}}`（供前端高亮范围）。非法 JSON 返回 400。 |
| POST | `/api/render` | `{"relation":"y = sin(x)", "bounds":[xmin,xmax,ymin,ymax], "width":800, "height":600, "ssaa":1, "threads":1, "timeout_ms":2000}` | 成功：`image/png`，透明底 RGBA（alpha=0 假 / 255 真 / 105 不确定）；`ssaa>1` 时输出为平均覆盖率 alpha（含中间值）。错误：400/500 JSON `{ok:false, error:{message,...}}`。 |
| POST | `/api/render-stream` | 同 `/api/render` | 成功：`application/x-ndjson`（chunked），逐行 JSON：`{"type":"frame","kind":"preview"|"band"|"full","x","y","w","h","W","H","png":<base64>,"stats":{...}}`，最后一行 `{"type":"done","stats":{...},"complete","timed_out","relation_type"}`。前端渐进式渲染使用：先输出一张 1/4 分辨率预览帧，再按最多 8 条横向带输出全分辨率帧（参数/自由参数关系输出一帧全图）；各带与 `/api/render` 结果逐像素一致。流开始前的错误仍为 400 JSON，流内错误为 `{"type":"error","message":...}`。 |

`/api/render` 响应附带诊断头：`X-Graphest-Type`、`X-Graphest-Complete`、`X-Graphest-Timed-Out`、`X-Graphest-Time-Ms`、`X-Graphest-Pixels-True`、`X-Graphest-Pixels-Uncertain`、`X-Graphest-Threads`。超时也返回 HTTP 200 的部分 PNG（`X-Graphest-Timed-Out: 1`），前端据此在关系行显示「部分结果（计算超时）」。

限制：`width/height` 为 1..4096，`ssaa` 为 1..4，`threads` 为 1..32（默认 1；前端预览用 min(4, hardwareConcurrency)，导出上限为 min(8, hardwareConcurrency)），`timeout_ms` 为 1..60000（前端预览 12000、客户端超时 18000；导出 60000、客户端超时 65000），`bounds` 必须为有限数且 `xmin<xmax, ymin<ymax`，关系字符串最长 8192 字符，请求体最大 128 KB。客户端主动取消连接或空闲 keep-alive 超时时服务器静默处理，不打印 WinError 10053 / `Request timed out` 堆栈；未知 POST 路径会先排空请求体以保持连接同步。

## 性能与可靠性实测

在 512×512、视口 `[-10,10]×[-10,10]`、`ssaa=1` 下（本机 4 核 release 构建，单次独立渲染；含 PNG 编码）：

| 关系 | 类型 | 1 线程 | 4 线程 | 完成 | 备注 |
|---|---|---|---|---|---|
| `y = sin(x)` | explicit_x | ~15 ms | ~9 ms | 是 | |
| `x^2 + y^2 = 25` | implicit | ~25 ms | ~14 ms | 是 | |
| `sin(x) = cos(y)` | implicit | ~140 ms | ~48 ms | 是 | |
| `y = 1/x` | explicit_x | ~20 ms | ~11 ms | 否 | 极点所在整列 512 像素保守 uncertain |
| `y = tan(x)` | explicit_x | ~106 ms | ~39 ms | 否 | 每个极点所在像素列保守标为 uncertain（6 列） |
| `y = sqrt(x)` | explicit_x | ~7 ms | ~9 ms | 否 | 仅 1 个 uncertain 像素 |
| `y = log(x)` | explicit_x | ~11 ms | ~9 ms | 是 | 边界修复后完整 |
| `r = 1 + cos(theta)` | implicit | ~60 ms | ~38 ms | 否 | 极坐标展开，仅 1 个 uncertain 像素 |
| `theta = pi/2` | implicit | ~44 ms | ~18 ms | 是 | |
| `x = cos(t) && y = sin(t)` | parametric | ~1 ms | ~3 ms | 是 | 多线程对小图有固定开销 |
| `\|x\| + \|y\| = 1` | implicit | ~4 ms | ~3 ms | 是 | |
| `y = sin(x^2)` | explicit_x | ~84 ms | ~48 ms | 是 | |
| `y = Re(exp(i x))` | explicit_x | ~15 ms | ~11 ms | 是 | 复数归一化后按实数曲线渲染 |
| `x + i y = exp(i t)` | parametric | ~1 ms | ~3 ms | 是 | 自动转换为 `x=cos(t), y=sin(t)` |

以上为单次独立渲染的 CLI/桥接数据；Web 端预览并发渲染由后端信号量限制（≤4 个同时），预览渲染超时 12000 ms（客户端 18000 ms），超时返回部分结果并标记为「部分结果（计算超时）」。导出对话框可单独设置分辨率、视口、SSAA 和线程数（超时 60000 ms / 客户端 65000 ms）。更高分辨率、复杂极坐标或特殊函数（如 `BesselJ`）会更慢，可增大 `timeout_ms` 并接受蓝色 uncertain 区域或超时返回的保守结果。

## 支持范围与已知限制

- **不做完整 Tupper interval-set / 静态项缓存**：使用 AST 区间求值 + hash-cons/求值缓存 + 四叉树细分，代码量小、易于移植，但在病态振荡/极坐标/特殊函数上比上游 Rust 实现慢，且可能留下更多 uncertain 像素。
- **不确定像素是诚实结果**：`alpha=105` 表示区间算术和有限细分未能证明真/假，不代表错误。可用更高分辨率、调整视图或增大超时改善；`MAX_DEPTH=12`、每像素基础预算 `32` 节点，便宜关系（首轮耗时小于超时的 5% 且不超过 100 ms）会对未决像素做一次最多 `256` 节点、短时限的二次细分。
- **极点/边界**：`1/x`、`tan/cot/sec/csc` 的极点所在像素列可能整列保守标为 uncertain（例如 512 高图中每个极点约 1 列，即 512 像素）；`sqrt/log/asin/acos/acosh/atanh` 已改为端点并集求值，曲线附近通常只剩 0–几个 uncertain 像素，但 `atanh` 靠近 ±1 仍可能较多。
- **自由参数**：隐式关系支持 ∃t∈ℝ、∃m,n∈ℤ。`x=f(t) ∧ y=g(t)`（含 `x + i y = exp(i t)` 归一化后的形式）走精确参数渲染；`t = E(x,y)` 做精确代入消元；其余含自由 `t` 的隐式关系在推断范围/周期上做 64 点采样并合并（是保守近似而非完整符号投影）。`m/n` 整数参数根据谓词约束与坐标耦合推断有限区间（上限 ±64）后逐整数枚举渲染；参数方程中的自由 `m/n` 仍不支持（会报错）。
- **SSAA 与统计**：`ssaa>1` 时后端先按高分辨率渲染再降采样，输出 alpha 为覆盖率平均值（可能出现 0–255 中间值）；诊断头中的像素统计仍为高分辨率渲染阶段的计数。
- **复数**：支持复数算术、`Re/Im/arg/Conj/~/i`、复数特殊函数（经 FLINT Acb），`exp(i r)` 与线性 `Re/Im/Conj` 会归一化为实表达式；少数未显式实现的复数特殊函数返回保守区间（uncertain）而不是失败。`BesselJ` 等特殊函数渲染较慢（未放入默认示例）。
- **平台**：当前只在 Windows MSYS2 UCRT64 构建验证；`CMakeLists.txt` 中 `C:/msys64/ucrt64` 路径为 Windows 专用，Linux/macOS 需调整库路径并自行构建 `libgraphest_core.so/.dylib`。
- **并发**：多线程仅对隐式计算和参数 t 分块有效；显式 `y=f(x)` 渲染本身很快，线程数增加收益有限。线程数上限 32，实际超过 CPU 核数的部分不会加速。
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

- [docs/KERNEL_PRINCIPLES_ZH.md](docs/KERNEL_PRINCIPLES_ZH.md)：内核原理报告（为什么 Graphest 能可信地绘图）。
- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)：内核算法、域处理、API 与前端渲染管线。
- [docs/UPSTREAM.md](docs/UPSTREAM.md)：上游模块映射、滚动更新流程。
- [web/README.md](web/README.md)：前端交互与开发细节。
- `LICENSE`：MIT（保留上游 Masashi Mizuno 版权声明）。
- `THIRD_PARTY_NOTICES.md`：FLINT/OpenBLAS/GMP/MPFR/zlib/GCC 运行时等第三方组件声明。
