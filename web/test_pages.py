"""Verify the Pages demo on a plain static host, under a repository subpath."""
import argparse
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import shutil
import tempfile
import threading

from playwright.sync_api import sync_playwright
from gameplay_browser import audio_stall_probe, FIRST_BEAT, TAP_COUNT
from prepare_pages import confirm_fixture_song


def run(site, output):
    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        shutil.copytree(site, root / "openitg")
        # No Python range API or isolation headers: this is a static-only host.
        (root / "openitg" / "probe.html").write_text("<!doctype html><title>Pages probe</title>")
        # Server-side pack outage applies to Window, workers and SW alike.
        # Keep state endpoints available; exercise actual native media reads.
        delivery = {"blocked": False, "attempts": []}
        class AdversePackHost(SimpleHTTPRequestHandler):
            def do_GET(self):
                if delivery["blocked"] and self.path.startswith("/openitg/packs/"):
                    delivery["attempts"].append(self.path)
                    self.send_error(503, "Test pack delivery outage")
                    return
                super().do_GET()
        with ThreadingHTTPServer(("127.0.0.1", 0), partial(AdversePackHost, directory=root)) as server:
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            errors, records, result = [], [], {}
            try:
                with sync_playwright() as pw:
                    browser = pw.chromium.launch(headless=False, args=[
                        "--no-sandbox", "--disable-dev-shm-usage", "--use-gl=angle",
                        "--use-angle=swiftshader", "--enable-unsafe-swiftshader"])
                    page = browser.new_page(viewport={"width":1280, "height":960})
                    page.on("pageerror", lambda e: errors.append(str(e)))
                    page.on("console", lambda m: records.append({"type":m.type, "text":m.text}))
                    base = f"http://127.0.0.1:{server.server_port}/openitg/"
                    page.goto(base + "probe.html")
                    assert not page.evaluate("() => crossOriginIsolated")
                    page.evaluate("async () => { await navigator.serviceWorker.register('./pages-sw.js'); await navigator.serviceWorker.ready; }")
                    page.wait_for_function("() => !!navigator.serviceWorker.controller")
                    page.reload()
                    assert page.evaluate("() => crossOriginIsolated")
                    result["filesystem"] = page.evaluate("""async () => {
                        const manifest = await (await fetch('./api/manifest')).json();
                        const original = manifest.find(r => r[0] === 'content' &&
                            r[1] === 'Songs/Browser Verification/Clock Test/clock.ogg');
                        if (!original) throw Error("Imported song missing from native manifest");
                        const chart = manifest.find(r => r[0] === 'content' &&
                            r[1] === 'Songs/Browser Verification/Clock Test/clock.sm');
                        if (!chart || !chart[3] || !original[3]) throw Error("Missing song cache hash");
                        const chartResponse = await fetch('./content/' + chart[1].split('/').map(encodeURIComponent).join('/'),
                            {headers:{Range:'bytes=0-' + (chart[2]-1)}});
                        const chartText = await chartResponse.text();
                        if (!chartText.includes('#TITLE:Browser Clock Test;') || !chartText.includes('#MUSIC:clock.ogg;'))
                            throw Error("Imported native chart was altered");
                        const url = './content/' + original[1].split('/').map(encodeURIComponent).join('/');
                        const data = await fetch(url, {headers:{Range:'bytes=0-3'}});
                        const forbidden = await fetch(url, {method:'PUT',body:'bad'});
                        const write = await fetch('./state/Probe/data.bin', {method:'PUT',body:new Uint8Array([239,187,191,0,128,255])});
                        const read = await fetch('./state/Probe/data.bin?encoding=base64', {headers:{Range:'bytes=0-5'}});
                        const move = await fetch('./api/move', {method:'POST',headers:{'Content-Type':'application/json'},
                            body:JSON.stringify({from:'Probe/data.bin',to:'Probe/saved.bin'})});
                        return {contentRange:data.headers.get('Content-Range'), contentStatus:data.status,
                            contentLength:(await data.clone().arrayBuffer()).byteLength,
                            audioHeader:await data.text(), readOnly:forbidden.status,
                            write:write.status, encoded:await read.text(), move:move.status};
                    }""")
                    f = result["filesystem"]
                    assert f["contentStatus"] == 206 and f["contentLength"] == 4 and f["audioHeader"] == "OggS" and f["readOnly"] == 405, f
                    assert f["write"] == f["move"] == 204 and f["encoded"] == "77u/AID/", f
                    page.reload()
                    assert page.evaluate("""async () => {
                        const r = await fetch('./state/Probe/saved.bin', {headers:{Range:'bytes=0-5'}});
                        return JSON.stringify([...new Uint8Array(await r.arrayBuffer())]) === '[239,187,191,0,128,255]';
                    }""")
                    assert page.evaluate("async () => (await fetch('./state/Probe/saved.bin',{method:'DELETE'})).status") == 204
                    # Test a truly fresh first visit, with no registered worker or saved state.
                    page.context.close()
                    page = browser.new_page(viewport={"width":1280, "height":960})
                    page.on("pageerror", lambda e: errors.append(str(e)))
                    page.on("console", lambda m: records.append({"type":m.type, "text":m.text}))
                    navigations = []
                    page.on("framenavigated", lambda frame: navigations.append(frame.url) if frame == page.main_frame else None)
                    import time
                    # Apply a reproducible constrained link only for cold startup.
                    # Never alter chart timing or the scored gameplay fixture.
                    cdp = page.context.new_cdp_session(page)
                    cdp.send("Network.enable")
                    link = {"offline":False,"latency":80,
                            "downloadThroughput":3*1024*1024,"uploadThroughput":1024*1024}
                    cdp.send("Network.emulateNetworkConditions", link)
                    cold_start = time.monotonic()
                    page.goto(base + "?diagnostics=1", wait_until="commit")
                    page.wait_for_function("() => window.openitgDiagnostics?.screen === 'ScreenTitleMenu' || window.openitgPagesError", timeout=180000)
                    assert not page.evaluate("() => window.openitgPagesError || null"), records[-20:]
                    assert page.evaluate("() => crossOriginIsolated")
                    assert page.evaluate("() => new URL(location.href).pathname.endsWith('/openitg/')")
                    assert page.evaluate("() => document.querySelector('#boot').hidden && !document.querySelector('header')")
                    assert page.evaluate("() => document.querySelector('#stage').getBoundingClientRect().height === innerHeight")
                    result["cold_title_wall_ms"] = round((time.monotonic()-cold_start)*1000)
                    assert page.evaluate("() => Module.libraryReady === false"), "Native title did not precede catalog readiness"
                    page.locator("#canvas").screenshot(path=str(output / "progressive-title.png"))
                    title_io = page.evaluate("() => ({...openitgPerformance.io})")
                    page.wait_for_function("() => Module.libraryReady === true", timeout=180000)
                    result["library_ready_wall_ms"] = round((time.monotonic()-cold_start)*1000)
                    result["library"] = page.evaluate("() => ({...openitgPerformance.library, tasks:Object.keys(openitgPages.libraryTraces).length})")
                    assert result["library"]["songs"] >= 1 and result["library"]["tasks"] >= 3, result["library"]
                    print("Native progressive readiness:", json.dumps({
                        "title_ms":result["cold_title_wall_ms"],"library_ms":result["library_ready_wall_ms"],
                        "title_io":title_io,"library":result["library"]}), flush=True)
                    result["cold_link"] = link
                    result["startup_prefetch"] = page.evaluate("""() => ({
                        published:openitgPages.manifest.startupChunks,planned:openitgPages.startupPlan,
                        read:openitgPages.startupChunks,io:{...openitgPerformance.io}
                    })""")
                    plan = result["startup_prefetch"]
                    assert 0 < len(plan["published"]) <= 24
                    assert plan["planned"][:len(plan["published"])] == plan["published"]
                    assert set(plan["published"]) & set(plan["read"]), "Published startup trace did not match native reads"
                    startup = page.evaluate("() => ({...openitgPerformance.startup})")
                    assert 0 <= startup["readyPublishedChunks"] <= len(plan["published"])
                    assert 0 <= startup["readyChunks"] <= startup["plannedChunks"] <= 24
                    assert startup["coreDependencyWaitMs"] >= 0
                    assert startup["readyPublishedChunks"] == len(plan["published"]), startup
                    print("Cold startup measured:", json.dumps({
                        "wall_ms":result["cold_title_wall_ms"],"link":link,
                        "startup":startup,"prefetch":plan}), flush=True)
                    cdp.send("Network.emulateNetworkConditions",
                             {"offline":False,"latency":0,"downloadThroughput":-1,"uploadThroughput":-1})
                    cdp.detach()
                    result["entry_navigations"] = navigations[:]
                    assert all(url == base + "?diagnostics=1" for url in navigations), navigations
                    assert len(navigations) == 2, "First visit must isolate with one same-URL reload"
                    result["startup_performance"] = page.evaluate("() => openitgPerformance.startup")
                    assert result["startup_performance"]["firstNativeFrameMs"] > 0
                    assert any("Browser render pixels: strip=1 normal=1 additive=1 no-color=1 mask=1 light=1 GL=1"
                               in m["text"] for m in records), "Native framebuffer regression: " + str([m for m in records if "Browser render pixels:" in m["text"]])
                    result["render_pixel_checks"] = True
                    assert any("Browser render extended: emission=1 reset=1 texture=1 glow=1 alpha-mask=1 update=1 line=1" in m["text"] for m in records), "Extended framebuffer regression: " + str([m for m in records if "Browser render extended:" in m["text"]])
                    result["render_extended_checks"] = True
                    assert any("Browser surface fixtures: gray1=1 gray16=1 palette=1 copy=1 bmp4=1 bmp-rows=1 gif=1 truncated=1 padding=1 edge=1" in m["text"] for m in records), "Native image fixture regression: " + str([m for m in records if "Browser surface fixtures:" in m["text"]])
                    result["surface_fixture_checks"] = True
                    assert any("Browser geometry checks: mesh-local=1 batch=1 GL=1" in m["text"] for m in records), "Native geometry regression: " + str([m for m in records if "Browser geometry checks:" in m["text"]])
                    result["geometry_checks"] = True
                    assert any("Browser outline checks: width=1 interior=1 cull=1 fill=1 GL=1" in m["text"] for m in records), "Polygon outline regression: " + str([m for m in records if "Browser outline checks:" in m["text"]])
                    result["outline_checks"] = True
                    for check in ("Browser sampling fixtures: jpeg=1 gray-jpeg=1 packed=1 alpha-resize=1 names=1 cache=1","Browser sampler checks: palette-gpu=1 point=1 linear=1 mip-update=1 GL=1"):
                        assert any(check in m["text"] for m in records), "Texture sampling regression: " + str([m for m in records if "Browser sampling fixtures:" in m["text"] or "Browser sampler checks:" in m["text"]])
                    result["sampling_checks"] = True
                    for check in ("Browser model alpha: 1","Browser model checks: empty=1 advance=1 seek=1 state=1 normals=1"):
                        assert any(check in m["text"] for m in records), "Model regression: " + str([m for m in records if "Browser model " in m["text"]])
                    result["model_checks"] = True
                    assert any("Browser placeholder atlas: 1" in m["text"] for m in records), "Native placeholder atlas regression"
                    result["placeholder_atlas"] = True
                    assert any("Browser skinning checks: rest=1 animate=1 restart=1 reverse=1 reordered=1 immutable=1" in m["text"] for m in records), "Skinning regression: " + str([m for m in records if "Browser skinning checks:" in m["text"]])
                    result["skinning_checks"] = True
                    assert any("Browser sprite checks: rotated-crop=1 glow=1 fade-corner=1" in m["text"] for m in records), "Sprite regression: " + str([m for m in records if "Browser sprite checks:" in m["text"]])
                    result["sprite_checks"] = True
                    assert any("Browser font checks: spacing=1 range=1 atlas=1 alpha=1" in m["text"] for m in records), "Font regression: " + str([m for m in records if "Browser font checks:" in m["text"]])
                    result["font_checks"] = True
                    assert not any("WebGL: INVALID_ENUM" in m["text"] for m in records), "Unsupported WebGL enum during startup"
                    result["engine_download"] = page.evaluate("() => window.openitgEngineDownload")
                    assert result["engine_download"]["verified"], "Engine chunk verification missing"
                    assert page.evaluate("() => openitgStaticChunks.size > 0"), "Native engine did not read direct static packs"
                    page.wait_for_function("() => openitgPages.pending === 0", timeout=60000)
                    assert page.evaluate("() => !openitgPages.error"), "Native state persistence failed"
                    result["native_state"] = page.evaluate("""async () =>
                        (await (await fetch('./api/manifest')).json()).filter(r => r[0] === 'state').map(r => r[1])""")
                    assert any(p.startswith("Data/") for p in result["native_state"]), "Native state was not saved"
                    published_cache = page.evaluate("""() => Object.keys(openitgPages.manifest.files)
                        .filter(p => /^Cache\/(?:index\.cache|banners\.cache|Songs\/[0-9]+|Banners\/[0-9]+)$/i.test(p))""")
                    assert "Cache/index.cache" in published_cache and any(p.startswith("Cache/Songs/") for p in published_cache)
                    assert "Cache/banners.cache" in published_cache and any(p.startswith("Cache/Banners/") for p in published_cache)
                    assert not any(p.lower().startswith(("cache/songs/", "cache/banners/")) or
                                   p.lower() in ("cache/index.cache", "cache/banners.cache")
                                   for p in result["native_state"]), "Published native cache was regenerated on cold launch"
                    result["local_course_cache_files"] = sum(
                        p.lower().startswith("cache/courses/") for p in result["native_state"])
                    result["published_native_cache"] = published_cache
                    # Prove a real Wasm pthread can consume a Window-published
                    # chunk without a private-cache or network fallback. Use
                    # the original imported Ogg bytes and verify a range hash.
                    result["shared_pack_probe"] = page.evaluate("""async () => {
                        const pages=openitgPages,m=pages.manifest,shared=pages.sharedPack;
                        if(!shared)throw Error("Native shared pack unavailable");
                        const [start,size]=m.files["Songs/Browser Verification/Clock Test/clock.ogg"];
                        const index=Math.floor(start/m.chunkSize),offset=start%m.chunkSize;
                        const count=Math.min(size,4096,m.chunkSize-offset);
                        const response=await fetch("packs/"+m.version+"/"+index+".bin");
                        if(!response.ok)throw Error("Shared cache probe fetch failed");
                        const bytes=new Uint8Array(await response.arrayBuffer());
                        if(shared.publish(index,bytes.subarray(0,bytes.length-1),2))
                            throw Error("Truncated shared cache chunk accepted");
                        if(!shared.publish(index,bytes,2))throw Error("Shared chunk publication failed");
                        let hash=2166136261;
                        for(const byte of bytes.subarray(1+offset,1+offset+count))
                            hash=Math.imul(hash^byte,16777619)>>>0;
                        const before=shared.snapshot();
                        if(Module._OpenITGSharedPackProbe(start,count,hash)!==-1)
                            throw Error("Could not start native shared-cache probe");
                        return {before,count};
                    }""")
                    page.wait_for_function("() => Module._OpenITGSharedPackProbe(0,0,0)!==-1", timeout=15000)
                    assert page.evaluate("() => Module._OpenITGSharedPackProbe(0,0,0)") == 1, "Native worker shared-range bytes differ or cache missed"
                    result["shared_pack_probe"]["after"] = page.evaluate("() => openitgPages.sharedPack.snapshot()")
                    shared_probe = result["shared_pack_probe"]
                    assert shared_probe["after"]["workerHits"] > shared_probe["before"]["workerHits"], shared_probe
                    assert shared_probe["after"]["capacityBytes"] == 16*1024*1024
                    page.locator("#canvas").screenshot(path=str(output / "title.png"))
                    def key(name):
                        page.keyboard.press(name, delay=80)
                        page.wait_for_timeout(500)
                    key("Enter")
                    page.wait_for_function("() => window.openitgDiagnostics?.screen === 'ScreenSelectStyle2'", timeout=60000)
                    page.wait_for_timeout(1200)
                    key("ArrowRight")
                    key("Enter")
                    page.wait_for_function("() => window.openitgDiagnostics?.screen === 'ScreenSelectMusic'", timeout=60000)
                    page.wait_for_timeout(1200)
                    assert page.evaluate("() => window.openitgDiagnostics.players") == [True, True]
                    assert any("Browser cached banner ready:" in m["text"] and "clock-banner.png" in m["text"]
                               for m in records), "Native banner texture was not uploaded"
                    page.locator("#canvas").screenshot(path=str(output / "song-select.png"))
                    # Constrain the link during confirmed selection and stage
                    # preparation. Do not remove it before gameplay readiness.
                    play_link = page.context.new_cdp_session(page)
                    play_link.send("Network.enable")
                    play_link.send("Network.emulateNetworkConditions", {
                        "offline":False,"latency":180,"downloadThroughput":768*1024,
                        "uploadThroughput":256*1024})
                    transition_before = page.evaluate("() => ({...openitgPerformance.io})")
                    assert page.evaluate("() => openitgPages.manifest.screenChunks.ScreenGameplay.length > 0")
                    select_start = time.monotonic()
                    confirm_fixture_song(page)
                    try:
                        page.wait_for_function("() => window.openitgDiagnostics?.screen === 'ScreenGameplay' && window.openitgDiagnostics.music > 0.3", timeout=90000)
                    except Exception:
                        result["transition_failure"] = page.evaluate("""() => ({
                            screen:Module.gameScreen, choice:window.openitgSongChoice,
                            wheel:window.openitgWheelSelection, io:openitgPerformance.io,
                            shared:openitgPages.sharedPack.snapshot(),
                            pinned:openitgPages.pinnedPack?.snapshot()})""")
                        print("Stage transition failure:",json.dumps(result["transition_failure"]),flush=True)
                        page.locator("#canvas").screenshot(path=str(output / "transition-failure.png"))
                        raise
                    result["gameplay_ready_wall_ms"] = round((time.monotonic()-select_start)*1000)
                    result["song_preparation"] = page.evaluate("() => openitgPerformance.io.songPreparation")
                    assert result["song_preparation"]["ready"], result["song_preparation"]
                    assert result["song_preparation"]["coverage"] == "complete-directory", result["song_preparation"]
                    assert 0 < result["song_preparation"]["reservedChunks"] <= 32
                    assert result["song_preparation"]["routeChunks"] > 0
                    assert result["song_preparation"]["reservedRouteChunks"] == result["song_preparation"]["routeChunks"]
                    transition_after = page.evaluate("() => ({...openitgPerformance.io})")
                    result["transition_io"] = {"misses":transition_after["mainMisses"]-transition_before["mainMisses"],
                        "wait_ms":transition_after["mainWaitMs"]-transition_before["mainWaitMs"],
                        "screen_preparation":transition_after.get("screenPreparation"),
                        "screen_misses":transition_after.get("screenMisses")}
                    print("Confirmed stage transition:",json.dumps(result["transition_io"]),flush=True)
                    assert result["transition_io"]["misses"] == 0, result["transition_io"]
                    result["pinned_before"] = page.evaluate("() => openitgPages.pinnedPack.snapshot()")
                    assert result["pinned_before"]["capacityBytes"] == 32*1024*1024
                    baseline = page.evaluate("() => ({audio:openitgAudio.snapshot(),io:{...openitgPerformance.io},shared:openitgPages.sharedPack.snapshot()})")
                    # Disconnect static pack delivery for active gameplay.
                    # Restore briefly mid-chart to model intermittent service.
                    delivery["blocked"] = True
                    page.wait_for_timeout(2000)
                    result["audio_main_thread_stall"] = audio_stall_probe(page)
                    result["audio"] = page.evaluate("() => ({state:openitgAudio.context.state, nonzero:openitgAudio.nonzeroFrames, backend:openitgAudio.backend})")
                    assert result["audio"]["state"] == "running" and result["audio"]["nonzero"] > 22050
                    page.locator("#canvas").screenshot(path=str(output / "gameplay.png"))
                    assert page.evaluate("() => openitgDiagnostics.beat") < FIRST_BEAT-0.1, "Overran chart lead-in"
                    page.evaluate("() => {window.fixtureKeys=[];window.fixturePresses=[];}")
                    for beat in range(FIRST_BEAT, FIRST_BEAT+TAP_COUNT):
                        if beat == FIRST_BEAT+TAP_COUNT//3:
                            delivery["blocked"] = False
                        if beat == FIRST_BEAT+2*TAP_COUNT//3:
                            delivery["blocked"] = True
                        page.wait_for_function("""beat=>{
                            const d=openitgDiagnostics;
                            if(d.screen!=="ScreenGameplay")return true;
                            if(d.beat<beat-0.04)return false;
                            const direction=beat%4,stamp=performance.now();
                            const emit=(type,code)=>document.dispatchEvent(new KeyboardEvent(type,{code,bubbles:true,cancelable:true}));
                            for(const code of window.fixtureKeys)emit("keyup",code);
                            window.fixtureKeys=[["ArrowLeft","ArrowDown","ArrowUp","ArrowRight"][direction],
                                ["Numpad4","Numpad2","Numpad8","Numpad6"][direction]];
                            for(const code of window.fixtureKeys)emit("keydown",code);
                            window.fixturePresses.push({beat,stamp,observedBeat:d.beat});
                            return true;
                        }""",arg=beat,timeout=20000)
                        if page.evaluate("() => openitgDiagnostics.screen") != "ScreenGameplay":
                            break
                    page.wait_for_timeout(150)
                    page.evaluate("""() => {for(const code of window.fixtureKeys)
                        document.dispatchEvent(new KeyboardEvent("keyup",{code,bubbles:true}));}""")
                    result["chart_presses"] = page.evaluate("() => window.fixturePresses")
                    assert len(result["chart_presses"]) == TAP_COUNT
                    result["active_delivery"] = page.evaluate("() => ({audio:openitgAudio.snapshot(),io:{...openitgPerformance.io},shared:openitgPages.sharedPack.snapshot(),pinned:openitgPages.pinnedPack.snapshot(),heapBytes:Module.HEAPU8?.buffer.byteLength||null})")
                    end = result["active_delivery"]
                    delivery["blocked"] = False
                    play_link.send("Network.emulateNetworkConditions", {
                        "offline":False,"latency":0,"downloadThroughput":-1,"uploadThroughput":-1})
                    play_link.detach()
                    result["blocked_pack_attempts"] = delivery["attempts"][:]
                    assert not result["blocked_pack_attempts"], result["blocked_pack_attempts"]
                    assert end["io"]["mainGameplayMisses"] == baseline["io"]["mainGameplayMisses"], (baseline,end)
                    assert end["shared"]["workerNetworkMisses"] == baseline["shared"]["workerNetworkMisses"], (baseline,end)
                    assert end["audio"]["missing"] == baseline["audio"]["missing"], (baseline,end)
                    assert end["audio"]["sourceUnderruns"] == baseline["audio"]["sourceUnderruns"], (baseline,end)
                    assert end["pinned"]["workerHits"] > 0, end
                    result["performance"] = page.evaluate("() => openitgPerformance")
                    page.wait_for_function("() => openitgDiagnostics.screen.startsWith('ScreenEvaluation')",timeout=45000)
                    page.wait_for_timeout(3500)
                    result["engine"] = page.evaluate("() => window.openitgDiagnostics")
                    assert result["engine"]["hits"] == [TAP_COUNT,TAP_COUNT], result["engine"]
                    assert min(result["engine"]["scores"]) > 0
                    result["chart_input_ages_ms"] = [e["age"] for e in result["engine"]["inputs"]
                        if e["pressed"] and e["screen"]=="ScreenGameplay" and e["stamp"]>=result["chart_presses"][0]["stamp"]-1]
                    assert len(result["chart_input_ages_ms"]) == TAP_COUNT*2
                    result["dispatch_offsets_ms"] = [(e["observedBeat"]-e["beat"])*500 for e in result["chart_presses"]]
                    page.locator("#canvas").screenshot(path=str(output / "evaluation.png"))
                    print("Adverse gameplay measured:",json.dumps({
                        "readiness_ms":result["gameplay_ready_wall_ms"],"song":result["song_preparation"],
                        "baseline":baseline,"end":end,"hits":result["engine"]["hits"],
                        "max_input_age_ms":max(result["chart_input_ages_ms"]),
                        "blocked_requests":result["blocked_pack_attempts"]}),flush=True)
                    result["shared_pack_gameplay"] = page.evaluate("() => openitgPages.sharedPack.snapshot()")
                    print("Shared pack gameplay:", json.dumps(result["shared_pack_gameplay"]), flush=True)
                    print("Native gameplay performance:", json.dumps(result["performance"]["gameplay"]), flush=True)
                    costs = result["performance"]["gameplay"]["cpuCosts"]
                    assert costs["samples"] > 0 and costs["drawMs"] > 0, costs
                    gameplay = result["performance"]["gameplay"]
                    gl_state = gameplay["glState"]
                    assert gl_state["samples"] > 0 and gl_state["submitted"] > 0 and gl_state["skipped"] > 0, gl_state
                    result["frame_acceptance"] = {
                        "fps": gameplay["frames"]*1000/gameplay["elapsedMs"],
                        "over50_fraction": gameplay["over50ms"]/gameplay["frames"],
                        "mean_draw_ms": costs["drawMs"]/costs["samples"],
                        "mean_swap_ms": gl_state["swapMs"]/gl_state["samples"],
                        "mean_flush_ms": gl_state["flushMs"]/gl_state["samples"],
                        "state_skip_fraction": gl_state["skipped"]/(gl_state["skipped"]+gl_state["submitted"])}
                    print("Gameplay frame acceptance:",json.dumps(result["frame_acceptance"]),flush=True)
                    # Software-renderer regression floor, not the hardware
                    # production target. Includes the existing stall probe.
                    assert result["frame_acceptance"]["fps"] >= 28, result["frame_acceptance"]
                    assert result["frame_acceptance"]["over50_fraction"] <= 0.02, result["frame_acceptance"]
                    assert gameplay["frames"] > 0
                    assert not errors, errors
                    page.wait_for_function("() => openitgPages.pending === 0", timeout=60000)
                    assert page.evaluate("() => !openitgPages.error")
                    # Simulate old unversioned cache state left by an earlier release.
                    assert page.evaluate("""async () => {
                        for (const [path,body] of [['Cache/index.cache','stale'],['Cache/Songs/0','stale'],
                                                  ['Data/BrowserCacheProbe.bin','preserve']]) {
                            const r = await fetch('./state/'+path,{method:'PUT',body});
                            if (r.status !== 204) return false;
                        }
                        return true;
                    }""")
                    page.reload()
                    page.wait_for_function("() => window.openitgDiagnostics?.screen === 'ScreenTitleMenu' || window.openitgPagesError", timeout=180000)
                    assert not page.evaluate("() => window.openitgPagesError || null")
                    assert page.evaluate("() => openitgPages.stateRows.some(r => r[1].startsWith('Data/'))"), "Saved state not restored on native restart"
                    assert page.evaluate("""() => !openitgPages.stateRows.some(
                        r => r[1].toLowerCase() === 'cache/index.cache' ||
                             r[1].toLowerCase() === 'cache/songs/0') &&
                        openitgPages.stateRows.some(r => r[1] === 'Data/BrowserCacheProbe.bin')"""), "Cache release migration damaged state or retained stale entries"
                    result["native_cache_migration"] = True
                    result["native_restart"] = True
                    result["passed"] = True
                    browser.close()
            finally:
                server.shutdown()
                thread.join(timeout=5)
                (output / "result.json").write_text(json.dumps({**result,"errors":errors}, indent=2))
                (output / "console.json").write_text(json.dumps(records, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--site", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    run(args.site, args.output)
