"""Exercise the real Pages theme picker, native menus and loading progress."""
import argparse
import faulthandler
import json
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import threading
from playwright.sync_api import sync_playwright


def run(url, output):
    output.mkdir(parents=True, exist_ok=True)
    results = {}
    with sync_playwright() as pw:
        browser = pw.chromium.launch(headless=False, args=[
            "--no-sandbox", "--disable-dev-shm-usage", "--use-gl=angle",
            "--use-angle=swiftshader", "--enable-unsafe-swiftshader"])
        context = browser.new_context(viewport={"width": 1024, "height": 768})
        # Deterministically keep course work pending on the cold home
        # route. Block only its native task prerequisites, never song/media
        # fetches or the engine itself.
        context.add_init_script("""(() => {
            if(!new URLSearchParams(location.search).has('holdcourses'))return;
            let state;
            window.openitgHoldCourses=true;
            Object.defineProperty(window,'openitgPages',{configurable:true,get(){return state;},set(p){
                state=p; let prepare;
                Object.defineProperty(p,'prepareLibraryTask',{configurable:true,
                    get(){return prepare;},set(fn){
                        prepare=key=>{
                            if(window.openitgHoldCourses && key.startsWith('1:')){
                                window.openitgHeldSongScan=key;return false;
                            }
                            if(window.openitgHoldCourses && key.startsWith('4:')){
                                window.openitgHeldCourseTask=key;return false;
                            }
                            return fn(key);
                        };
                    }});
            }});
        })()""")
        page = context.new_page()
        logs, errors = [], []
        page.on("console", lambda m: logs.append({"type": m.type, "text": m.text}))
        page.on("pageerror", lambda e: errors.append(str(e)))
        themes = ["home", "itg2-legacy", "itg1home", "ITG2FUN", "itg2ps2"]

        def wait_native(name, timeout=60000):
            page.wait_for_function(
                """name => window.openitgPagesError || document.querySelector('#launch-error:not([hidden])') ||
                (window.Module?.gameScreen===name && (name!=='ScreenTitleMenu' || window.openitgMenuState?.ready))""",
                arg=name, timeout=timeout)
            assert not page.evaluate("()=>window.openitgPagesError || (document.querySelector('#launch-error:not([hidden])') && document.querySelector('#launch-error-message').textContent)"), logs[-25:]

        def wait_library():
            page.wait_for_function("()=>Module.libraryReady===true || window.openitgPagesError", timeout=90000)
            assert page.evaluate("()=>Module.libraryReady===true"), logs[-20:]
            assert page.locator("#library-progress").count()==0
            page.wait_for_function("()=>!openitgPerformance.libraryMessageBar", timeout=10000)
            result = page.evaluate("()=>openitgPerformance.library")
            assert result["total"] == result["scanned"], result
            assert result["courseTotal"] == result["courseScanned"], result
            assert result["songs"] >= 1, result
            return result

        def key(name):
            page.keyboard.press(name, delay=80)
            page.wait_for_timeout(350)

        def native_switch():
            # Exercise the exact route reported by the user: native Title
            # -> Options -> OpenITG Options -> Theme -> Exit/confirm.
            page.locator("#canvas").focus()
            for _ in range(12):
                if page.evaluate("()=>openitgMenuState.choice") == 6:
                    break
                key("ArrowDown")
            assert page.evaluate("()=>openitgMenuState.choice") == 6
            key("Enter")
            wait_native("ScreenOptionsMenu")
            page.wait_for_function("()=>openitgOptionState?.screen==='ScreenOptionsMenu' && openitgOptionState.ready", timeout=15000)
            for _ in range(14):
                if page.evaluate("()=>openitgOptionState.name") == "OpenITG Options":
                    break
                key("ArrowDown")
            assert page.evaluate("()=>openitgOptionState.name") == "OpenITG Options"
            key("Enter")
            wait_native("ScreenOpenITGOptions")
            page.wait_for_function("()=>openitgOptionState?.screen==='ScreenOpenITGOptions' && openitgOptionState.ready", timeout=15000)
            assert page.evaluate("()=>openitgOptionState.name") == "Theme"
            for _ in range(14):
                if page.evaluate("()=>openitgOptionState.choice.toLowerCase()") == "itg2-legacy":
                    break
                key("ArrowRight")
            assert page.evaluate("()=>openitgOptionState.choice.toLowerCase()") == "itg2-legacy"
            page.screenshot(path=str(output/"native-theme-row.png"))
            for _ in range(20):
                if page.evaluate("()=>openitgOptionState.row===openitgOptionState.rows-1"):
                    break
                key("ArrowDown")
            key("Enter")
            page.wait_for_function("()=>new URL(location.href).searchParams.get('theme')==='itg2-legacy'", timeout=30000)

        for idx, theme in enumerate(themes):
            logs.clear()
            errors.clear()
            row = results[theme] = {"passed": False}
            try:
                # The first visit is cold. All subsequent changes go through
                # the exact user's visible control, not a synthetic theme mock.
                if idx == 0:
                    page.goto(url.rstrip("/") + "/?diagnostics=1&theme=home&holdcourses=1", wait_until="commit")
                elif idx == 1 and results["home"]["passed"]:
                    try:
                        native_switch()
                        row["native_switch"]=True
                    except Exception as e:
                        row["native_switch"]=False
                        row["native_switch_error"]=str(e)
                        # Record the failed native route and separately try
                        # cold boot to reveal remaining theme asset issues.
                        page.goto(url.rstrip("/") + "/?diagnostics=1&theme=itg2-legacy",wait_until="commit")
                else:
                    if not page.locator("#theme-picker").is_visible():
                        page.goto(url.rstrip("/") + "/?diagnostics=1&theme=home", wait_until="commit")
                        wait_native("ScreenTitleMenu")
                    page.locator("#theme-picker").select_option(theme)
                    page.wait_for_function("name=>new URL(location.href).searchParams.get('theme')===name", arg=theme, timeout=15000)
                wait_native("ScreenTitleMenu")
                assert page.evaluate("()=>Module.activeTheme").lower() == theme.lower()
                row["activeTheme"] = page.evaluate("()=>Module.activeTheme")
                assert page.locator("#library-progress").count()==0, "Catalog must use the native message bar"
                if not page.evaluate("()=>Module.libraryReady"):
                    page.wait_for_function("""()=>Module.libraryReady ||
                        /(?:Loading song library:.*song folders|Songs:.*playable; courses:)/.test(openitgPerformance.libraryMessageBar||'')""", timeout=30000)
                    if not page.evaluate("()=>Module.libraryReady"):
                        row["progress"] = page.evaluate("()=>openitgPerformance.libraryMessageBar")
                        assert "/" in row["progress"], row
                        page.locator("#canvas").screenshot(path=str(output / (theme+"-progress.png")))
                if idx==0:
                    page.wait_for_function("()=>window.openitgHeldCourseTask && Module.songLibraryReady && !Module.libraryReady",timeout=60000)
                    assert not page.evaluate("()=>!!window.openitgHeldSongScan"), "Public song index attempted a per-song scan"
                    index=page.evaluate("()=>openitgPerformance.catalogIndex")
                    assert index["used"] and not index["fallback"] and index["startupAssetReads"]==0,index
                    row["compact_catalog"]=index
                    # Options must be usable while the course catalog is held.
                    page.locator("#canvas").focus()
                    for _ in range(12):
                        if page.evaluate("()=>openitgMenuState.choice")==6:break
                        key("ArrowDown")
                    assert page.evaluate("()=>openitgMenuState.choice")==6
                    key("Enter")
                    wait_native("ScreenOptionsMenu")
                    assert page.evaluate("()=>!Module.libraryReady"), "Options waited for catalog"
                    row["options_while_pending"]=True
                    key("Escape")
                    wait_native("ScreenTitleMenu")
                    for _ in range(12):
                        if page.evaluate("()=>openitgMenuState.choice")==0:break
                        key("ArrowUp")
                    assert page.evaluate("()=>openitgMenuState.choice")==0
                else:
                    row["library"] = wait_library()
                page.locator("#canvas").screenshot(path=str(output / (theme+"-title.png")))
                # An actual native keypress must reach another native screen
                # without a trap, proving the new theme is interactive.
                page.locator("#canvas").focus()
                page.keyboard.press("Enter", delay=80)
                page.wait_for_function("""()=>window.openitgPagesError || !document.querySelector('#launch-error').hidden ||
                    (Module.gameScreen && Module.gameScreen!=='ScreenTitleMenu')""", timeout=45000)
                assert not page.evaluate("()=>window.openitgPagesError || !document.querySelector('#launch-error').hidden"), logs[-30:]
                row["next_screen"] = page.evaluate("()=>Module.gameScreen")
                page.wait_for_timeout(1200)
                assert not errors, errors
                page.locator("#canvas").screenshot(path=str(output / (theme+"-next.png")))
                assert row["next_screen"] == "ScreenSelectStyle2", row
                page.wait_for_function("()=>openitgMenuState?.screen==='ScreenSelectStyle2' && openitgMenuState.ready", timeout=20000)
                key("Enter")
                wait_native("ScreenSelectMusic")
                page.wait_for_function("()=>window.openitgWheelSelection && window.openitgSongChoice && !openitgSongChoice.transitioning", timeout=30000)
                row["song_select"] = True
                if idx==0:
                    assert page.evaluate("()=>Module.songLibraryReady && !Module.libraryReady"), "Song selection waited for full catalog"
                    row["song_select_while_pending"]=True
                    page.locator("#canvas").screenshot(path=str(output/"native-early-song-selection.png"))
                    page.evaluate("""()=>{window.openitgHoldCourses=false;
                        const u=new URL(location.href);u.searchParams.delete('holdcourses');
                        history.replaceState(null,'',u.href);}""")
                    row["library"]=wait_library()
                page.locator("#canvas").screenshot(path=str(output / (theme+"-song-select.png")))
                row["theme_textures"] = sorted(set(m["text"].split("'")[1] for m in logs
                    if "RageBitmapTexture: Loaded '" in m["text"] and ("/Themes/"+theme+"/").lower() in m["text"].lower()))
                if idx!=0:assert row["theme_textures"], "No native artwork loaded from selected theme"
                assert not errors, errors
                key("Escape")
                row["passed"] = row.get("native_switch", True)
                # Return via the native Back action. If a legacy screen has
                # another back route, the visible picker remains the safe
                # way back on title/options; reload the selected title to test it.
                page.keyboard.press("Escape", delay=80)
                try:
                    wait_native("ScreenTitleMenu", timeout=8000)
                except Exception:
                    page.reload(wait_until="commit")
                    wait_native("ScreenTitleMenu")
            except Exception as exc:
                row["passed"] = False
                row["failure"] = str(exc)
                try:
                    row["screen"] = page.evaluate("()=>window.Module?.gameScreen")
                    row["fatal"] = page.evaluate("()=>window.openitgPagesError || document.querySelector('#launch-error-message')?.textContent")
                    page.screenshot(path=str(output / (theme+"-failure.png")), timeout=5000)
                except Exception:
                    pass
            finally:
                row["errors"] = errors[:]
                (output / (theme+"-console.json")).write_text(json.dumps(logs, indent=2))
                print("Theme verification:", theme, json.dumps(row), flush=True)
        browser.close()
    (output / "themes.json").write_text(json.dumps(results, indent=2))
    assert all(r["passed"] for r in results.values()), "One or more theme routes failed"


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--site", type=Path)
    parser.add_argument("--url", default="https://broskbenny.github.io/openitg/")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    faulthandler.dump_traceback_later(600, exit=True)
    if args.site:
        site = args.site.resolve()
        assert (site / "index.html").is_file()
        with ThreadingHTTPServer(("127.0.0.1", 0), partial(SimpleHTTPRequestHandler, directory=site.parent)) as server:
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                run(f"http://127.0.0.1:{server.server_port}/{site.name}/", args.output)
            finally:
                server.shutdown()
                thread.join(timeout=5)
    else:
        run(args.url, args.output)
    faulthandler.cancel_dump_traceback_later()
