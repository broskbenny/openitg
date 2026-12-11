"""Smoke test the compiled OpenITG engine, not a stand-in canvas."""
import argparse
import io
import json
from pathlib import Path
import tempfile
import threading
import time

from PIL import Image
from playwright.sync_api import sync_playwright
from serve import Server


def run(build, content, output):
    output.mkdir(parents=True, exist_ok=True)
    records, ranges, errors = [], [], []
    result = {}
    with tempfile.TemporaryDirectory(prefix="openitg-state-") as state:
        with Server(build, content, state, port=0) as server:
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                with sync_playwright() as pw:
                    browser = pw.chromium.launch(headless=False, args=[
                        "--no-sandbox", "--disable-dev-shm-usage",
                        "--use-gl=angle", "--use-angle=swiftshader",
                        "--enable-unsafe-swiftshader",
                    ])
                    page = browser.new_page(viewport={"width": 1280, "height": 960})
                    page.on("console", lambda m: records.append({"type": m.type, "text": m.text}))
                    page.on("pageerror", lambda e: errors.append(e.stack or str(e)))
                    def response(res):
                        if res.status == 206 and "/content/" in res.url:
                            ranges.append({"url": res.url, "range": res.headers.get("content-range")})
                    page.on("response", response)
                    try:
                        page.goto(f"http://127.0.0.1:{server.server_port}/", timeout=60000)
                        page.wait_for_function("() => crossOriginIsolated", timeout=10000)
                        canvas = page.locator("canvas#canvas")
                        canvas.wait_for(state="visible", timeout=60000)
                        page.wait_for_function("() => document.querySelector('#boot').hidden && openitgPerformance.startup.firstNativeFrameMs > 0", timeout=180000)
                        assert page.evaluate("() => !document.querySelector('header')")
                        deadline = time.monotonic() + 180
                        # Require engine asset reads and non-uniform actual canvas pixels.
                        # A blank WebGL context, placeholder shell or loading text cannot pass.
                        consecutive = 0
                        while time.monotonic() < deadline:
                            if errors:
                                raise AssertionError("Browser exception: " + errors[-1])
                            page.wait_for_timeout(1500)
                            if not ranges:
                                continue
                            data = canvas.screenshot(timeout=12000)
                            image = Image.open(io.BytesIO(data)).convert("RGB")
                            sample = image.resize((128, 96))
                            distinct = len(sample.getcolors(128 * 96) or [])
                            nonblack = sum(1 for r,g,b in sample.getdata() if max(r,g,b) > 16)
                            visible = distinct >= 16 and nonblack >= 250
                            consecutive = consecutive + 1 if visible else 0
                            if consecutive >= 2:
                                (output / "engine-canvas.png").write_bytes(data)
                                result.update({"canvas": list(image.size), "distinct_colors": distinct,
                                               "nonblack_samples": nonblack, "range_requests": len(ranges)})
                                break
                        else:
                            raise AssertionError("Original engine did not render a nonblank canvas after content range reads")
                        page.screenshot(path=str(output / "browser.png"))
                        # Fullscreen is a presentation change, not a reset of
                        # the original engine's rendering resolution.
                        backing = canvas.evaluate("(c) => [c.width, c.height]")
                        page.locator("#canvas").focus()
                        page.keyboard.press("Alt+Enter")
                        page.wait_for_function("() => document.fullscreenElement?.id === 'stage'", timeout=10000)
                        page.screenshot(path=str(output / "fullscreen.png"))
                        assert canvas.evaluate("(c) => [c.width, c.height]") == backing, "Fullscreen changed native render dimensions"
                        page.evaluate("() => document.exitFullscreen()")
                        page.wait_for_function("() => !document.fullscreenElement", timeout=10000)
                        result["fullscreen"] = True
                        if errors:
                            raise AssertionError("Browser exception: " + errors[-1])
                        result["passed"] = True
                    finally:
                        try:
                            page.screenshot(path=str(output / "last-frame.png"), timeout=5000)
                        except Exception:
                            pass
                        browser.close()
            finally:
                server.shutdown()
                thread.join(timeout=5)
                (output / "console.json").write_text(json.dumps(records, indent=2), encoding="utf-8")
                (output / "ranges.json").write_text(json.dumps(ranges, indent=2), encoding="utf-8")
                (output / "result.json").write_text(json.dumps({
                    **result, "page_errors": errors
                }, indent=2), encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("build", "content", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    args = parser.parse_args()
    run(args.build, args.content, args.output)
