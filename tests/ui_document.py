"""UI check for the document lifecycle, menu bar and dialogs (upstream parity)."""
import json
import sys
from pathlib import Path

from playwright.sync_api import sync_playwright

BASE = sys.argv[1] if len(sys.argv) > 1 else "http://127.0.0.1:8765/"


def download_text(page, action):
    with page.expect_download(timeout=15000) as info:
        action()
    dl = info.value
    path = dl.path()
    assert path, "download has no path"
    return dl.suggested_filename, Path(path).read_text(encoding="utf-8")


def main():
    console_errors = []
    page_errors = []
    with sync_playwright() as p:
        browser = p.chromium.launch(channel="msedge", headless=True)
        ctx = browser.new_context(viewport={"width": 1400, "height": 900}, accept_downloads=True)
        page = ctx.new_page()
        page.on("console", lambda m: console_errors.append(m.text) if m.type == "error" else None)
        page.on("pageerror", lambda e: page_errors.append(str(e)))
        page.goto(BASE, wait_until="networkidle", timeout=30000)
        page.wait_for_function("document.querySelector('#render-status').textContent.includes('已完成')", timeout=20000)

        # ---- menu bar
        assert page.locator("#menubar .menu-btn").count() == 4, "expected File/Edit/View/Help menus"
        page.click("#menu-file")
        page.wait_for_function("!document.querySelector('#menu-file-pop').hidden", timeout=3000)
        items = page.eval_on_selector_all("#menu-file-pop .menu-item", "els => els.map(e => e.dataset.command)")
        for cmd in ["new", "open", "save", "saveas", "settings"]:
            assert cmd in items, f"File menu is missing {cmd}: {items}"
        page.keyboard.press("Escape")
        page.wait_for_function("document.querySelector('#menu-file-pop').hidden", timeout=3000)

        # keyboard navigation: ArrowDown opens the menu on its first item, Escape returns focus
        page.focus("#menu-graph")
        page.keyboard.press("ArrowDown")
        graph_items = page.eval_on_selector_all("#menu-graph-pop .menu-item", "els => els.map(e => e.dataset.command)")
        for cmd in ["axes", "major", "minor", "abort"]:
            assert cmd in graph_items, f"Graph menu is missing {cmd}: {graph_items}"
        assert page.evaluate("document.activeElement.dataset.command") == "axes", "ArrowDown did not focus the first item"
        page.keyboard.press("Escape")
        page.wait_for_function("document.querySelector('#menu-graph-pop').hidden", timeout=3000)
        assert page.evaluate("document.activeElement.id") == "menu-graph", "Escape did not restore focus to the menu button"

        # ---- title + dirty marker
        title0 = page.eval_on_selector("#doc-title", "el => el.textContent")
        assert "Untitled" in title0, f"unexpected initial title: {title0!r}"
        page.fill("#relation-input", "y = x * 3")
        page.press("#relation-input", "Enter")
        page.wait_for_function("document.querySelectorAll('#relation-list > li').length === 2", timeout=10000)
        page.wait_for_function("document.querySelector('#doc-title').textContent.includes('\u2022')", timeout=3000)
        assert page.title().startswith("\u25cf"), f"document.title lacks dirty marker: {page.title()!r}"

        # ---- save: upstream .graphest schema
        page.click("#graph")
        name, text = download_text(page, lambda: page.keyboard.press("Control+s"))
        assert name == "Untitled.graphest", f"unexpected download name {name!r}"
        doc = json.loads(text)
        assert doc["version"] == 1, doc.get("version")
        assert isinstance(doc["graphs"], list) and len(doc["graphs"]) == 2, doc.get("graphs")
        g0 = doc["graphs"][0]
        for key in ("color", "relation", "show", "thickness"):
            assert key in g0, f"graph is missing {key}: {g0}"
        assert isinstance(doc["center"], list) and len(doc["center"]) == 2, doc.get("center")
        assert isinstance(doc["zoomLevel"], int), doc.get("zoomLevel")
        assert str(doc["background"]).startswith("#"), doc.get("background")
        page.wait_for_function("!document.querySelector('#doc-title').textContent.includes('\u2022')", timeout=3000)

        # ---- open an upstream-style file (dark background, rgba colour, thickness 3)
        tmp = Path(__file__).resolve().parent.parent / "build" / "tmp" / "_doc_fixture.graphest"
        tmp.parent.mkdir(parents=True, exist_ok=True)
        fixture = {
            "version": 1,
            "background": "#000000",
            "foreground": "#ffffff",
            "center": [0, 0],
            "zoomLevel": 2,
            "graphs": [
                {"relation": "y = x^2", "color": "rgba(255, 0, 0, 0.5)", "show": True, "thickness": 3}
            ],
        }
        tmp.write_text(json.dumps(fixture), encoding="utf-8")
        css_w = page.evaluate("document.querySelector('#canvas-wrap').clientWidth")
        page.set_input_files("#doc-file", str(tmp))
        page.wait_for_function("document.querySelectorAll('#relation-list > li').length === 1", timeout=10000)
        assert page.eval_on_selector(".rel-text", "el => el.textContent.trim()") == "y = x^2"
        assert page.eval_on_selector("html", "el => el.getAttribute('data-theme')") == "dark", "dark background did not switch the theme"
        assert page.eval_on_selector("#relation-list .thickness", "el => el.value") == "3"
        xmin = float(page.eval_on_selector("#vr-xmin", "el => el.value"))
        xmax = float(page.eval_on_selector("#vr-xmax", "el => el.value"))
        width = xmax - xmin
        assert xmin < xmax and abs(width - css_w / 4) < 1e-3, f"zoomLevel 2 view width wrong: {xmin}..{xmax} (canvas {css_w})"
        assert "fixture" in page.eval_on_selector("#doc-title", "el => el.textContent")
        page.wait_for_function("!document.querySelector('#doc-title').textContent.includes('\u2022')", timeout=3000)

        # ---- normalization on load (upstream document.ts applies normalizeRelation)
        tmp2 = Path(__file__).resolve().parent.parent / "build" / "tmp" / "_doc_norm.graphest"
        fixture2 = {
            "version": 1,
            "background": "#ffffff",
            "foreground": "#000000",
            "center": [0, 0],
            "zoomLevel": 6,
            "graphs": [
                {"relation": "y = asin(ln(x))", "color": "#000000", "show": True, "thickness": 1}
            ],
        }
        tmp2.write_text(json.dumps(fixture2), encoding="utf-8")
        page.set_input_files("#doc-file", str(tmp2))
        page.wait_for_function("document.querySelectorAll('#relation-list > li').length === 1", timeout=10000)
        assert page.eval_on_selector(".rel-text", "el => el.textContent.trim()") == "y = sin\u207b\u00b9(log(x))", "relation was not normalized on load"
        page.wait_for_function("!document.querySelector('#doc-title').textContent.includes('\u2022')", timeout=3000)

        # ---- unsaved-changes guard on New
        page.fill("#relation-input", "y = x + 1")
        page.press("#relation-input", "Enter")
        page.wait_for_function("document.querySelectorAll('#relation-list > li').length === 2", timeout=10000)
        page.click("#graph")
        page.keyboard.press("Control+n")
        page.wait_for_function("!document.querySelector('#confirm-modal').hidden", timeout=3000)
        page.click("#confirm-cancel")
        assert page.locator("#relation-list > li").count() == 2, "cancel still reset the document"
        page.click("#graph")
        page.keyboard.press("Control+n")
        page.wait_for_function("!document.querySelector('#confirm-modal').hidden", timeout=3000)
        page.click("#confirm-ok")
        page.wait_for_function("document.querySelectorAll('#relation-list > li').length === 1", timeout=5000)
        assert "Untitled" in page.eval_on_selector("#doc-title", "el => el.textContent")

        # ---- settings dialog: focus trap, persistence, Escape
        page.click("#graph")
        page.keyboard.press("Control+,")
        page.wait_for_function("!document.querySelector('#settings-modal').hidden", timeout=3000)
        assert page.evaluate("document.activeElement.id") == "set-cpu", "settings did not focus the first control"
        page.keyboard.press("Shift+Tab")
        active = page.evaluate("document.activeElement.id")
        assert active == "settings-close", f"Shift+Tab escaped the dialog (active={active!r})"
        cpu_max = int(page.eval_on_selector("#set-cpu", "el => el.max"))
        want_cpu = 2 if cpu_max >= 2 else 1
        page.fill("#set-cpu", str(want_cpu))
        page.keyboard.press("Escape")
        page.wait_for_function("document.querySelector('#settings-modal').hidden", timeout=3000)
        saved = page.evaluate("JSON.parse(localStorage.getItem('graphest.web.settings.v1') || 'null')")
        assert saved and saved["cpuLimit"] == want_cpu, f"settings not persisted: {saved}"

        # ---- save as: name dialog + download
        page.click("#graph")
        page.keyboard.press("Control+Shift+S")
        page.wait_for_function("!document.querySelector('#name-modal').hidden", timeout=3000)
        assert page.evaluate("document.activeElement.id") == "name-input"
        page.fill("#name-input", "demo")
        name2, text2 = download_text(page, lambda: page.keyboard.press("Enter"))
        assert name2 == "demo.graphest", f"Save As produced {name2!r}"
        assert json.loads(text2)["version"] == 1
        assert "demo.graphest" in page.eval_on_selector("#doc-title", "el => el.textContent")

        # ---- export dialog still opens and Escape closes it
        page.click("#graph")
        page.click("#btn-export")
        page.wait_for_function("!document.querySelector('#export-modal').hidden", timeout=3000)
        assert page.evaluate("document.activeElement.id") == "ex-width", "export dialog did not focus its first field"
        page.keyboard.press("Escape")
        page.wait_for_function("document.querySelector('#export-modal').hidden", timeout=3000)

        browser.close()

    assert not console_errors, f"console errors: {console_errors}"
    assert not page_errors, f"page errors: {page_errors}"
    print("UI DOCUMENT CHECK OK")


if __name__ == "__main__":
    main()
