"""UI check for the upstream zoom model, Home and the Go To dialog (parity gap 4)."""
import sys

from playwright.sync_api import sync_playwright

BASE = sys.argv[1] if len(sys.argv) > 1 else "http://127.0.0.1:8765/"


def view(page):
    return page.evaluate("""() => {
        const v = {
            xmin: Number(document.querySelector('#vr-xmin').value),
            xmax: Number(document.querySelector('#vr-xmax').value),
            ymin: Number(document.querySelector('#vr-ymin').value),
            ymax: Number(document.querySelector('#vr-ymax').value),
        };
        return { v, text: document.querySelector('#view-readout').textContent };
    }""")


def level(page):
    text = view(page)["text"]
    marker = "\u7f29\u653e\u7ea7\u522b = "
    i = text.find(marker)
    assert i >= 0, f"no zoom level in readout: {text!r}"
    return int(text[i + len(marker):].strip().split()[0])


def center(page):
    v = view(page)["v"]
    return ((v["xmin"] + v["xmax"]) / 2, (v["ymin"] + v["ymax"]) / 2)


def wait_settled(page):
    page.wait_for_function("document.querySelector('#render-status').textContent.includes('\u5df2\u5b8c\u6210')", timeout=20000)


def main():
    console_errors = []
    page_errors = []
    with sync_playwright() as p:
        browser = p.chromium.launch(channel="msedge", headless=True)
        ctx = browser.new_context(viewport={"width": 1400, "height": 900})
        page = ctx.new_page()
        page.on("console", lambda m: console_errors.append(m.text) if m.type == "error" else None)
        page.on("pageerror", lambda e: page_errors.append(str(e)))
        page.goto(BASE, wait_until="networkidle", timeout=30000)
        wait_settled(page)

        # ---- initial state: Home view, level 6, origin centred
        assert level(page) == 6, f"initial level is not 6: {view(page)['text']}"
        cx, cy = center(page)
        assert abs(cx) < 1e-9 and abs(cy) < 1e-9, f"initial view is not centred on the origin: {cx}, {cy}"

        # ---- toolbar buttons: 1 level per click, 3 levels with Shift
        page.click("#btn-zoom-in")
        assert level(page) == 7, f"zoom-in did not add one level: {level(page)}"
        page.click("#btn-zoom-in", modifiers=["Shift"])
        assert level(page) == 10, f"Shift+zoom-in did not add three levels: {level(page)}"
        page.click("#btn-zoom-out", modifiers=["Shift"])
        assert level(page) == 7, f"Shift+zoom-out did not subtract three levels: {level(page)}"
        page.click("#btn-zoom-out")
        assert level(page) == 6, f"zoom-out did not subtract one level: {level(page)}"

        # ---- Home button
        page.click("#btn-zoom-in")
        page.keyboard.press("Escape")
        page.click("#btn-reset")
        assert level(page) == 6, f"Home did not reset the level: {level(page)}"
        cx, cy = center(page)
        assert abs(cx) < 1e-9 and abs(cy) < 1e-9, f"Home did not centre on the origin: {cx}, {cy}"

        # ---- wheel zoom keeps the world point under the cursor
        box = page.locator("#graph").bounding_box()
        px, py = box["x"] + box["width"] / 2, box["y"] + box["height"] / 2
        page.mouse.move(px, py)
        before = view(page)["v"]
        page.mouse.wheel(0, -120)
        page.wait_for_timeout(150)
        after = view(page)["v"]
        assert level(page) == 7, f"wheel up did not add one level: {level(page)}"
        assert abs((after["xmin"] + after["xmax"]) / 2 - (before["xmin"] + before["xmax"]) / 2) < 1e-9, "wheel zoom moved the centre"
        page.mouse.wheel(0, 120)
        page.wait_for_timeout(150)
        assert level(page) == 6, f"wheel down did not subtract one level: {level(page)}"

        # ---- keyboard: + / - / arrows / 0
        page.focus("#graph")
        page.keyboard.press("+")
        assert level(page) == 7, f"'+' did not zoom in: {level(page)}"
        page.keyboard.press("-")
        assert level(page) == 6, f"'-' did not zoom out: {level(page)}"
        cx0, cy0 = center(page)
        page.keyboard.press("ArrowRight")
        cx1, cy1 = center(page)
        assert cx1 != cx0 and cy1 == cy0, "ArrowRight did not pan horizontally"
        page.keyboard.press("0")
        cx, cy = center(page)
        assert level(page) == 6 and abs(cx) < 1e-9 and abs(cy) < 1e-9, "key 0 did not return Home"

        # ---- Go To dialog: menu, validation, focus trap, apply
        page.click("#menu-window")
        page.wait_for_function("!document.querySelector('#menu-window-pop').hidden", timeout=3000)
        page.click("#menu-window-pop .menu-item[data-command='goto']")
        page.wait_for_function("!document.querySelector('#goto-modal').hidden", timeout=3000)
        assert page.evaluate("document.activeElement.id") == "goto-x", "Go To did not focus x"
        assert page.eval_on_selector("#goto-z", "el => el.value") == "6", "Go To did not prefill the level"
        page.fill("#goto-z", "abc")
        assert page.eval_on_selector("#goto-z-err", "el => el.textContent").strip(), "invalid level gave no message"
        assert page.eval_on_selector("#goto-ok", "el => el.disabled"), "OK is enabled with an invalid level"
        page.fill("#goto-z", "99999")
        assert page.eval_on_selector("#goto-z-err", "el => el.textContent").strip(), "out-of-range level gave no message"
        page.fill("#goto-z", "2")
        page.fill("#goto-x", "3")
        page.fill("#goto-y", "-4")
        assert not page.eval_on_selector("#goto-ok", "el => el.disabled"), "valid Go To input kept OK disabled"
        page.click("#goto-ok")
        page.wait_for_function("document.querySelector('#goto-modal').hidden", timeout=3000)
        assert level(page) == 2, f"Go To did not apply the level: {level(page)}"
        cx, cy = center(page)
        assert abs(cx - 3) < 1e-6 and abs(cy + 4) < 1e-6, f"Go To did not apply the centre: {cx}, {cy}"
        wait_settled(page)

        # Escape closes and restores focus to the menu button
        page.click("#menu-window")
        page.wait_for_function("!document.querySelector('#menu-window-pop').hidden", timeout=3000)
        page.click("#menu-window-pop .menu-item[data-command='goto']")
        page.wait_for_function("!document.querySelector('#goto-modal').hidden", timeout=3000)
        page.keyboard.press("Escape")
        page.wait_for_function("document.querySelector('#goto-modal').hidden", timeout=3000)
        assert page.evaluate("document.activeElement.id") == "menu-window", "focus did not return to the menu button"

        assert not console_errors, f"console errors: {console_errors}"
        assert not page_errors, f"page errors: {page_errors}"
        browser.close()
    print("UI NAV CHECK OK")


if __name__ == "__main__":
    main()
