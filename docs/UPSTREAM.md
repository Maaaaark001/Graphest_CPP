# 上游跟踪与更新

## 当前锁定版本

| 项目 | 值 |
|---|---|
| 上游仓库 | https://github.com/unageek/graphest.git |
| 分支 | `main` |
| 上游 commit | `4e55c288f2b5146403f4eede221bc3711b5c7077` |
| 上游版本 | `2.7.0` |
| 本地快照 | `upstream/4e55c28.zip` (7,288,764 bytes, sha256 `4572a72a690279666a4630df88fee97d3b6f1d2c665a9f88cf2979b9aa48f3df`) |
| 本移植版本 | `0.6.0` |
| 锁文件 | `upstream.lock.json` |
| 内核常量 | `core/src/api.cpp` 中的 `kUpstreamCommit`/`kUpstreamVersion` |
| 运行时接口 | `GET /api/health` 返回 `upstream`（短哈希）及 `upstream_commit`/`upstream_version` |

## 上游模块与本项目对应关系

| 上游 Rust (`rust/src/`) | 本项目 (`core/src/` + 其他) | 说明 |
|---|---|---|
| `relation.rs`, `parse.rs`, `visit.rs` | `expr.hpp`, `parser.cpp` | 关系语言、Unicode 运算符、隐式乘法、上游完整函数表与别名、复数归一化（`exp(i r)`、`Re/Im/Conj` 展开）、隐式/显式/参数/极坐标归一化、`t=E(x,y)` 消元与自由参数范围推断、hash-cons。 |
| `interval_set.rs`, `arb_interval_set_ops.rs`, `arb.rs` | `arb_util.hpp`, `eval.cpp` | 本项目没有逐行移植 interval-set/静态项缓存，而是用 AST 区间求值 + 定义域标记 + Acb 复数求值 + 求值缓存 + 四叉树细分；这是可靠性和性能差异的主要来源。 |
| `graph/implicit.rs`, `graph/explicit.rs` | `render.cpp` (`ImplicitRenderer`) | 四叉树可靠分类 + 中心/四角采样 + IVT + 自适应二次细分；显式关系共用隐式路径并带极点快速判定；多线程按水平条带拆分；自由 `t/m/n` 通过采样/整数枚举合并掩码。 |
| `graph/parametric.rs`, `block.rs`, `param_range.rs` | `render.cpp` (`ParametricRenderer`) | 与上游一致的 `(m, n, t)` 块细分：先整数参数 `m`→`n` 再实数 `t`，整数细分点用 `subdivision_point`（四舍五入、远离零），宽度为 1 的整数区间丢弃，单像素且谓词确定时整块标 True；自由整数参数 `m/n` 的整数域由关系的比较合取项推断（`param_range.rs` 的完整周期性分析仍未移植；无界整数参数使用有限窗口 ±12/24 枚举并剪枝）。 |
| CLI / PNG 输出 / 图像合成 | `api.cpp`, `render.cpp`, `main.cpp` | C ABI + RGBA-alpha PNG（透明底、alpha 覆盖率）+ 统计 JSON。 |
| Electron 前端 (`src/`, `fonts/`) | `web/` + `backend/server.py` | 零构建 Web UI + 本地 Python HTTP 服务器，无 Electron/WebView/npm 依赖；含预览范围面板与导出对话框。 |
| 示例与文档 | `backend/examples.json`, `tests/data/examples_md.json`, `scripts/extract_examples_md.py`, `docs/`, `README.md` | 26 个可渲染示例；上游 Examples.md 全量 48 条回归快照；API/架构/限制说明；`start.bat`/`start.sh` 一键启动。 |

本项目保留了上游的 MIT 许可证与归属声明，详见 `LICENSE`、`THIRD_PARTY_NOTICES.md`。

有意保留的差异（上游 Rust 行为之外的实现选择，例如用 FLINT/Arb 代替 inari、用横向条带流代替 Leaflet 瓦片）记录在 [`docs/DIVERGENCES.md`](DIVERGENCES.md)；前端功能逐项对照见 [`docs/FRONTEND_PARITY.md`](FRONTEND_PARITY.md)。

## 与上游 Rust 渲染器的像素对等（parity）

`scripts/parity.py` 用上游 `rust/tests/graph_tests/*.rs` 的 312 个用例（表达式 + 参数 + 参考 PNG）逐个渲染本项目的 PNG 并逐像素比较：

```bash
python scripts/parity.py                      # 全量
python scripts/parity.py --file pad --diff-dir build/parity_diff
python scripts/parity.py --id t_159a7516... --diff-dir build/parity_diff
```

最近一次全量结果（2027-01-01，`4e55c28` v2.7.0 参考图）：312 个用例全部渲染成功，33 个逐像素一致，0 失败，平均像素匹配 99.348%（旧 282 用例均值 99.357%，高于 2.5.0 基线 99.345%；新增 30 用例均值 99.267%）。分类：`constant` 3/3、`dilate` 7/7、`pen_size` 4/4、`pad` 4/4、`ssaa` 6/8 完全一致；`examples` 97.25%、`explicit` 99.73%、`functions` 99.65%、`implicit` 96.01%、`parametric` 99.67%、`polar` 99.77%。

本轮同步上游 2.7.0 并继续优化：

- 功能同步：Hurwitz ζ（`zeta(s,a)`/`ζ(s,a)`）、`√(...)` 强制括号函数别名、多分支 `if`、`EllipticFInc` 别名、复数 Jacobi 椭圆函数与 Jacobi 周期推断、复数特殊函数（Gamma/Beta/erf/erfc/Fresnel/Ei/li/Si/Ci/Shi/Chi/PolyGamma/ζ/Li/Lambert W 多分支等）、部分复数特殊函数区间包络修复，以及移除 undecided 像素。
- 求值与性能：对 FLINT `acb` 特殊函数在非点球上宽度爆炸的问题改用中心点值 + 一/二阶 Taylor 线性化包络（Gamma/logGamma/Beta/PolyGamma/不完全椭圆积分）；复数 Jacobi 增加参数缓存、半周期变换修正与 Taylor 包络（`|sn(x+i y,1/2+i√3/2)|=1` 99.98%/2s）；二参数 `Li` 用快速点值（Euler–Maclaurin Hurwitz ζ + 常数缓存）与实单调端点；实 `Π(x,4,3/10)` 按 `n` 分段单调 + 单侧垂直渐近线填充（74% 超时 → 99.84%/2s）；参数化无界整数参数采用有限窗口并剪枝（Γ/logΓ/li/Π/F 等从超时降到 0.1–5s）；显式关系补充一阶单侧渐近线的像素填充。
- 前端与测试：`web/editor.js` 支持 `√` 词法/Alt+2/高亮、多分支 `if` 与 `zeta/ζ` 元数；`tests/data/examples_md.json` 用新 `Examples.md` 刷新（48 条，`√(` 语法）；`scripts/check_functions.py` 适配上游多别名 `.def([...])` 与 `recip_of_unary/binary`，102/102 上游可调用定义均可解析；34 个 Python 测试与 2107 项编辑器 JS 断言通过。
- 剩余差异：参数/隐式密集曲线的像素级栅格化差（`Ci` 96.73%、`li` 96.12% 等细线偏移）、少量复杂隐式关系 10 s 预算（`x/cos(x)+...`、`Re ζ` 零点图）、`param_range.rs` 完整周期/准周期分析与上游 f64 精度语义、TS 渲染器的少量语法着色/化简细节，以及前端 10 项差距（见 `docs/FRONTEND_PARITY.md`）。

## 跟踪命令

使用系统 Python（>=3.9，本机 `python` 即可）；无需额外 pip 包。

```bash
# 离线状态：锁文件、内核 DLL 内的 upstream commit、core 源码常量是否一致
python scripts/track_upstream.py status

# 联网检查远端 main 是否移动（退出码 0=一致，2=有更新，1=错误/本地不一致）
python scripts/track_upstream.py check --proxy http://127.0.0.1:7897
# 或设置 GRAPHEST_PROXY 环境变量后直接 check

# 下载指定 commit 的 codeload 归档（校验 zip 完整性并输出 sha256）
python scripts/track_upstream.py download --commit <40位sha> --proxy http://127.0.0.1:7897
```

说明：

- `check` 通过 `git ls-remote <repo> refs/heads/main` 查询远端 HEAD；若 GitHub 直连 TLS 失败，请用 `--proxy` 或 `GRAPHEST_PROXY` 指向本机代理。当前环境曾遇到 MSYS2 git schannel 握手失败，脚本会明确报错并返回 1，不会误报“已更新”。
- `status` 不访问网络；它同时检查 `backend/core_bridge.py` 加载 DLL 返回的 `upstream_commit` 和 `core/src/api.cpp` 中的 `kUpstreamCommit`。
- `download` 默认从 `https://codeload.github.com/unageek/graphest/zip/{commit}` 下载到 `upstream/incoming/`；可用 `--url-template` 指向镜像（模板需含 `{commit}`）。已存在的目标文件默认复用，`--force` 强制重新下载。
- 只有 `check` 需要网络；日常构建、测试和运行完全离线。

## 滚动更新流程

1. 运行 `check`。若返回 2，记录远端 commit；用 `download --commit <sha>` 取得归档并校验 sha256。
2. 解压新归档到 `upstream/graphest-<sha>/`，对比 `relation/parse/visit/interval_set/arb_interval_set_ops/graph` 与 `Examples.md` 的变更（`git diff` 或上游 release notes）。
3. 按变更类型移植：
   - 关系语法/函数：更新 `core/src/parser.cpp` 函数表和 `eval.cpp`；上游 `Examples.md` 更新后运行 `python scripts/extract_examples_md.py` 刷新 `tests/data/examples_md.json` 并补测试用例。当前已知未移植：Tupper interval-set/静态项缓存；非负常数上的弱除法（weak decoration）、Lerch 超越函数与 Rh 函数、上游 TS 渲染器的 `JacobiDerivative`/`JacobiEpsilon` 语法着色与 `reduce_fraction_terms` 化简、前端 `Precision` 边界精度/刻度标签格式化与 `relations.ts` 的内联视口居中；`param_range.rs` 的周期/准周期分析（自由整数参数 `m/n` 只做比较项区间推断）；不完全椭圆积分 `Π(n, m, φ)` 在 `n > 1` 时未使用上游的 `elliptic_pi_reduced`/`elliptic_pi_decomposed` 分解；`interval_set_ops/root.rs` 的区间系数多项式根（Bernstein 定位 + 分支）与 `gcd` 的区间扩展；`Li` 在 s ≤ 0 或 x > 1 的上游分解；上游 f64 区间（inari）精度语义（大 x 处的显式判定）。
   - 可靠算法/定义域/采样策略：更新 `render.cpp`、`eval.cpp`、`arb_util.hpp`；重点回归 `y = sqrt(x)`、`y = log(x)`、`y = 1/x`、`y = tan(x)`、`r = 1 + cos(theta)`、`x = t - sin(t) && y = 1 - cos(t)`、`y = if(x < 0, x^2, sin(3x))`。
   - 前端体验/示例：同步 `web/`、`backend/examples.json`。
4. 更新 `core/src/api.cpp` 的 `kUpstreamCommit` 与 `kUpstreamVersion`，重建内核。
5. 更新 `upstream.lock.json`（commit/version/archive/sha256/recorded_at）和 `docs/UPSTREAM.md` 的版本表。
6. 运行 `bash scripts/test.sh`、可选的 Playwright UI 冒烟测试，以及 `python scripts/track_upstream.py status`；确认 `/api/health` 返回新的 upstream 字段。
7. 在提交信息与 README 变更记录中注明上游 commit、移植范围和已知差异。

## 版本记录

| 日期 | 上游 commit | 上游版本 | 本移植版本 | 备注 |
|---|---|---|---|---|
| 2027-01-01 | `4e55c28` | 2.7.0 | 0.6.0 | 同步上游 v2.7.0（Hurwitz ζ、`√(...)`、多分支 `if`、复数 Jacobi/特殊函数、Lambert W 多分支、移除 undecided 像素等）；优化特殊函数区间包络、复数 Jacobi、实/复 Li、实 Π 与参数渲染，示例回归刷新；全量 312 用例全部渲染成功、33 逐像素一致、0 失败、平均 99.348%（旧 282 均值 99.357%），34 Python 测试 + 2107 JS 断言通过。 |
| 2026-12-27 | `f4bab6d` | 2.5.0 | 0.5.0 | `root(...)` 区间系数加速：判别式在系数区间上恒负的盒子直接返回空集（该族每个多项式只有一个实根，`k ≥ 2` 不存在），`root([x,-3,0,1],1)∨root([x,-3,0,1],2)` 49.7%→99.8%；剩余未细分格子只受 8 s 预算限制。全量 282 用例 34 逐像素一致、平均 99.345%、0 失败。 |
| 2026-12-27 | `f4bab6d` | 2.5.0 | 0.5.0 | 菜单访问键与触控缩放对齐上游：F10 打开/关闭「文件」菜单并归还焦点，Alt+F/G/W/H 打开对应菜单（文本输入框内的 Alt+字母仍为符号快捷键，`MenuBar.tsx:239,342-347`）；画布支持双指触控捏合按整级缩放（以两指中点为中心，`bindCanvas`）；解析错误时输入框带「按 Enter 查看错误详情」提示（消息本身仍实时显示）；`tests/ui_nav.py` 覆盖捏合与菜单访问键，`tests/ui_editor.py` 覆盖错误提示。33 个 Python 测试 + 2099 项编辑器 JS 断言 + 四个 Playwright UI 检查通过。 |
| 2026-12-27 | `f4bab6d` | 2.5.0 | 0.5.0 | 主题与颜色对话框对齐上游：界面默认跟随系统 `prefers-color-scheme`，手动切换后才持久化；新增「图形 > 颜色…」对话框（`#colors-modal`，背景与坐标轴/网格颜色，色板 + CSS 颜色文本），颜色存入文档 `background`/`foreground`，预览与默认导出（`graphColorMap`）共用；导出背景新增「文档配色」并设为默认；`tests/ui_nav.py` 覆盖颜色对话框与系统主题。33 个 Python 测试 + 2099 项编辑器 JS 断言 + 四个 Playwright UI 检查通过。 |
| 2026-12-27 | `f4bab6d` | 2.5.0 | 0.5.0 | 归一化与 Alt 符号输入对齐上游：每条归一化规则循环执行到不再匹配（`normalize.ts:20-44`），文档解析时对关系做归一化（`asin(x)` → `sin⁻¹(x)`，含上游 `.graphest` 文件）；新增 Alt/Shift+Alt 符号快捷键（`RelationInput.tsx:552-554,600-660`，按 `e.code` 映射希腊字母/大写/标点，主输入框与行内编辑器均生效），输入框下方加提示行；`tests/ui_editor.py` 覆盖快捷键，`tests/ui_document.py` 覆盖载入归一化。33 个 Python 测试 + 2099 项编辑器 JS 断言 + 四个 Playwright UI 检查通过。 |
| 2026-12-27 | `f4bab6d` | 2.5.0 | 0.5.0 | 缩放模型对齐上游：视图改为「中心 + 整数缩放级别」（1 坐标单位 = 2^level CSS 像素），级别钳制在 `MIN_ZOOM_LEVEL`/`MAX_ZOOM_LEVEL` 且受 `maxCoordinate` 限制；滚轮/按钮/键盘按整级缩放（Shift+按钮 3 级，Home 回到原点与级别 6），级别显示在状态栏，按钮到限时禁用；新增「窗口 > 转到…」对话框（`parseGoTo` 逐字段报错、`maxCoordinate` 范围校验、Enter 应用、Tab 陷阱、关闭后焦点回到菜单按钮）；新增 `tests/ui_nav.py`。33 个 Python 测试 + 2095 项编辑器 JS 断言 + 四个 Playwright UI 检查通过。 |
| 2026-12-27 | `f4bab6d` | 2.5.0 | 0.5.0 | 缩放模型对齐上游：视图改为「中心 + 整数缩放级别」（1 个坐标单位 = `2^level` CSS 像素，`constants.ts`），级别限制在 `MIN_ZOOM_LEVEL`..`MAX_ZOOM_LEVEL` 与 `maxCoordinate` 之内；滚轮/按钮（Shift 为 3 级）/键盘/Home 按整级移动，状态栏显示缩放级别，到边界时缩放按钮禁用；新增 窗口 > 转到… 对话框（`parseGoTo` 逐字段报错、Enter 应用、Tab 焦点循环、关闭后焦点回到菜单按钮）。 |
| 2026-12-27 | `f4bab6d` | 2.5.0 | 0.5.0 | 导出对话框对齐上游：`#ex-timeout` 每块超时（100..600000 ms，默认 60000，持久化）校验后作为 `timeout_ms` 发送；`#ex-alpha` 在线性光空间中合成各关系笔画（`compositeLinear`，对应 `correctAlpha`）；`#export-messages` 列出每条可见关系的状态（等待/渲染中/完成/部分结果/失败），失败时保留对话框并可重试；`#ex-filename` 持久化导出文件名并替换非法字符；`#ex-ssaa` 文案改为 无/2×2/3×3/4×4。新增 `tests/ui_nav.py`（离散缩放级别、Shift+按钮 3 级、Home、Go To 对话框校验）与 `tests/ui_export.py`。33 个 Python 测试 + 2099 项编辑器 JS 断言 + 5 个 Playwright UI 测试通过。 |
| 2026-12-27 | `f4bab6d` | 2.5.0 | 0.5.0 | 主/细网格独立开关与刻度标签：拆分 `showGrid` 为 `showMajorGrid`/`showMinorGrid`，工具栏新增「细网格」按钮（`#btn-grid-minor`，`aria-pressed`），画布键盘 `G` 主网格 / `M` 细网格 / `A` 坐标轴；细分网格按上游 1-2-5 间隔规则取 `suggestGridIntervals` 最小 20px 步长、虚线 1:1 并跳过主网格线；隐藏网格线时刻度仍可见；刻度标签改为精确小数（`fmtTick`，1e5/1e-4 指数阈值、U+2212 负号）；导出对话框新增「细分网格」复选框，文档快照持久化 `showMajorGrid`/`showMinorGrid`（旧 `showGrid` 回退为两者）。33 个 Python 测试 + 2095 项编辑器 JS 断言 + Playwright UI 冒烟通过。 |
| 2026-12-27 | `f4bab6d` | 2.5.0 | 0.5.0 | 菜单栏与文档生命周期：`#menubar`（文件/图形/窗口/帮助）共享 `COMMANDS` 命令表，快捷键 Ctrl+N/O/S/Shift+S、Ctrl+1/2/3、Ctrl+.、Ctrl+,、F11，渲染中「终止绘图」为 `aria-disabled`；设置对话框（Ctrl+,）校验 CPU/内存/并行度并持久化到 `localStorage`，驱动 `previewThreads`/`exportConcurrency`/`renderConcurrency`；文档按上游 `.graphest` 结构读写（background/center/foreground/graphs/version/zoomLevel），标题显示文件名与未保存圆点，新建/打开前确认丢弃未保存修改，另存为走文件名对话框；对话框打开时聚焦首控件、Tab 循环、Esc 归还焦点。33 个 Python 测试 + 2095 项编辑器 JS 断言 + Playwright UI 冒烟通过。 |
| 2026-12-27 | `f4bab6d` | 2.5.0 | 0.5.0 | 多图行内控件对齐上游：行可拖把手或 Alt+↑/↓ 重排（`state.relations` 顺序即绘制 z 序）；颜色支持 alpha（`#rgb/#rgba/#rrggbb/#rrggbbaa`、`rgb()/rgba()`，色板 + 不透明度滑块；改色只用缓存的 mask 重新着色，不重新渲染）；线宽改为 0–1000 数字输入，屏幕预览按上游规则钳到 3px、导出用真实值；行内编辑解析失败时保留输入并高亮。33 个 Python 测试 + 2095 项编辑器 JS 断言 + Playwright UI 冒烟通过。 |
| 2026-12-27 | `f4bab6d` | 2.5.0 | 0.5.0 | 修复预览发虚：条带帧先 `clearRect` 再绘制（`drawImage` 是 source-over，透明像素不会擦掉放大后的 1/4 预览光晕）；预览改按设备像素分辨率渲染（上限 8 MP），mask 尺寸取自流帧的 `W/H`，高 DPI 下 1:1 显示。2× 屏上线宽从 6–8 设备像素降到 1–3。 |
| 2026-12-27 | `f4bab6d` | 2.5.0 | 0.5.0 | `Li(s,x)` 非正整数阶改为有理式 + 紧致 double 区间算术，画出 x > 1 的分支（`Li(-1,x)` 99.71%→99.90%）；全量 282 用例 33 逐像素一致、平均 99.129%。 |
| 2026-12-27 | `f4bab6d` | 2.5.0 | 0.5.0 | 渐进式渲染：新增 `POST /api/render-stream`（NDJSON/chunked），先输出 1/4 分辨率预览帧，再按最多 8 条横向带输出全分辨率帧（参数/自由参数关系输出一帧全图），前端 `renderRelation`/`readRenderStream`/`paintRenderFrame` 随到随画；横向带与 `/api/render` 结果逐像素一致（测试覆盖）。新增 `docs/DIVERGENCES.md` 记录有意保留的差异（FLINT/Arb 替代 inari、`root()` 区间牛顿、条带流替代 Leaflet 瓦片等）。33 个 Python 测试 + Playwright UI 冒烟通过。 |
| 2026-12-27 | `f4bab6d` | 2.5.0 | 0.5.0 | 特函数区间包络收紧：`ψ(x)`/`ψ(2,x)` 用分支单调性端点包络、`Li_s(x)`（s>0）单调端点包络、`Γ(a,x)` 取消非正整数 `a` 的提前退出；`root(...)` 改为系数精确性判定 + 二次判别式判空 + 区间牛顿/符号二分定位。282/282 渲染成功、33 逐像素一致、0 失败，平均 99.125%。 |
| 2026-12-27 | `f4bab6d` | 2.5.0 | 0.5.0 | 像素对等推进：修复 `pad_top`/`pad_bottom` 方向（`pad.rs` 4/4 完全一致）；解析器接受自由整数参数 `m`/`n` 并按 `block.rs` 的 `(m,n,t)` 细分渲染；`Π(2, x)` 的 `acb_elliptic_pi` 在 `n > 1` 时无界递归导致栈溢出，改为 DLMF 19.6.5 的 `Π(n,m) = K(m) − Π(m/n,m)`。282 个上游参考图中 282 个渲染成功、30 个逐像素一致、0 失败，平均 96.356%。 |
| 2026-12-26 | `f4bab6d` | 2.5.0 | 0.5.0 | 同步上游 `f4bab6d`：新增 12 个逆 Jacobi 椭圆函数 `cd⁻¹ cn⁻¹ dn⁻¹ sc⁻¹ sd⁻¹ sn⁻¹` 与倒数形式 `dc⁻¹ nc⁻¹ nd⁻¹ cs⁻¹ ds⁻¹ ns⁻¹`（`Def::binary_of_recip`，解析期改写为 `pq⁻¹(1/x, m)`），定义域谓词与单调性来自上游 `arb_interval_set_ops/jacobi.rs`，数值结果与上游单测参考值一致；同时合入上游 2.5.0 全部内容。 |
| 2026-12-26 | `33a261e9...` | 2.5.0 | 0.4.0 | 同步上游 2.5.0：新增逆正则化不完全伽马 `Q⁻¹/P⁻¹`、逆不完全贝塔 `I⁻¹`、双参数 `W(b, x)`、`E(φ,m)`/`F(φ,m)`/`Γ(a,x)` 重载、完整 11 个 Jacobi 椭圆函数（arc-length 振幅 + 定义域校验）、`ψ`/`erfi`；Unicode 上标指数 `x²`/`x⁻¹`、`∞`、`π/γ/ψ/Γ` 等别名与隐式乘法；全部 48 条上游 Examples.md 回归通过。 |
| 2026-12-20 | `03e878aa...` | 2.3.1 | 0.3.0 | 上游 Examples.md 48 条全量回归（全部解析、96×96 无超时）、上游函数表/重载/别名与复数 Acb 求值、自由参数 ∃t/m/n（复数参数方程归一化、整数格点枚举、t 显式消元/采样）、自适应像素细分预算、行内表达式编辑与重新勾选立即渲染、网格/坐标轴开关修复、超时部分结果提示、一键启动脚本、服务端 keep-alive/超时日志静默与请求体排空、30 个 Python 测试 + 扩展 UI 冒烟测试。 |
| 2026-12-20 | `03e878aa...` | 2.3.1 | 0.2.0 | 多线程渲染（1..32）、导出对话框（尺寸/范围/SSAA/线程/背景/网格轴）、预览范围面板、删除修复、客户端断开静默、极坐标半平面守卫、定义域/区间边界修复、25 个 Python 测试 + 扩展 UI 冒烟测试。 |
