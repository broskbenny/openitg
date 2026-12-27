"""Repeatable black-box playtest of the actual public GitHub Pages deployment."""
import argparse
import faulthandler
import json
from pathlib import Path
import time
import threading
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse

from playwright.sync_api import sync_playwright
from gameplay_browser import require_native_banner


def run(url, output, skip_frame_pacing_gates=False):
    output.mkdir(parents=True, exist_ok=True)
    records, responses, failed, errors = [], [], [], []
    result = {"url": url, "passed": False}
    result["frame_pacing_gates_enabled"] = not skip_frame_pacing_gates
    started = time.monotonic()
    with sync_playwright() as pw:
        browser = pw.chromium.launch(headless=False, args=[
            "--no-sandbox", "--disable-dev-shm-usage", "--use-gl=angle",
            "--use-angle=swiftshader", "--enable-unsafe-swiftshader"])
        page = browser.new_page(viewport={"width": 1280, "height": 960})
        def on_console(m):
            records.append({"type": m.type, "text": m.text})
            if m.type == "error" or any(term in m.text for term in
                ("Browser video decoder:", "Browser movie retirement queued:",
                 "pthread_create", "MovieTexture_FFMpeg::MovieTexture_FFMpeg(")):
                # Preserve the last native stage if a blocked browser cannot
                # finish the normal evidence writer.
                print(m.text, flush=True)
        page.on("console", on_console)
        page.on("pageerror", lambda e: errors.append(str(e)))
        page.on("response", lambda r: responses.append({
            "url": r.url, "status": r.status,
            "from_service_worker": r.from_service_worker}))
        page.on("requestfailed", lambda r: failed.append({"url": r.url, "error": r.failure}))
        def diagnostic():
            return page.evaluate("() => window.openitgDiagnostics || {}")
        def wait_screen(name, timeout=60000):
            page.wait_for_function(
                "(name) => window.openitgPagesError || window.openitgDiagnostics?.screen === name",
                arg=name, timeout=timeout)
            assert not page.evaluate("() => window.openitgPagesError || null"), records[-20:]
            # The screen name changes before its native transition accepts input.
            page.wait_for_timeout(1200)
        def key(name):
            page.keyboard.press(name, delay=80)
            page.wait_for_timeout(500)
        def picture(name):
            page.locator("#canvas").screenshot(path=str(output / (name + ".png")), timeout=15000)
        try:
            page.goto(url.rstrip("/") + "/?diagnostics=1", timeout=60000)
            wait_screen("ScreenTitleMenu", 180000)
            result["startup_seconds"] = round(time.monotonic() - started, 2)
            result["startup_performance"] = page.evaluate("() => window.openitgPerformance?.startup || null")
            if result["startup_performance"]:
                assert page.evaluate("() => document.querySelector('#boot').hidden && !document.querySelector('header')")
                assert page.evaluate("expected => location.pathname === expected",urlparse(url).path.rstrip("/")+"/")
            result["engine_download"] = page.evaluate("() => window.openitgEngineDownload")
            assert result["engine_download"]["verified"], "Unverified WASM download"
            assert page.evaluate("() => crossOriginIsolated"), "Missing isolation"
            result["native_pack_cache"] = page.evaluate("() => openitgStaticChunks.size")
            assert result["native_pack_cache"] > 0, "No native pack reads"
            result["library"] = page.evaluate("""() => {
                const m = openitgPages.manifest;
                return {version:m.version, files:Object.keys(m.files).length,
                    songs:m.rows.filter(r => r[0] === 'content' && r[1].startsWith('Songs/') &&
                        /[.](sm|dwi)$/i.test(r[1])).map(r => r[1])};
            }""")
            assert result["library"]["songs"], "Empty song library"
            page.wait_for_function("() => openitgPages.pending === 0", timeout=60000)
            assert page.evaluate("() => !openitgPages.error"), "Native state save failed"
            result["state"] = page.evaluate("""async () =>
                (await (await fetch('./api/manifest')).json()).filter(r => r[0] === 'state').map(r => r[1])""")
            assert any(n.startswith("Data/") for n in result["state"]), "No saved native data"
            picture("title")
            print("Repository playtest: title ready", flush=True)
            # Exercise the native menu, not a synthetic HTML representation.
            page.locator("#canvas").focus()
            key("Enter")
            wait_screen("ScreenSelectStyle2")
            key("ArrowRight")
            key("Enter")
            wait_screen("ScreenSelectMusic")
            result["players"] = diagnostic().get("players")
            assert any(result["players"]), "No active player"
            # Play the user's actual song when published, not merely the
            # generated chart. Expand its native group with ordinary keys.
            target = "Songs/SJ/Now U Do/"
            assert any(p.startswith(target) for p in result["library"]["songs"]), "Required repository song missing"
            if any(p.startswith(target) for p in result["library"]["songs"]):
                def selected():
                    return diagnostic().get("songDir", "").lstrip("/")
                group = target.split("/")[1]
                for _ in range(40):
                    if selected().rstrip("/") == target.rstrip("/"):
                        break
                    section = page.evaluate("() => window.openitgWheelSelection?.section || ''")
                    if section == group:
                        key("Enter")
                        page.wait_for_timeout(600)
                    key("ArrowRight")
                assert selected().rstrip("/") == target.rstrip("/"), "Uploaded song was not selected"
                page.wait_for_timeout(2000)
                result["selected_song"] = selected()
                result["uploaded_banner_route"] = require_native_banner(
                    page, records, target + "Now U Do-banner.png")
                result["uploaded_banner_ready"] = True
            picture("song-select")
            print("Repository playtest: selected song; starting gameplay", flush=True)
            # Start once; repeated Start after asynchronous acceptance opens
            # player options rather than confirming the same song.
            page.wait_for_function("() => window.openitgSongChoice && !openitgSongChoice.transitioning && !openitgSongChoice.pending && !openitgSongChoice.chosen",timeout=60000)
            page.keyboard.press("Enter",delay=80)
            wait_screen("ScreenGameplay", 90000)
            print("Repository playtest: gameplay entered", flush=True)
            page.wait_for_function("() => openitgDiagnostics.music > 0.3", timeout=30000)
            result["playing_song"] = diagnostic().get("songDir", "").lstrip("/")
            if result.get("selected_song"):
                assert result["playing_song"].rstrip("/") == result["selected_song"].rstrip("/"), "Played the wrong song"
                assert any("RageSound::LoadSound(" in m["text"] and "/Songs/SJ/Now U Do/music.mp3" in m["text"]
                           for m in records), "Native MP3 load missing"
            initial = diagnostic()["music"]
            pcm = page.evaluate("() => openitgAudio.nonzeroFrames")
            baseline=page.evaluate("() => ({audio:openitgAudio.snapshot(),io:{...openitgPerformance.io},shared:openitgPages.sharedPack.snapshot()})")
            key("ArrowLeft")
            # Measure sustained real repository-song playback rather than a
            # few initial frames. Retain every native interval since gameplay
            # began, including startup; no trimming of slow frames.
            page.wait_for_function("initial => openitgDiagnostics.screen==='ScreenGameplay' && openitgDiagnostics.music>=initial+15",arg=initial,timeout=45000)
            result["gameplay"] = {
                "clock_advance": diagnostic()["music"] - initial,
                "pcm_frames": page.evaluate("() => openitgAudio.nonzeroFrames") - pcm,
                "audio_state": page.evaluate("() => openitgAudio.context.state"),
                "input_events": diagnostic().get("inputs", []),
            }
            assert result["gameplay"]["clock_advance"] > 1, "Song clock stalled"
            assert result["gameplay"]["pcm_frames"] > 22050, "No sustained song audio"
            assert result["gameplay"]["audio_state"] == "running"
            picture("gameplay")
            result["performance"] = page.evaluate("() => window.openitgPerformance || null")
            g=result["performance"]["gameplay"]
            # The imported library restores many previously missing movie
            # references in the real chart. Its background actors must not
            # reserve all of the shared pthread pool during song setup.
            movies=result["performance"].get("movieWorkers")
            if movies:
                assert movies["peak"] <= 4, movies
                assert movies["blockingJoins"] == 0, movies
                assert movies["active"] == movies["started"]-movies["joined"], movies
            print("Repository playtest: sustained gameplay verified", flush=True)
            result["frame_acceptance"]={"fps":1000*g["frames"]/g["elapsedMs"],
                "over50_fraction":g["over50ms"]/g["frames"],"max_ms":g["maxGapMs"]}
            after=page.evaluate("() => ({audio:openitgAudio.snapshot(),io:{...openitgPerformance.io},shared:openitgPages.sharedPack.snapshot(),heap:Module.HEAPU8.buffer.byteLength})")
            result["active_delivery"]={"before":baseline,"after":after}
            if not skip_frame_pacing_gates:
                assert result["frame_acceptance"]["fps"]>=28 and result["frame_acceptance"]["over50_fraction"]<0.02,result["frame_acceptance"]
            else:
                print("Frame-pacing gates disabled; retaining measured metrics.")
            assert after["audio"]["missing"]==baseline["audio"]["missing"]
            assert after["audio"]["sourceUnderruns"]==baseline["audio"]["sourceUnderruns"]
            assert after["io"]["mainGameplayMisses"]==baseline["io"]["mainGameplayMisses"]
            # A large legacy video set may require ordinary off-thread
            # range delivery. Keep the strict no-unreserved-audio/other
            # worker-read gate; video reads do not hold the sound mutex.
            def nonvideo_misses(s):
                return s.get("workerNonVideoNetworkMisses",
                             s["workerNetworkMisses"]-s.get("workerVideoNetworkMisses",0))
            assert nonvideo_misses(after["shared"])==nonvideo_misses(baseline["shared"])
            assert not any("Browser optional movie unavailable:" in m["text"]
                           for m in records), "A restored background movie could not decode"
            assert after["heap"]<=256*1024*1024
            result["native_pack_requests"] = [
                r for r in responses if "/packs/" in urlparse(r["url"]).path]
            assert result["native_pack_requests"], "No observed static asset responses"
            result["native_pack_request_count"] = len(result["native_pack_requests"])
            # Check the repository song separately from native menu selection:
            # fetch every published chart/graphics/audio file in <=256 KiB
            # ranges, verify the manifest hash, then decode its audio bytes.
            # Do this AFTER gameplay so the probe cannot warm the game cache.
            result["repository_song"] = page.evaluate("""async () => {
                const m = openitgPages.manifest;
                const charts = m.rows.filter(r => r[0] === 'content' &&
                    r[1].startsWith('Songs/') && /[.](sm|dwi)$/i.test(r[1]) &&
                    !r[1].startsWith('Songs/Browser Verification/'));
                const preferred = charts.find(r => r[1].startsWith('Songs/SJ/Now U Do/')) || charts[0];
                if (!preferred) return {present:false, files:[]};
                const dir = preferred[1].slice(0, preferred[1].lastIndexOf('/') + 1);
                const files = m.rows.filter(r => r[0] === 'content' && r[1].startsWith(dir) &&
                    r[2] > 0 && /[.](sm|dwi|ogg|mp3|wav|png|jpg|jpeg|avi|mpg|mpeg|mp4)$/i.test(r[1]));
                const result = {present:true, directory:dir, files:[], audio:[]};
                for (const row of files) {
                    const [, name, size, hash] = row;
                    const path = './content/' + name.split('/').map(encodeURIComponent).join('/');
                    const bytes = new Uint8Array(size);
                    let ranges = 0;
                    for (let start=0; start<size; start+=262144) {
                        const end = Math.min(start+262144,size)-1;
                        const r = await fetch(path,{headers:{Range:'bytes='+start+'-'+end}});
                        if (r.status !== 206 || r.headers.get('Content-Range') !== 'bytes '+start+'-'+end+'/'+size)
                            throw Error('Bad content range: '+name);
                        const data = await r.arrayBuffer();
                        if (data.byteLength !== end-start+1) throw Error('Truncated content: '+name);
                        bytes.set(new Uint8Array(data),start); ranges++;
                    }
                    const digest = new Uint8Array(await crypto.subtle.digest('SHA-256',bytes));
                    const actual = new DataView(digest.buffer).getUint32(0,false)%2147483647;
                    if (actual !== hash) throw Error('Content hash mismatch: '+name);
                    result.files.push({path:name,size,ranges,sha256:Array.from(digest,
                        b=>b.toString(16).padStart(2,'0')).join('')});
                    if (/[.](ogg|mp3|wav)$/i.test(name)) {
                        const audio = await openitgAudio.context.decodeAudioData(bytes.buffer);
                        result.audio.push({path:name,duration:audio.duration,channels:audio.numberOfChannels});
                    }
                }
                return result;
            }""")
            if result["repository_song"]["present"]:
                assert result["repository_song"]["audio"], "Uploaded song audio missing"
            assert not errors, errors
            result["passed"] = True
        except Exception as e:
            result["failure"] = str(e)
            try:
                result["last_diagnostics"] = diagnostic()
                page.screenshot(path=str(output / "failure.png"), timeout=10000)
            except Exception:
                pass
            raise
        finally:
            result["elapsed_seconds"] = round(time.monotonic() - started, 2)
            result["errors"] = errors
            (output / "result.json").write_text(json.dumps(result, indent=2))
            (output / "network.json").write_text(json.dumps({"responses":responses,"failed":failed}, indent=2))
            (output / "console.json").write_text(json.dumps(records, indent=2))
            print(json.dumps({k:v for k,v in result.items()
                              if k not in ("last_diagnostics", "native_pack_requests")}, indent=2))
            browser.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--url", default="https://broskbenny.github.io/openitg/")
    parser.add_argument("--site", type=Path, help="Serve the exact packaged release before deployment")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--skip-frame-pacing-gates", action="store_true",
                        help="Record frame-pacing metrics without enforcing performance thresholds")
    args = parser.parse_args()
    # Playwright's synchronous evaluate can wait forever if the browser
    # main thread deadlocks. Fail within six minutes, with a Python stack
    # and the last printed native stage, rather than consuming the job.
    faulthandler.dump_traceback_later(360, exit=True)
    if args.site:
        site=args.site.resolve()
        assert (site/"index.html").is_file(),site
        with ThreadingHTTPServer(("127.0.0.1",0),partial(SimpleHTTPRequestHandler,directory=site.parent)) as server:
            thread=threading.Thread(target=server.serve_forever,daemon=True)
            thread.start()
            try:run(f"http://127.0.0.1:{server.server_port}/{site.name}/",args.output,args.skip_frame_pacing_gates)
            finally:
                server.shutdown()
                thread.join(timeout=5)
    else:run(args.url, args.output,args.skip_frame_pacing_gates)
    faulthandler.cancel_dump_traceback_later()
