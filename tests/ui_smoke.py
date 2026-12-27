import json
import sys
from pathlib import Path
from playwright.sync_api import sync_playwright

BASE = sys.argv[1] if len(sys.argv) > 1 else "http://127.0.0.1:8765/"
OUT = Path("build/shots")
OUT.mkdir(parents=True, exist_ok=True)

def main():
    console_errors = []
    page_errors = []
    render_responses = []
    export_requests = []
    with sync_playwright() as p:
        browser = p.chromium.launch(channel="msedge", headless=True)
        page = browser.new_page(viewport={"width": 1280, "height": 900})
        page.on("console", lambda msg: console_errors.append(msg.text) if msg.type == "error" else None)
        page.on("pageerror", lambda err: page_errors.append(str(err)))
        page.on("response", lambda resp: render_responses.append((resp.request.method, resp.url, resp.status, resp.headers.get("content-type", ""))) if "/api/" in resp.url else None)
        page.on("request", lambda req: export_requests.append(req.post_data) if (req.url.endswith("/api/render") or req.url.endswith("/api/render-stream")) and req.post_data else None)
        page.goto(BASE, wait_until="networkidle", timeout=30000)
        page.wait_for_function("document.querySelector('#render-status').textContent.includes('已完成')", timeout=15000)
        assert page.locator("#relation-list > li").count() == 1, "default relation missing"
        hidden = page.eval_on_selector("#render-pill", "el => el.hidden && getComputedStyle(el).display === 'none'")
        assert hidden, "render pill still visible after completion"
        page.wait_for_timeout(350)

        def canvas_hash():
            return page.eval_on_selector("#graph", """el => {
                const ctx = el.getContext('2d');
                const data = ctx.getImageData(0, 0, el.width, el.height).data;
                let h = 2166136261;
                for (let i = 0; i < data.length; i += 13) h = Math.imul(h ^ data[i], 16777619);
                return (h >>> 0);
            }""")

        # Grid and axes toggles must actually change the painted canvas.
        base_hash = canvas_hash()
        page.click("#btn-grid")
        page.wait_for_timeout(150)
        assert page.get_attribute("#btn-grid", "aria-pressed") == "false"
        grid_off_hash = canvas_hash()
        assert grid_off_hash != base_hash, "grid toggle did not change the canvas"
        page.click("#btn-grid")
        page.wait_for_timeout(150)
        assert page.get_attribute("#btn-grid", "aria-pressed") == "true"
        grid_on_hash = canvas_hash()
        assert grid_on_hash != grid_off_hash, "grid did not come back after toggling on"
        page.click("#btn-axes")
        page.wait_for_timeout(150)
        assert page.get_attribute("#btn-axes", "aria-pressed") == "false"
        axes_off_hash = canvas_hash()
        assert axes_off_hash != grid_on_hash, "axes toggle did not change the canvas"
        page.click("#btn-axes")
        page.wait_for_timeout(150)
        assert canvas_hash() == grid_on_hash, "axes did not come back after toggling on"

        # Invalid input produces a parse error message and does not add a row.
        page.fill("#relation-input", "y = sin(")
        page.wait_for_function("document.querySelector('#parse-status').textContent.trim().length > 0", timeout=10000)
        bad_text = page.locator("#parse-status").inner_text()
        assert bad_text.strip(), "parse error message missing"
        page.click("#add-btn")
        assert page.locator("#relation-list > li").count() == 1, "invalid relation was added"

        # Valid relation via Enter adds a row and renders.
        page.fill("#relation-input", "x^2 + y^2 = 25")
        page.wait_for_function("document.querySelector('#parse-status').textContent.includes('隐式') || document.querySelector('#parse-status').textContent.includes('有效') || document.querySelector('#parse-status').textContent.trim().length > 0", timeout=10000)
        page.press("#relation-input", "Enter")
        page.wait_for_function("document.querySelectorAll('#relation-list > li').length === 2", timeout=10000)
        page.wait_for_function("document.querySelector('#render-status').textContent.includes('已完成')", timeout=15000)

        # Re-checking visibility renders immediately (no separate refresh needed).
        before_vis = len(export_requests)
        page.click("#relation-list > li:first-child .vis span")
        page.wait_for_function("document.querySelector('#relation-list > li:first-child .rel-status-text').textContent.includes('已隐藏')", timeout=10000)
        page.click("#relation-list > li:first-child .vis span")
        page.wait_for_function("document.querySelector('#relation-list > li:first-child .rel-status-text').textContent.includes('已完成')", timeout=15000)
        assert len(export_requests) > before_vis, "re-enabling visibility did not trigger a render request"
        assert any('"relation":"y = sin(x)"' in (d or '') for d in export_requests[before_vis:]), export_requests[before_vis:]

        # Inline editing: click the relation text, change it, commit with Enter.
        page.click("#relation-list > li:first-child .rel-text")
        page.wait_for_selector("#relation-list > li:first-child .rel-edit", timeout=5000)
        page.fill("#relation-list > li:first-child .rel-edit", "y = cos(x)")
        page.press("#relation-list > li:first-child .rel-edit", "Enter")
        page.wait_for_function("document.querySelector('#relation-list > li:first-child .rel-text').textContent === 'y = cos(x)'", timeout=10000)
        page.wait_for_function("document.querySelector('#relation-list > li:first-child .rel-status-text').textContent.includes('已完成')", timeout=15000)
        assert any('"relation":"y = cos(x)"' in (d or '') for d in export_requests), "edited relation was not re-rendered"
        page.click("#relation-list > li:first-child .rel-text")
        page.wait_for_selector("#relation-list > li:first-child .rel-edit", timeout=5000)
        page.fill("#relation-list > li:first-child .rel-edit", "y = sin(")
        page.press("#relation-list > li:first-child .rel-edit", "Escape")
        page.wait_for_function("!document.querySelector('#relation-list > li:first-child .rel-edit')", timeout=5000)
        assert page.locator("#relation-list > li:first-child .rel-text").inner_text() == "y = cos(x)"

        # Row controls: pen thickness 0..1000 with validation, opacity, and
        # reordering by drag handle / Alt+Arrow. None of these re-render.
        def doc():
            return json.loads(page.evaluate("localStorage.getItem('graphest.web.doc.v1') || '{}'"))

        def settle():
            page.wait_for_timeout(700)  # document save is debounced by 400 ms

        def row_texts():
            return page.eval_on_selector_all("#relation-list > li .rel-text", "els => els.map(e => e.textContent)")

        def set_pen(nth, value):
            sel = "#relation-list > li:nth-child(%d) .thickness" % nth
            page.fill(sel, value)
            page.press(sel, "Tab")
            settle()
            return sel

        renders_before = len(export_requests)
        order = row_texts()
        assert order == ["y = cos(x)", "x^2 + y^2 = 25"], order
        set_pen(1, "7")
        assert doc()["relations"][0]["thickness"] == 7, doc()["relations"][0]
        sel = set_pen(1, "5000")
        assert "invalid" in page.get_attribute(sel, "class"), "out-of-range pen value was accepted"
        assert page.get_attribute(sel, "aria-invalid") == "true"
        assert doc()["relations"][0]["thickness"] == 7, "invalid pen value leaked into the document"
        set_pen(1, "0")
        assert doc()["relations"][0]["thickness"] == 0, doc()["relations"][0]
        set_pen(1, "1000")
        assert doc()["relations"][0]["thickness"] == 1000
        set_pen(1, "1")
        assert doc()["relations"][0]["thickness"] == 1

        # Opacity is part of the colour string (rgba), and re-tinting is local.
        page.eval_on_selector("#relation-list > li:first-child .swatch input",
                              "el => { el.value = '#112233'; el.dispatchEvent(new Event('change', { bubbles: true })); }")
        page.eval_on_selector("#relation-list > li:first-child .alpha input",
                              "el => { el.value = '50'; el.dispatchEvent(new Event('change', { bubbles: true })); }")
        settle()
        color = doc()["relations"][0]["color"]
        assert color.startswith("rgba(17, 34, 51, 0.5"), color
        assert page.eval_on_selector("#relation-list > li:first-child .alpha-val", "el => el.textContent") == "50%"

        # Drag the first handle onto the bottom half of the second row.
        g0 = page.locator("#relation-list > li .rel-grip").nth(0)
        b0 = g0.bounding_box()
        b1 = page.locator("#relation-list > li").nth(1).bounding_box()
        page.mouse.move(b0["x"] + b0["width"] / 2, b0["y"] + b0["height"] / 2)
        page.mouse.down()
        page.mouse.move(b1["x"] + 40, b1["y"] + b1["height"] / 2, steps=6)
        page.mouse.move(b1["x"] + 40, b1["y"] + b1["height"] - 3, steps=6)
        page.wait_for_timeout(150)
        page.mouse.up()
        settle()
        assert row_texts() == [order[1], order[0]], row_texts()
        assert [r["relation"] for r in doc()["relations"]] == [order[1], order[0]], doc()["relations"]

        # Alt+ArrowDown on the focused handle moves the row back down.
        grip = page.locator("#relation-list > li:first-child .rel-grip")
        grip.focus()
        page.keyboard.press("Alt+ArrowDown")
        settle()
        assert row_texts() == order, row_texts()
        assert [r["relation"] for r in doc()["relations"]] == order
        assert len(export_requests) == renders_before, "row controls triggered a re-render"

        # Example dropdown adds a polar relation and renders.
        options = page.eval_on_selector_all("#examples-select option", "els => els.map(e => e.value)")
        target = next((v for v in options if "sin(3*theta)" in v), None)
        assert target, "polar example missing from dropdown"
        page.select_option("#examples-select", value=target)
        page.wait_for_function("document.querySelectorAll('#relation-list > li').length === 3", timeout=10000)
        page.wait_for_function("document.querySelector('#render-status').textContent.includes('已完成')", timeout=15000)

        # Delete button removes an existing relation (regression for dead .del handler).
        page.fill("#relation-input", "y = x^3")
        page.wait_for_function("document.querySelector('#parse-status').textContent.trim().length > 0", timeout=10000)
        page.press("#relation-input", "Enter")
        page.wait_for_function("document.querySelectorAll('#relation-list > li').length === 4", timeout=10000)
        page.click("#relation-list > li:last-child .del")
        page.wait_for_function("document.querySelectorAll('#relation-list > li').length === 3", timeout=10000)
        page.wait_for_function("document.querySelector('#render-status').textContent.includes('已完成')", timeout=15000)

        # View range panel applies exact bounds and syncs the status readout.
        page.fill("#vr-xmin", "-5")
        page.fill("#vr-xmax", "5")
        page.fill("#vr-ymin", "-4")
        page.fill("#vr-ymax", "4")
        page.click("#vr-apply")
        page.wait_for_function("document.querySelector('#view-readout').textContent.includes('-5') && document.querySelector('#view-readout').textContent.includes('-4')", timeout=10000)
        page.wait_for_function("document.querySelector('#render-status').textContent.includes('已完成')", timeout=15000)
        page.click("#vr-reset")
        page.wait_for_function("document.querySelector('#view-readout').textContent.includes('-10')", timeout=10000)
        page.wait_for_timeout(400)
        page.wait_for_function("document.querySelector('#render-status').textContent.includes('已完成')", timeout=15000)

        # Zoom invalidates and re-renders all relations.
        view_before = page.locator("#view-readout").inner_text()
        page.click("#btn-zoom-in")
        page.wait_for_function("(before) => document.querySelector('#view-readout').textContent !== before", arg=view_before, timeout=10000)
        page.wait_for_timeout(500)
        page.wait_for_function("document.querySelector('#render-status').textContent.includes('已完成')", timeout=15000)
        assert page.locator("#render-pill").is_hidden(), "render pill visible after zoom"

        # Theme toggle persists.
        page.click("#btn-theme")
        theme = page.eval_on_selector("html", "el => el.getAttribute('data-theme')")
        assert theme == "dark", "theme did not switch to dark"
        # Save document JSON via download.
        with page.expect_download(timeout=15000) as dl_info:
            page.click("#btn-save")
        dl = dl_info.value
        doc_path = OUT / "ui-doc.json"
        dl.save_as(str(doc_path))
        doc = json.loads(doc_path.read_text(encoding="utf-8"))
        assert len(doc.get("relations", [])) == 3, "saved doc should contain three relations"
        assert doc.get("theme") == "dark"

        # Export dialog: custom size, SSAA, threads, then download.
        page.click("#btn-export")
        page.wait_for_function("!document.querySelector('#export-modal').hidden", timeout=5000)
        threads_opts = page.eval_on_selector_all("#ex-threads option", "els => els.map(e => e.value)")
        assert threads_opts, "export thread selector has no options"
        page.fill("#ex-width", "640")
        page.fill("#ex-height", "480")
        page.select_option("#ex-ssaa", "2")
        page.select_option("#ex-threads", threads_opts[-1])
        export_requests.clear()
        with page.expect_download(timeout=60000) as dl_info:
            page.click("#ex-run")
        dl = dl_info.value
        png_path = OUT / "ui-export.png"
        dl.save_as(str(png_path))
        png = png_path.read_bytes()
        assert png.startswith(b"\x89PNG"), "exported file is not a PNG"
        assert len(png) > 1000, "exported PNG unexpectedly tiny"
        assert any('"width":640' in (d or '') and '"height":480' in (d or '') and '"ssaa":2' in (d or '') and ('"threads":' + threads_opts[-1]) in (d or '') for d in export_requests), export_requests

        page.wait_for_timeout(600)
        page.wait_for_function("document.querySelector('#render-status').textContent.includes('已完成')", timeout=15000)
        page.screenshot(path=str(OUT / "ui-after.png"))
        browser.close()

    api_errors = [r for r in render_responses if r[2] >= 400 and "/api/parse" not in r[1]]
    render_ok = [r for r in render_responses if (r[1].endswith("/api/render") and r[2] == 200 and r[3] == "image/png") or (r[1].endswith("/api/render-stream") and r[2] == 200 and "ndjson" in r[3])]
    parse_ok = [r for r in render_responses if r[1].endswith("/api/parse") and r[2] == 200]
    print("render responses:", len(render_ok), "parse responses:", len(parse_ok))
    print("api errors:", api_errors)
    print("console errors:", console_errors)
    print("page errors:", page_errors)
    assert len(render_ok) >= 4, "expected several successful renders"
    assert not api_errors, api_errors
    assert not page_errors, page_errors
    assert not console_errors, console_errors
    print("UI CHECK OK")

if __name__ == "__main__":
    main()
