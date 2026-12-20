# Graphest Web 前端

零构建、零依赖（无 CDN / 无 npm / 无外部字体）的原生 HTML + CSS + JavaScript 前端，
由项目根目录的 Python 本地服务器（`backend/server.py`）同源托管，调用 C++ 内核。

## 文件

- `index.html` — 页面结构：顶部工具栏、左侧关系栏（输入 + 列表）、中间画布、底部状态栏。
- `styles.css` — 全部样式；亮/暗主题通过 `:root[data-theme='…']` 上的 CSS 变量切换。
- `app.js` — 全部交互逻辑（API 层、解析校验、渲染管线、视图交互、文档存取）。
- `favicon.svg` — 页面图标。
- `tests/mock_server.py` — 不依赖原生内核的联调 mock 后端。

## 本地运行

```bash
# 在项目根目录启动完整的 Python + C++ 后端：
python run.py --port 8000
# 然后浏览器打开 http://127.0.0.1:8000/
```

页面通过同源相对路径请求以下接口：

| 方法 | 路径 | 说明 |
|------|------|------|
| GET  | `/api/health`    | 健康检查；结果显示在状态栏右侧 |
| GET  | `/api/examples`  | 示例列表；失败时回退到内置示例 |
| POST | `/api/parse`     | 输入时实时校验；错误显示消息 + 高亮范围 |
| POST | `/api/render`    | 返回透明底 RGBA PNG（alpha = 覆盖率） |

`/api/render` 请求体：`{relation, bounds:[xmin,xmax,ymin,ymax], width, height, ssaa, timeout_ms}`。
前端把 PNG 的 alpha 通道当作遮罩，用每条关系自己的颜色着色后叠加；视图变化后旧结果直接丢弃，不会错位。

## 前端假设与约定

- 成功渲染的 PNG：`Content-Type: image/png`，透明背景，RGB 任意（前端只用 alpha）。
- 若后端返回白底黑线，前端同样可用（alpha/亮度归一化由遮罩流程覆盖）。
- 非图片响应（JSON 错误体）按错误处理并在关系行显示消息；不阻塞其他关系。
- 每条关系独立渲染、独立状态（`idle / rendering / ok / error`），可用「重试」按钮重试。
- 平移/缩放停止约 120ms 后重新请求渲染；每条关系独立维护请求序号（`rel.renderSeq`）+ AbortController，并发渲染与乱序结果不会互相覆盖。渲染请求超时 3000 ms。
- devicePixelRatio 上限 2；线宽 1–4 由前端以亚像素偏移多次绘制实现。
- 文档 JSON：`{version, theme, showGrid, showAxes, view, relations:[{relation,color,visible,thickness}]}`；
  同时自动写入 localStorage（`graphest.web.doc.v1`）并在下次打开时恢复。

## 交互速查

- 画布：左键拖拽平移；滚轮以光标为中心缩放（×1.15）；双击或「重置」回到 [-10,10]×[-10,10]。
- 键盘（画布聚焦）：方向键平移，`+/-` 缩放，`0` 重置，`g` 网格，`a` 坐标轴。
- 输入框：Enter 提交；输入时实时调用 `/api/parse` 校验。
- 工具栏：添加 / 重置 / 放大 / 缩小 / 网格 / 坐标轴 / 保存 / 打开 / 导出 PNG / 主题切换。

## 本地测试说明

```bash
node --check web/app.js     # 语法检查
# 启动真实后端后运行（需要 Playwright + Edge，使用系统 Python 3.13）：
/c/Users/Administrator/AppData/Local/Programs/Python/Python313/python.exe tests/ui_smoke.py http://127.0.0.1:8000/
```

`tests/ui_smoke.py` 验证默认渲染、非法输入校验、回车添加、示例下拉、缩放重渲染、主题切换、JSON 保存与 PNG 导出。
若后端未启动，页面仍可打开，但状态栏右侧会显示「后端未连接」，关系进入 error 状态并可重试。

