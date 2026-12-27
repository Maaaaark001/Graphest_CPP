"""UI check for the decorated relation editor (upstream RelationInput parity)."""
import sys
from playwright.sync_api import sync_playwright

BASE = sys.argv[1] if len(sys.argv) > 1 else "http://127.0.0.1:8765/"


def main():
    console_errors = []
    page_errors = []
    with sync_playwright() as p:
        browser = p.chromium.launch(channel="msedge", headless=True)
        page = browser.new_page(viewport={"width": 1280, "height": 900})
        page.on("console", lambda m: console_errors.append(m.text) if m.type == "error" else None)
        page.on("pageerror", lambda e: page_errors.append(str(e)))
        page.goto(BASE, wait_until="networkidle", timeout=30000)
        page.wait_for_function("document.querySelector('#render-status').textContent.includes('已完成')", timeout=15000)

        # Symbol palette is populated from GraphestEditor.SYMBOLS.
        count = page.locator("#symbols-row > button").count()
        assert count == 19, f"symbol palette has {count} buttons, expected 19"

        # Decorations: function name + brackets + implicit multiplication.
        input_sel = "#relation-input"
        page.fill(input_sel, "sin(x)+|y|")
        page.click(input_sel)
        page.eval_on_selector(input_sel, "el => el.setSelectionRange(4, 4)")
        page.wait_for_timeout(200)
        fn = page.eval_on_selector_all(".rel-editor-deco .d-fn", "els => els.map(e => e.textContent)")
        assert fn == ["sin"], f"function decoration: {fn}"
        lb = page.eval_on_selector_all(".rel-editor-deco .d-lb, .rel-editor-deco .d-rb", "els => els.map(e => e.textContent)")
        assert lb == ["(", ")"], f"bracket decoration: {lb}"
        page.eval_on_selector(input_sel, "el => el.setSelectionRange(9, 9)")
        page.wait_for_timeout(200)
        lb = page.eval_on_selector_all(".rel-editor-deco .d-lb, .rel-editor-deco .d-rb", "els => els.map(e => e.textContent)")
        assert lb == ["|", "|"], f"absolute-value bracket decoration: {lb}"

        # Implicit multiplication marker: a space between two numbers (upstream parity).
        page.fill(input_sel, "1 2")
        page.click(input_sel)
        page.wait_for_timeout(200)
        mul = page.eval_on_selector_all(".rel-editor-deco .d-mul", "els => els.map(e => e.textContent)")
        assert mul == [" "], f"implicit multiplication: {mul}"

        # Syntax error decoration for an unbalanced bracket.
        page.fill(input_sel, "sin(x")
        page.wait_for_timeout(500)
        syn = page.locator(".rel-editor-deco .d-syn").count()
        assert syn >= 1, "syntax error decoration missing"

        # Core-reported parse error underlines the offending range.
        page.fill(input_sel, "y = zz")
        page.wait_for_timeout(700)
        verr = page.locator(".rel-editor-deco .d-verr").count()
        assert verr >= 1, "parse-error decoration missing"
        assert page.eval_on_selector(input_sel, "el => el.title") == "\u6309 Enter \u67e5\u770b\u9519\u8bef\u8be6\u60c5", "missing press-Enter error hint"

        # Clicking a palette button inserts the symbol at the caret.
        page.fill(input_sel, "")
        page.click(input_sel)
        page.click("#symbols-row button:nth-child(1)")  # pi
        page.wait_for_timeout(200)
        value = page.input_value(input_sel)
        assert value == "\u03c0", f"symbol insert produced {value!r}"

        # Paired symbol inserts both brackets and selects the inner text.
        page.click("#symbols-row button:nth-child(18)")  # floor
        page.wait_for_timeout(200)
        value = page.input_value(input_sel)
        assert value == "\u03c0\u230a\u230b", f"pair insert produced {value!r}"
        sel = page.eval_on_selector(input_sel, "el => [el.selectionStart, el.selectionEnd]")
        assert sel == [2, 2], f"pair insert selection {sel}"

        # Alt shortcuts insert symbols at the caret (upstream RelationInput altKeySymbols).
        page.fill(input_sel, "")
        page.click(input_sel)
        page.keyboard.press("Alt+a")
        page.wait_for_timeout(100)
        assert page.input_value(input_sel) == "\u03b1", f"Alt+a produced {page.input_value(input_sel)!r}"
        page.keyboard.press("Shift+Alt+a")
        page.wait_for_timeout(100)
        assert page.input_value(input_sel) == "\u03b1\u0391", f"Shift+Alt+a produced {page.input_value(input_sel)!r}"
        page.keyboard.press("Alt+-")
        page.keyboard.press("Alt+,")
        page.keyboard.press("Alt+7")
        page.wait_for_timeout(100)
        assert page.input_value(input_sel) == "\u03b1\u0391\u207b\u00b9\u2264\u2227", f"punctuation shortcuts produced {page.input_value(input_sel)!r}"
        page.fill(input_sel, "")
        page.wait_for_timeout(200)

        # Enter submits the relation and resets the decorations.
        page.fill(input_sel, "y = cos(x)")
        page.press(input_sel, "Enter")
        page.wait_for_timeout(700)
        assert page.locator("#relation-list > li").count() == 2, "Enter did not add the relation"
        assert page.input_value(input_sel) == "", "input not cleared after submit"
        deco = page.eval_on_selector(".rel-editor-deco", "el => el.textContent")
        assert deco == "", f"decorations not reset: {deco!r}"

        assert not console_errors, f"console errors: {console_errors}"
        assert not page_errors, f"page errors: {page_errors}"
        browser.close()
    print("UI EDITOR CHECK OK")


if __name__ == "__main__":
    main()
