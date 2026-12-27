"""UI check for the export dialog options: per-tile timeout, linear alpha,
per-tile messages and the export filename (upstream parity gap 5)."""
import json
import sys
from pathlib import Path

from playwright.sync_api import sync_playwright

BASE = sys.argv[1] if len(sys.argv) > 1 else "http://127.0.0.1:8765/"


def main():
    console_errors = []
    page_errors = []
    requests = []
    with sync_playwright() as p:
        browser = p.chromium.launch(channel="msedge", headless=True)
        ctx = browser.new_context(viewport={"width": 1400, "height": 900}, accept_downloads=True)
        page = ctx.new_page()
        page.on("console", lambda m: console_errors.append(m.text) if m.type == "error" else None)
        page.on("pageerror", lambda e: page_errors.append(str(e)))
        page.on("request", lambda req: requests.append(req.post_data) if req.url.endswith("/api/render") and req.post_data else None)
        page.goto(BASE, wait_until="networkidle", timeout=30000)
        page.wait_for_function("document.querySelector('#render-status').textContent.includes('\u5df2\u5b8c\u6210')", timeout=20000)

        page.click("#btn-export")
        page.wait_for_function("!document.querySelector('#export-modal').hidden", timeout=5000)

        # defaults
        assert page.eval_on_selector("#ex-timeout", "el => el.value") == "60000", "default per-tile timeout"
        assert page.eval_on_selector("#ex-filename", "el => el.value").endswith(".png"), "default filename"
        assert page.eval_on_selector("#export-messages", "el => el.hidden"), "message list shown before a run"

        # invalid per-tile timeout is rejected with a field error and no request
        page.fill("#ex-timeout", "50")
        before = len(requests)
        page.click("#ex-run")
        page.wait_for_timeout(300)
        assert page.eval_on_selector("#ex-timeout-err", "el => el.textContent").strip(), "bad timeout gave no message"
        assert len(requests) == before, "invalid timeout still started a render"
        page.fill("#ex-timeout", "3000")
        page.fill("#ex-filename", "my graph")
        page.check("#ex-alpha")

        # a failing tile is reported per row and keeps the dialog open
        def fail(route):
            route.fulfill(status=500, content_type="application/json",
                          body=json.dumps({"error": {"message": "boom"}}))
        page.route("**/api/render", fail)
        page.click("#ex-run")
        page.wait_for_function("document.querySelector('#ex-retry').hidden === false", timeout=15000)
        rows = page.eval_on_selector_all("#export-messages li", "els => els.map(e => e.textContent)")
        assert rows and "失败" in rows[0], f"no failed tile row: {rows}"
        assert "boom" in page.eval_on_selector("#export-error", "el => el.textContent")
        page.unroute("**/api/render", fail)

        # successful export: custom name, timeout forwarded, linear alpha applied
        with page.expect_download(timeout=60000) as info:
            page.click("#ex-retry")
        dl = info.value
        assert dl.suggested_filename == "my graph.png", f"unexpected filename: {dl.suggested_filename!r}"
        data = Path(dl.path()).read_bytes()
        assert data.startswith(b"\x89PNG"), "export is not a PNG"
        assert any('"timeout_ms":3000' in (d or "") for d in requests), requests[-1:]

        # the intentionally failing tile makes the browser log a 500 resource error
        unexpected = [e for e in console_errors if "500 (Internal Server Error)" not in e]
        assert not unexpected, f"console errors: {unexpected}"
        assert not page_errors, f"page errors: {page_errors}"
        browser.close()
    print("UI EXPORT CHECK OK")


if __name__ == "__main__":
    main()
