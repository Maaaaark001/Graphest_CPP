# Graphest Web 前端

零构建、零依赖（无 CDN / 无 npm / 无外部字体）的原生 HTML + CSS + JavaScript 前端，
由 Python 本地服务器同源托管，供 graphest 绘图后端（`graphest-cpp`）调用。

## 文件

- `index.html` — 页面结构：顶部工具栏、左侧关系栏（输入 / 示例 / 视图范围 / 列表）、中间画布、底部状态栏、导出对话框。
- `styles.css` — 全部样式；亮/暗主题通过 `:root[data-theme='…']` 上的 CSS 变量切换（暗色画布为深色）。
- `app.js` — 全部交互逻辑（API 层、解析校验、渲染管线、视图交互、导出、文档存取）。
- `tests/mock_server.py` — 联调用 mock 后端（静态托管 + 四个端点 + 真实透明 RGBA PNG）。
- `tests/interactive-test.html` — 同源 iframe 交互冒烟测试（删除/添加/导出/视图范围/显隐），Edge headless 可跑。

## 本地运行

推荐从项目根目录启动带后端的服务器：

```bash
python run.py --port 8000
# 浏览器打开 http://127.0.0.1:8000/
# 或从项目根目录双击 start.bat / 运行 bash start.sh（自动启动并打开浏览器）
```

仅看静态界面时也可 `python -m http.server 8000 --directory web`（没有 `/api/*` 会显示未连接）。
页面通过同源相对路径请求以下接口（由 backend/server.py 提供）：

| 方法 | 路径 | 说明 |
|------|------|------|
| GET  | `/api/health`    | 健康检查；结果显示在状态栏右侧 |
| GET  | `/api/examples`  | 示例列表；失败时回退到内置示例 |
| POST | `/api/parse`     | 输入时实时校验；错误显示消息 + 高亮范围 |
| POST | `/api/render`    | 返回透明底 RGBA PNG（alpha = 覆盖率） |

`/api/render` 请求体：`{relation, bounds:[xmin,xmax,ymin,ymax], width, height, ssaa, threads, timeout_ms}`；
width/height 1..4096，ssaa 1..4，threads 1..32（前端预览用 min(4, hardwareConcurrency)，导出对话框可调 1..min(8, hardwareConcurrency)）。
前端把 PNG 的 alpha 通道当作遮罩，用每条关系自己的颜色着色后叠加；视图变化后旧结果直接丢弃，不会错位。
预览渲染超时 12000ms（客户端 18000ms），超时返回部分 PNG 时关系行显示「部分结果（计算超时）」；导出渲染超时 60000ms（客户端 65000ms），超时层仍导出并在 toast 中提示。

## 功能与交互

- 关系列表：颜色（改色本地重着色，无需重新请求）、可见性（重新勾选立即触发渲染）、线宽 1–4（亚像素偏移实现）、点击表达式行内编辑（Enter/blur 提交并重渲染，Esc 取消）、删除、状态、重试。
- 输入：Enter 提交；输入时实时 `/api/parse` 校验（消息 + `<mark>` 高亮范围）。
- 画布：拖拽平移；滚轮以光标为中心缩放（×1.15）；双击或「重置」回到 [-10,10]×[-10,10]；键盘方向键/`+`/`-`/`0`/`g`/`a`；网格与坐标轴按钮可分别开关网格线/刻度标签与坐标轴。
- 视图范围面板：xmin/xmax/ymin/ymax 数字输入 + 应用/重置；平移/缩放/重置/打开文档后自动双向同步；Enter 应用。
- 导出对话框：像素尺寸（1..4096，实时像素数）、XY 范围（校验 xmin<xmax 等）、SSAA 1..4、线程数 1..min(8, hardwareConcurrency)、
  背景（透明/白/深色/当前主题）、包含网格/坐标轴与刻度标签、只导出可见关系；
  实时进度（正在渲染 i/n…）、导出中禁用按钮、可取消、失败可重试；上次设置存入 localStorage。
- 文档：保存/打开 JSON（关系、颜色、可见性、线宽、视图、主题），localStorage 自动恢复；导出合成画面 PNG。
- 主题：亮/暗切换并持久化；暗色主题画布为深色；canvas 轴标签对比度按主题适配。

## 本地测试

```bash
node --check web/app.js
python web/tests/mock_server.py 8123 &
# 交互冒烟（Edge headless，输出写入 DOM）：
'/c/Program Files (x86)/Microsoft/Edge/Application/msedge.exe' --headless=new --dump-dom \
  --virtual-time-budget=20000 http://127.0.0.1:8123/tests/interactive-test.html
```

后端未实现时页面仍可打开：状态栏右侧显示「后端未连接」，关系进入 error 状态并可重试。
