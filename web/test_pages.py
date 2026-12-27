"""Verify the Pages demo on a plain static host, under a repository subpath."""
import argparse
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
import json
import base64
import gzip
import hashlib
import xml.etree.ElementTree as ET
from pathlib import Path
import shutil
import tempfile
import threading
import time
from urllib.parse import urljoin

from playwright.sync_api import sync_playwright
from gameplay_browser import audio_stall_probe, FIRST_BEAT, TAP_COUNT, require_native_banner
from prepare_pages import confirm_fixture_song, OVERSIZED_TAPS
from private_pack import prepare as prepare_private_pack


# Exercise the exact same native screen transition in the existing route;
# no extra browser launches or full song playthroughs are required.
def arm_style_transition_regression(page):
    viewport=page.viewport_size
    page.set_viewport_size({"width":1024,"height":500})
    bounds=page.locator("#canvas").bounding_box()
    assert bounds and bounds["x"]>=-1 and bounds["y"]>=-1 and bounds["x"]+bounds["width"]<=1025 and bounds["y"]+bounds["height"]<=501,bounds
    page.set_viewport_size(viewport)
    return page.evaluate("""() => {
        const prepare=openitgPages.prepareScreen;
        window.releaseStyleGate=()=>{openitgPages.prepareScreen=prepare;};
        openitgPages.prepareScreen=name=>{
            const ready=prepare(name);
            return name==='ScreenSelectStyle2'?false:ready;
        };
        return openitgPerformance.menuRendering?.blankFrames||0;
    }""")


def verify_style_transition_regression(page,before):
    try:
        page.wait_for_function("n => (openitgPerformance.menuRendering?.blankFrames||0)>n",arg=before,timeout=20000)
        assert page.evaluate("() => Module.gameScreen==='ScreenTitleMenu'")
        png=base64.b64encode(page.locator("#canvas").screenshot()).decode("ascii")
        assert page.evaluate("""async png=>{
            const image=await createImageBitmap(new Blob([Uint8Array.from(atob(png),c=>c.charCodeAt(0))],{type:'image/png'}));
            const canvas=document.createElement('canvas');canvas.width=canvas.height=10;
            const ctx=canvas.getContext('2d');ctx.drawImage(image,image.width*.1,image.height*.15,image.width*.8,image.height*.7,0,0,10,10);
            const pixels=ctx.getImageData(0,0,10,10).data;
            return pixels.every((v,i)=>i%4===3||v<=5);
        }""",png),"Outgoing menu flashed during dependency wait"
    finally:
        page.evaluate("() => releaseStyleGate()")




def arm_song_screen_dependency_hold(page):
    # Exercise a slow target on the existing pre-deployment fixture route.
    # Installed before style entry so the first speculative call is held.
    page.evaluate("""() => {
        const prepare=openitgPages.prepareScreen;
        window.releaseSongScreenGate=()=>{openitgPages.prepareScreen=prepare;};
        openitgPages.prepareScreen=name=>{
            const ready=prepare(name);
            return name==="ScreenSelectMusic"?false:ready;
        };
    }""")


def verify_song_screen_dependency_hold(page):
    try:
        page.wait_for_function("""() => openitgPerformance.styleTransitions?.some(
            row=>row.to==="ScreenSelectMusic" && row.exitHoldStartedAt!==undefined)""",timeout=15000)
        # The accepted choice has not faded to the old anti-flash black
        # hold. Native style remains the actual submitted screen.
        assert page.evaluate("""() => Module.gameScreen==="ScreenSelectStyle2" &&
            openitgMenuAccepted?.screen==="ScreenSelectStyle2" &&
            !openitgPerformance.styleTransitions.at(-1).blankStartedAt &&
            !openitgPerformance.styleTransitions.at(-1).requestedAt""")
        png=base64.b64encode(page.locator("#canvas").screenshot()).decode("ascii")
        assert page.evaluate("""async png=>{
            const image=await createImageBitmap(new Blob([Uint8Array.from(atob(png),c=>c.charCodeAt(0))],{type:'image/png'}));
            const canvas=document.createElement('canvas');canvas.width=canvas.height=10;
            const ctx=canvas.getContext('2d');ctx.drawImage(image,0,0,10,10);
            return ctx.getImageData(0,0,10,10).data.some((v,i)=>i%4!==3 && v>10);
        }""",png),"Style screen went black before its real exit fade"
        return True
    finally:
        page.evaluate("() => releaseSongScreenGate()")


def verify_style_song_transition(page):
    # Module.gameScreen is a state flag, not proof the first target frame
    # was submitted. Wait for the native Draw/EndFrame marker.
    page.wait_for_function("""() => openitgPerformance.styleTransitions?.some(
        row=>row.to==="ScreenSelectMusic" && row.firstDrawAt!==undefined)""",timeout=15000)
    row=page.evaluate("""() => openitgPerformance.styleTransitions.filter(
        row=>row.to==="ScreenSelectMusic" && row.firstDrawAt!==undefined).at(-1)""")
    assert row["warmStartAt"]<=row["acceptedAt"]<=row["requestedAt"],row
    assert row["warmReadyAt"]<=row["requestedAt"]<=row["firstDrawAt"],row
    assert row["earlySongReads"]==0,row
    assert row["blankMs"]==0 and "blankStartedAt" not in row,row
    print("Native style-to-song transition:",json.dumps(row),flush=True)
    return row


def arm_preview_artwork_gate(page):
    # Hold the selected fixture's artwork, not audio bytes. Do not start
    # another browser or chart to prove independence of these paths.
    page.evaluate("""() => {
        const prepare=openitgPages.prepareVisibleBanner;
        window.previewArtworkHeld=0;
        window.releasePreviewArtwork=()=>{openitgPages.prepareVisibleBanner=prepare;};
        openitgPages.prepareVisibleBanner=path=>{
            if(path.toLowerCase().endsWith('/clock-banner.png')){
                window.previewArtworkHeld++;
                return false;
            }
            return prepare(path);
        };
    }""")


def verify_preview_artwork_gate(page,records):
    try:
        deadline=time.monotonic()+15
        heard=[]
        while time.monotonic()<deadline:
            heard=[m["text"] for m in records
                if "Browser fast preview heard:" in m["text"] and "clock.ogg" in m["text"]]
            if heard and page.evaluate("() => window.previewArtworkHeld>0"):break
            page.wait_for_timeout(100)
        queued=[m["text"] for m in records
            if "Browser fast preview queued:" in m["text"] and "clock.ogg" in m["text"]]
        assert queued and heard, (queued,heard)
        assert page.evaluate("() => window.previewArtworkHeld>0"), "Preview artwork gate was not exercised"
        assert any("artwork pending=1" in line for line in queued),queued
        result={"queued":queued[-1],"heard":heard[-1]}
        print("Native preview before artwork:",json.dumps(result),flush=True)
        return result
    finally:
        page.evaluate("() => window.releasePreviewArtwork()")


def arm_cdtitle_gate(page):
    page.evaluate("""() => {
        const prepare=openitgPages.prepareVisibleAsset;
        window.cdtitleHeld=0;
        window.releaseCdtitle=()=>{openitgPages.prepareVisibleAsset=prepare;};
        openitgPages.prepareVisibleAsset=path=>{
            if(path.toLowerCase().endsWith('/clock-cdtitle.png')){
                window.cdtitleHeld++;
                return false;
            }
            return prepare(path);
        };
    }""")


def verify_banner_before_cdtitle(page, records):
    try:
        page.wait_for_function("() => window.cdtitleHeld>0",timeout=15000)
        return require_native_banner(page,records,
            "Songs/Browser Verification/Clock Test/clock-banner.png")
    finally:
        page.evaluate("() => window.releaseCdtitle()")


def arm_stage_media_gate(page):
    # Let the real preparation run, but keep reporting it as pending.
    page.evaluate("""() => {
        const prepare=openitgPages.prepareSong;
        window.stageMediaGate={screens:[]};
        window.releaseStageMedia=()=>{openitgPages.prepareSong=prepare;};
        openitgPages.prepareSong=(...args)=>{
            const ready=prepare(...args),screen=Module.gameScreen;
            if(!stageMediaGate.screens.includes(screen))stageMediaGate.screens.push(screen);
            return ready<0?ready:0;
        };
    }""")


def verify_stage_media_gate(page):
    try:
        # The stage posts its preparation message after its entry animation.
        page.wait_for_function("""() => Module.gameScreen==='ScreenStage' &&
            stageMediaGate.screens.includes('ScreenStage')""",timeout=60000)
        result=page.evaluate("() => ({screen:Module.gameScreen,screens:stageMediaGate.screens})")
        assert result["screen"]=="ScreenStage",result
        assert "ScreenSelectMusic" in result["screens"] and "ScreenStage" in result["screens"],result
        return result
    finally:
        page.evaluate("() => window.releaseStageMedia()")


class BrowserFrameTrace:
    """Browser-wide compositor/GPU/scheduler evidence, independent of Wasm timers."""
    def __init__(self, browser):
        self.session = browser.new_browser_cdp_session()
        self.complete = None
        self.session.on("Tracing.tracingComplete", lambda event: setattr(self, "complete", event))
        self.info = self.session.send("SystemInfo.getInfo").get("gpu", {})
        self.session.send("Tracing.start", {
            "transferMode": "ReturnAsStream",
            "traceConfig": {"recordMode": "recordUntilFull",
                "traceBufferSizeInKb": 32768,
                "includedCategories": ["toplevel", "cc", "viz", "gpu", "blink",
                    "renderer.scheduler", "disabled-by-default-gpu.service"]}})

    def finish(self, page, output):
        self.session.send("Tracing.end")
        deadline = time.monotonic() + 30
        while self.complete is None and time.monotonic() < deadline:
            page.wait_for_timeout(50)
        if self.complete is None:
            raise RuntimeError("Browser trace did not complete")
        handle = self.complete["stream"]
        chunks = []
        while True:
            part = self.session.send("IO.read", {"handle": handle, "size": 1024*1024})
            chunks.append(base64.b64decode(part["data"]) if part.get("base64Encoded")
                          else part["data"].encode("utf-8"))
            if part.get("eof"):
                break
        self.session.send("IO.close", {"handle": handle})
        raw = b"".join(chunks)
        (output/"browser-frame-trace.json.gz").write_bytes(gzip.compress(raw, compresslevel=3))
        events = json.loads(raw)["traceEvents"]
        names = {(e.get("pid"),e.get("tid")):e.get("args",{}).get("name","")
                 for e in events if e.get("ph")=="M" and e.get("name")=="thread_name"}
        totals = {}
        for e in events:
            if e.get("ph")!="X" or not e.get("dur"):
                continue
            key = (e.get("pid"),e.get("tid"),e.get("name"))
            row = totals.setdefault(key,[0,0,0])
            row[0]+=1
            row[1]+=e["dur"]
            row[2]=max(row[2],e["dur"])
        # Nested trace slices overlap. Do not sum them into a frame budget.
        ranked = sorted(totals.items(),key=lambda entry:entry[1][1],reverse=True)[:80]
        return {"gpu": self.info, "data_loss": self.complete.get("dataLossOccurred",False),
            "events": len(events), "top_slices": [
                {"pid":key[0],"tid":key[1],"thread":names.get(key[:2],""),
                 "name":key[2],"count":row[0],"total_ms":row[1]/1000,"max_ms":row[2]/1000}
                for key,row in ranked]}


def check_movie_release(page):
    # Check actual pthread reaping, not just removal of media reservations.
    page.wait_for_function("""() => {
        const s=openitgPerformance.movieWorkers;
        return s && s.retiring===0 && !Object.keys(s.live).some(p=>p.endsWith('/browserverificationclock.avi'));
    }""",timeout=15000)
    s=page.evaluate("() => openitgPerformance.movieWorkers")
    assert s["started"]>0 and s["joined"]>0 and s["blockingJoins"]==0 and s["peak"]<=8 and s["active"]==s["started"]-s["joined"],s
    return s


def run(site, output, oversized=False, multi_media=False, skip_frame_pacing_gates=False):
    import time
    tap_count = OVERSIZED_TAPS if oversized else TAP_COUNT
    audio_file = "clock.wav" if oversized else "clock.ogg"
    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        shutil.copytree(site, root / "openitg")
        # No Python range API or isolation headers: this is a static-only host.
        (root / "openitg" / "probe.html").write_text("<!doctype html><title>Pages probe</title>")
        # Server-side pack outage applies to Window, workers and SW alike.
        # Keep state endpoints available; exercise actual native media reads.
        delivery = {"blocked": False, "attempts": [], "armed": False, "until": 0.0}
        class AdversePackHost(SimpleHTTPRequestHandler):
            def do_GET(self):
                is_pack = self.path.startswith("/openitg/packs/")
                if is_pack and delivery["armed"]:
                    delivery["armed"] = False
                    delivery["until"] = time.monotonic() + 2.0
                if is_pack and (delivery["blocked"] or time.monotonic() < delivery["until"]):
                    delivery["attempts"].append(self.path)
                    self.send_error(503, "Test pack delivery outage")
                    return
                super().do_GET()
        with ThreadingHTTPServer(("127.0.0.1", 0), partial(AdversePackHost, directory=root)) as server:
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            errors, records, result = [], [], {
                "frame_pacing_gates_enabled": not skip_frame_pacing_gates}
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
                    }""".replace("clock.ogg",audio_file))
                    f = result["filesystem"]
                    assert f["contentStatus"] == 206 and f["contentLength"] == 4 and f["audioHeader"] == ("RIFF" if oversized else "OggS") and f["readOnly"] == 405, f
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
                    # The initial static Pages document reloads once after
                    # service-worker isolation. Inspect/capture only the
                    # isolated document that actually loads the engine.
                    page.wait_for_function("""() => crossOriginIsolated &&
                        typeof bootLogo!=='undefined' && bootLogo.complete &&
                        bootLogo.naturalWidth>0 && !document.querySelector('#boot').hidden""",timeout=60000)
                    assert page.evaluate("() => bootLogo.src.startsWith('data:image/png;base64,')"), "Missing original boot artwork"
                    page.locator("#boot").screenshot(path=str(output / "openitg-splash.png"))
                    page.wait_for_function("() => window.openitgDiagnostics?.screen === 'ScreenTitleMenu' || window.openitgPagesError", timeout=180000)
                    assert not page.evaluate("() => window.openitgPagesError || null"), records[-20:]
                    assert page.evaluate("() => crossOriginIsolated")
                    assert page.evaluate("() => new URL(location.href).pathname.endsWith('/openitg/')")
                    assert page.evaluate("() => document.querySelector('#boot').hidden && !document.querySelector('header')")
                    assert page.evaluate("() => document.querySelector('#stage').getBoundingClientRect().height === innerHeight")
                    result["coverage_regression"] = page.evaluate("""() => {
                        const mb=1048576,m={chunkSize:mb,files:{a:[2049*mb+10,1800*mb],b:[3000*mb,1800*mb],c:[8000*mb,2*mb],empty:[0,0]}};
                        const c=mediaChunkCoverage(m,["a","b","a","c","empty"]);
                        return {ranges:c.ranges,count:c.count,checks:[2048,2049,4799,4800,7999,8000,8001,8002].map(n=>c.contains(n))};
                    }""")
                    assert result["coverage_regression"]=={"ranges":[[2049,4799],[8000,8001]],"count":2753,"checks":[False,True,True,False,False,True,True,False]}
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
                    assert result["engine_download"]["compressedParts"]>0
                    assert result["engine_download"]["transferSize"]<result["engine_download"]["size"]*0.5,result["engine_download"]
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
                    }""".replace("clock.ogg",audio_file))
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
                    hold_song_screen=not oversized and not multi_media
                    if hold_song_screen: arm_song_screen_dependency_hold(page)
                    key("Enter")
                    page.wait_for_function("() => window.openitgDiagnostics?.screen === 'ScreenSelectStyle2'", timeout=60000)
                    page.wait_for_timeout(1200)
                    key("ArrowRight")
                    hold_preview_art=not oversized and not multi_media and page.evaluate(
                        "() => !!openitgPerformance.catalogIndex?.used") and audio_file=="clock.ogg"
                    if hold_preview_art:
                        arm_preview_artwork_gate(page)
                        arm_cdtitle_gate(page)
                    key("Enter")
                    if hold_song_screen:
                        result["style_held_visible"]=verify_song_screen_dependency_hold(page)
                    page.wait_for_function("() => window.openitgDiagnostics?.screen === 'ScreenSelectMusic'", timeout=60000)
                    result["style_to_music"]=verify_style_song_transition(page)
                    page.wait_for_timeout(1200)
                    if hold_preview_art:
                        result["preview_while_artwork_held"]=verify_preview_artwork_gate(page,records)
                        result["banner_while_cdtitle_held"]=verify_banner_before_cdtitle(page,records)
                    assert page.evaluate("() => window.openitgDiagnostics.players") == [True, True]
                    result["banner_upload"] = require_native_banner(
                        page, records, "Songs/Browser Verification/Clock Test/clock-banner.png")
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
                    confirmation_audio=page.evaluate("() => openitgAudio.snapshot()")
                    if hold_preview_art: arm_stage_media_gate(page)
                    confirm_fixture_song(page)
                    if hold_preview_art:
                        result["stage_while_media_pending"]=verify_stage_media_gate(page)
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
                    assert result["song_preparation"]["coverage"] == ("partial" if oversized else "complete-directory"), result["song_preparation"]
                    if oversized:
                        assert page.evaluate("() => openitgPages.manifest.files['Songs/Browser Verification/Clock Test/clock.wav'][0]") >= 2**31
                        assert page.evaluate("() => openitgPerformance.io.streamPreparation.ready")
                        assert page.evaluate("() => openitgPages.streamPack.snapshot().capacityBytes") == 16*1024*1024
                    assert 0 < result["song_preparation"]["reservedChunks"] <= 32
                    assert result["song_preparation"]["routeChunks"] > 0
                    assert result["song_preparation"]["reservedRouteChunks"] == result["song_preparation"]["routeChunks"]
                    assert "RandomMovies/BrowserVerificationClock.avi" in result["song_preparation"]["externalFiles"], result["song_preparation"]
                    assert result["song_preparation"]["externalChunks"] > 0
                    if multi_media:
                        assert 0<result["song_preparation"]["reservedExternalChunks"]<result["song_preparation"]["externalChunks"]
                        assert page.evaluate("() => openitgPerformance.io.streamPreparation.files")>=2
                    else:
                        assert result["song_preparation"]["reservedExternalChunks"] == result["song_preparation"]["externalChunks"]
                    assert any("Browser video decoder: mpeg4" in record["text"] for record in records), "External native movie decoder not exercised"
                    transition_after = page.evaluate("() => ({...openitgPerformance.io})")
                    result["transition_io"] = {"misses":transition_after["mainMisses"]-transition_before["mainMisses"],
                        "wait_ms":transition_after["mainWaitMs"]-transition_before["mainWaitMs"],
                        "screen_preparation":transition_after.get("screenPreparation"),
                        "screen_misses":transition_after.get("screenMisses")}
                    print("Confirmed stage transition:",json.dumps(result["transition_io"]),flush=True)
                    assert result["transition_io"]["misses"] == 0, result["transition_io"]
                    # Trace the normal native workload, not a synthetic renderer.
                    # Keep every existing frame sample and scoring assertion.
                    frame_trace = None
                    if not oversized:
                        try:
                            frame_trace = BrowserFrameTrace(browser)
                        except Exception as exc:
                            result["browser_trace_error"] = str(exc)
                    result["pinned_before"] = page.evaluate("() => openitgPages.pinnedPack.snapshot()")
                    assert result["pinned_before"]["capacityBytes"] == 32*1024*1024
                    baseline = page.evaluate("() => ({audio:openitgAudio.snapshot(),io:{...openitgPerformance.io},shared:openitgPages.sharedPack.snapshot()})")
                    result["preparation_audio"]={
                        "before":confirmation_audio,"after":baseline["audio"],
                        "source_underrun_delta":baseline["audio"]["sourceUnderruns"]-confirmation_audio["sourceUnderruns"],
                        "device_underrun_delta":baseline["audio"]["underruns"]-confirmation_audio["underruns"]}
                    print("Confirmed preparation audio:",json.dumps(result["preparation_audio"]),flush=True)
                    if oversized:
                        assert result["preparation_audio"]["source_underrun_delta"]==0,result["preparation_audio"]
                        assert result["preparation_audio"]["device_underrun_delta"]==0,result["preparation_audio"]
                    # Disconnect static pack delivery for active gameplay.
                    # Restore briefly mid-chart to model intermittent service.
                    if oversized:
                        # Trigger a two-second 503 outage on the next real
                        # pack fetch, not on an arbitrary idle interval.
                        delivery["armed"] = True
                    else:
                        delivery["blocked"] = True
                    page.wait_for_timeout(2000)
                    result["audio_main_thread_stall"] = audio_stall_probe(page)
                    result["audio"] = page.evaluate("() => ({state:openitgAudio.context.state, nonzero:openitgAudio.nonzeroFrames, backend:openitgAudio.backend})")
                    assert result["audio"]["state"] == "running" and result["audio"]["nonzero"] > 22050
                    page.locator("#canvas").screenshot(path=str(output / "gameplay.png"))
                    assert page.evaluate("() => openitgDiagnostics.beat") < FIRST_BEAT-0.1, "Overran chart lead-in"
                    page.evaluate("() => {window.fixtureKeys=[];window.fixturePresses=[];}")
                    for beat in range(FIRST_BEAT, FIRST_BEAT+tap_count):
                        if not oversized:
                            if beat == FIRST_BEAT+tap_count//3:
                                delivery["blocked"] = False
                            if beat == FIRST_BEAT+2*tap_count//3:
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
                    assert len(result["chart_presses"]) == tap_count
                    result["active_delivery"] = page.evaluate("() => ({audio:openitgAudio.snapshot(),io:{...openitgPerformance.io},shared:openitgPages.sharedPack.snapshot(),pinned:openitgPages.pinnedPack.snapshot(),stream:openitgPages.streamPack?.snapshot(),heapBytes:Module.HEAPU8?.buffer.byteLength||null})")
                    end = result["active_delivery"]
                    delivery["blocked"] = False
                    play_link.send("Network.emulateNetworkConditions", {
                        "offline":False,"latency":0,"downloadThroughput":-1,"uploadThroughput":-1})
                    play_link.detach()
                    result["blocked_pack_attempts"] = delivery["attempts"][:]
                    if oversized:
                        assert result["blocked_pack_attempts"], "No real pack outage was exercised"
                        assert end["stream"]["workerHits"] > 0, end
                        assert end["io"]["streamPreparation"]["gameplayChunks"] > 0, end
                        assert end["io"]["streamPreparation"]["failures"] > 0, end
                        assert end["heapBytes"] <= 256*1024*1024, end
                        if multi_media:
                            media=end["io"]["streamPreparation"]["media"]
                            for suffix in ("clock.wav","browserverificationclock.avi"):
                                row=next(r for r in media if r["path"].casefold().endswith(suffix))
                                assert row["gameplayChunks"]>0 and row["reads"]>0,row
                                assert row["peakIndex"]>=row["first"]+3,row
                            assert any("browserverificationclock.avi" in record["text"].casefold() and
                                       "looping" in record["text"].casefold() for record in records), "No native external movie loop"
                            result["concurrent_media"]=media
                    else:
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
                    assert result["engine"]["hits"] == [tap_count,tap_count], result["engine"]
                    assert min(result["engine"]["scores"]) > 0
                    result["chart_input_ages_ms"] = [e["age"] for e in result["engine"]["inputs"]
                        if e["pressed"] and e["screen"]=="ScreenGameplay" and e["stamp"]>=result["chart_presses"][0]["stamp"]-1]
                    assert len(result["chart_input_ages_ms"]) == tap_count*2
                    result["dispatch_offsets_ms"] = [(e["observedBeat"]-e["beat"])*500 for e in result["chart_presses"]]
                    result["judgment_latency"] = check_judgments(result["engine"],result["chart_presses"],tap_count)
                    page.locator("#canvas").screenshot(path=str(output / "evaluation.png"))
                    result["decoder_release"]=check_movie_release(page)
                    if frame_trace is not None:
                        try:
                            result["browser_trace"] = frame_trace.finish(page,output)
                        except Exception as exc:
                            result["browser_trace_error"] = str(exc)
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
                    assert gl_state["sdkProgramCoalesced"] > 0 and gl_state["sdkAttribCoalesced"] > 0 and gl_state["sdkDraws"] > 0, gl_state
                    assert gl_state["textureUnitSkips"] > 0 and gl_state["arrayBindSkips"] > 0, gl_state
                    result["frame_acceptance"] = {
                        "fps": gameplay["frames"]*1000/gameplay["elapsedMs"],
                        "over50_fraction": gameplay["over50ms"]/gameplay["frames"],
                        "mean_draw_ms": costs["drawMs"]/costs["samples"],
                        "mean_swap_ms": gl_state["swapMs"]/gl_state["samples"],
                        "mean_flush_ms": gl_state["flushMs"]/gl_state["samples"],
                        "state_skip_fraction": gl_state["skipped"]/(gl_state["skipped"]+gl_state["submitted"])}
                    print("Gameplay frame acceptance:",json.dumps(result["frame_acceptance"]),flush=True)
                    input_pump=gameplay["inputPump"]
                    # Keyboard-only idle gameplay should not schedule a 4 ms timer.
                    assert input_pump["events"]>0 and input_pump["idleChecks"]>0,input_pump
                    assert input_pump["idlePolls"]==0,input_pump
                    print("Native input pump:",json.dumps(input_pump),flush=True)
                    if not skip_frame_pacing_gates:
                        # Software-renderer regression floor, not the hardware
                        # production target. Includes the existing stall probe.
                        assert result["frame_acceptance"]["fps"] >= 28, result["frame_acceptance"]
                        assert result["frame_acceptance"]["over50_fraction"] < 0.02, result["frame_acceptance"]
                    else:
                        print("Frame-pacing gates disabled; retaining measured metrics.", flush=True)
                    assert gameplay["frames"] > 0
                    assert not errors, errors
                    page.wait_for_function("() => openitgPages.pending === 0", timeout=60000)
                    assert page.evaluate("() => !openitgPages.error")
                    # Simulate old unversioned cache state left by an earlier release.
                    assert page.evaluate("""async () => {
                        for (const [path,body] of [['Cache/index.cache','stale'],['Cache/Songs/0','stale'],
                                                  ['Cache/Courses/0','stale'],['Data/BrowserCacheProbe.bin','preserve']]) {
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
                             r[1].toLowerCase() === 'cache/songs/0' ||
                              r[1].toLowerCase() === 'cache/courses/0') &&
                        openitgPages.stateRows.some(r => r[1] === 'Data/BrowserCacheProbe.bin')"""), "Cache release migration damaged state or retained stale entries"
                    result["native_cache_migration"] = True
                    result["native_restart"] = True
                    # Keep every existing keyboard/outage/performance assertion.
                    # Exercise real mouse and multi-finger CDP input in a
                    # separate native round after the normal verification.
                    if not oversized and not multi_media:
                        page.wait_for_function("() => Module.libraryReady && openitgMenuState?.screen==='ScreenTitleMenu' && openitgMenuState.ready",timeout=180000)
                        before=arm_style_transition_regression(page)
                        page.locator("#controls-toggle").click()
                        assert page.locator("#controls").is_visible()
                        page.locator('[data-code="Enter"]').click(delay=80)
                        verify_style_transition_regression(page,before)
                        result["viewport_fit"]=result["transition_blank"]=True
                        page.wait_for_function("() => openitgDiagnostics.screen==='ScreenSelectStyle2' && openitgMenuState?.screen==='ScreenSelectStyle2' && openitgMenuState.ready",timeout=60000)
                        touch=page.context.new_cdp_session(page)
                        touch.send("Emulation.setTouchEmulationEnabled",{"enabled":True,"maxTouchPoints":5})
                        def touch_down(codes):
                            points=[]
                            for i,code in enumerate(codes):
                                box=page.locator('[data-code="'+code+'"]').bounding_box()
                                assert box and box["width"]>0 and box["height"]>0,code
                                points.append({"x":box["x"]+box["width"]/2,"y":box["y"]+box["height"]/2,"id":i+1})
                            touch.send("Input.dispatchTouchEvent",{"type":"touchStart","touchPoints":points})
                        def touch_up(cancel=False):
                            touch.send("Input.dispatchTouchEvent",{"type":"touchCancel" if cancel else "touchEnd","touchPoints":[]})
                        touch_down(["ArrowRight"])
                        page.wait_for_timeout(80)
                        touch_up()
                        page.wait_for_function("() => openitgMenuState?.screen==='ScreenSelectStyle2' && openitgMenuState.choice===1 && openitgMenuState.ready",timeout=10000)
                        touch_down(["Enter"])
                        page.wait_for_timeout(80)
                        touch_up()
                        page.wait_for_function("() => openitgDiagnostics.screen==='ScreenSelectMusic'",timeout=60000)
                        page.wait_for_timeout(1200)
                        assert page.evaluate("() => openitgDiagnostics.players")==[True,True]
                        # Use actual touch for the toolbar as well: CDP
                        # emulation may suppress synthetic mouse events.
                        box=page.locator("#controls-p2").bounding_box()
                        assert box
                        touch.send("Input.dispatchTouchEvent",{"type":"touchStart","touchPoints":[
                            {"x":box["x"]+box["width"]/2,"y":box["y"]+box["height"]/2,"id":1}]})
                        touch_up()
                        page.locator("#control-pad-p2").wait_for(state="visible")
                        confirm_fixture_song(page)
                        page.wait_for_function("() => openitgDiagnostics.screen==='ScreenGameplay' && openitgDiagnostics.music>0.3",timeout=90000)
                        page.screenshot(path=str(output / "touch-controls.png"))
                        p1=["ArrowLeft","ArrowDown","ArrowUp","ArrowRight"]
                        p2=["Numpad4","Numpad2","Numpad8","Numpad6"]
                        for beat in range(FIRST_BEAT,FIRST_BEAT+4):
                            codes=[p1[beat%4],p2[beat%4]]
                            page.wait_for_function("beat=>openitgDiagnostics.beat>=beat-0.07",arg=beat,timeout=20000)
                            touch_down(codes)
                            page.wait_for_timeout(80)
                            touch_up(cancel=beat==FIRST_BEAT+3)
                            page.wait_for_function("codes=>codes.every(code=>!openitgInput.held.has(code))",arg=codes,timeout=5000)
                        page.wait_for_function("() => openitgDiagnostics.hits.every(h=>h>=4)",timeout=10000)
                        assert page.evaluate("() => openitgDiagnostics.hits")==[4,4]
                        assert page.evaluate("() => openitgInput.held.size===0 && activePointers.size===0"),"Stuck touch input"
                        touch.detach()
                        result["pointer_controls"]={"mouse_start":True,"touch_menu":True,"two_player_hits":[4,4],"cancel_released":True}
                        assert not errors,errors
                    result["passed"] = True
                    browser.close()
            finally:
                server.shutdown()
                thread.join(timeout=5)
                (output / "result.json").write_text(json.dumps({**result,"errors":errors}, indent=2))
                (output / "console.json").write_text(json.dumps(records, indent=2))


def run_oversized_exhaustion(site, output):
    """Exhaust an actual native media reserve, discard the attempt, retry."""
    output.mkdir(parents=True, exist_ok=True)
    manifest=json.loads((site/"demo-manifest.json").read_text())
    start,size=manifest["files"]["Songs/Browser Verification/Clock Test/clock.wav"]
    chunk=manifest["chunkSize"]
    first,last=start//chunk,(start+size-1)//chunk
    delivery={"blocked":False,"attempts":[]}
    class ExhaustionHost(SimpleHTTPRequestHandler):
        def do_GET(self):
            path=self.path.split("?",1)[0]
            if delivery["blocked"] and "/packs/" in path and path.endswith(".bin"):
                name=path.rsplit("/",1)[-1][:-4]
                if name.isdigit() and first<=int(name)<=last:
                    delivery["attempts"].append(path)
                    self.send_error(503,"Extended audio delivery outage")
                    return
            super().do_GET()
    result,errors,records={},[],[]
    with ThreadingHTTPServer(("127.0.0.1",0),
                             partial(ExhaustionHost,directory=site.resolve().parent)) as server:
        thread=threading.Thread(target=server.serve_forever,daemon=True)
        thread.start()
        try:
            with sync_playwright() as pw:
                browser=pw.chromium.launch(headless=False,args=["--no-sandbox","--disable-dev-shm-usage",
                    "--use-gl=angle","--use-angle=swiftshader","--enable-unsafe-swiftshader"])
                page=browser.new_page(viewport={"width":1280,"height":960})
                page.on("pageerror",lambda e: errors.append(str(e)))
                page.on("console",lambda m: records.append({"type":m.type,"text":m.text}))
                try:
                    page.goto(f"http://127.0.0.1:{server.server_port}/{site.name}/?diagnostics=1",
                              wait_until="commit")
                    page.wait_for_function("() => Module?.libraryReady===true && openitgMenuState?.screen==='ScreenTitleMenu' && openitgMenuState.ready",timeout=180000)
                    page.keyboard.press("Enter",delay=80)
                    page.wait_for_function("() => openitgMenuState?.screen==='ScreenSelectStyle2' && openitgMenuState.ready",timeout=60000)
                    page.keyboard.press("ArrowRight",delay=80)
                    page.wait_for_function("() => openitgMenuState.choice===1",timeout=10000)
                    page.keyboard.press("Enter",delay=80)
                    page.wait_for_function("() => Module.gameScreen==='ScreenSelectMusic' && window.openitgSongChoice && !window.openitgSongChoice.transitioning",timeout=90000)
                    confirm_fixture_song(page)
                    page.wait_for_function("() => Module.gameScreen==='ScreenGameplay' && openitgDiagnostics.music>0.3",timeout=180000)
                    baseline=page.evaluate("() => ({recent:openitgDiagnostics.profileRecent,heap:Module.HEAPU8.buffer.byteLength,io:{...openitgPerformance.io},shared:openitgPages.sharedPack.snapshot()})")
                    assert baseline["io"]["streamPreparation"]["ready"]
                    delivery["blocked"]=True
                    started=time.monotonic()
                    # Keep the music playing without a synthetic fault or
                    # clearing any cache. Native reserve depletion must
                    # trigger the existing cancellation path before EOF.
                    try:
                        page.wait_for_function("() => Module.gameScreen==='ScreenSelectMusic'",timeout=90000)
                    except Exception:
                        result["exhaustion_failure"]=page.evaluate("""() => ({
                            screen:Module.gameScreen,music:window.openitgDiagnostics?.music,
                            cursor:openitgPages.streamPack?.cursors(),tags:openitgPages.streamPack?.tags(),
                            fault:openitgPages.streamPack?.fault(),io:openitgPerformance.io,
                            audio:openitgAudio.snapshot(),heap:Module.HEAPU8.buffer.byteLength})""")
                        result["blocked_requests"]=delivery["attempts"][:]
                        page.locator("#canvas").screenshot(path=str(output/"failure.png"),timeout=5000)
                        print("Oversized exhaustion failure:",json.dumps(result),flush=True)
                        raise
                    result["abort_ms"]=round((time.monotonic()-started)*1000)
                    result["blocked_requests"]=delivery["attempts"][:]
                    result["after"]=page.evaluate("() => ({recent:openitgDiagnostics.profileRecent,heap:Module.HEAPU8.buffer.byteLength,io:{...openitgPerformance.io},shared:openitgPages.sharedPack.snapshot(),screens:openitgDiagnostics.screens})")
                    assert delivery["attempts"],"No actual missing media chunks"
                    assert not any(s.startswith("ScreenEvaluation") for s in result["after"]["screens"]),result
                    assert result["after"]["recent"]==baseline["recent"],result
                    assert result["after"]["heap"]<=256*1024*1024,result
                    assert result["after"]["io"]["mainGameplayMisses"]==baseline["io"]["mainGameplayMisses"],result
                    assert result["after"]["shared"]["workerNetworkMisses"]==baseline["shared"]["workerNetworkMisses"],result
                    assert any("Media delivery interrupted." in m["text"] for m in records),records[-30:]
                    page.locator("#canvas").screenshot(path=str(output/"native-cancelled.png"))
                    delivery["blocked"]=False
                    page.wait_for_function("() => window.openitgSongChoice && !window.openitgSongChoice.transitioning",timeout=60000)
                    confirm_fixture_song(page)
                    page.wait_for_function("() => Module.gameScreen==='ScreenGameplay' && openitgDiagnostics.music>0.3",timeout=180000)
                    assert page.evaluate("() => openitgPerformance.io.songPreparation.ready && !openitgPages.streamPack.fault()")
                    result["retry"]=page.evaluate("() => ({music:openitgDiagnostics.music,heap:Module.HEAPU8.buffer.byteLength,audio:openitgAudio.snapshot()})")
                    assert result["retry"]["heap"]<=256*1024*1024
                    page.locator("#canvas").screenshot(path=str(output/"native-retry.png"))
                    assert not errors,errors
                    result["passed"]=True
                    print("Oversized exhaustion and native retry:",json.dumps(result),flush=True)
                finally:
                    browser.close()
        finally:
            server.shutdown()
            thread.join(timeout=5)
            (output/"result.json").write_text(json.dumps({**result,"errors":errors},indent=2))
            (output/"console.json").write_text(json.dumps(records,indent=2))


def check_judgments(engine, presses, tap_count=TAP_COUNT):
    rows = [e for e in engine.get("judgments",[]) if e["stamp"] >= presses[0]["stamp"]-1]
    assert len(rows) == tap_count*2, "Missing event-to-native-score measurements: " + str(rows)
    assert [sum(e["hits"] for e in rows if e["player"]==p) for p in (0,1)] == [tap_count,tap_count]
    ages = sorted(e["age"] for e in rows)
    assert ages[0] >= -1
    p95 = ages[(95*len(ages)+99)//100-1]
    print("Native judgment latency:",json.dumps({"samples":len(ages),"p95_ms":p95,"max_ms":ages[-1]}),flush=True)
    assert p95 <= 20 and ages[-1] <= 50, (p95,ages[-1])
    return {"samples":len(ages),"p95_ms":p95,"max_ms":ages[-1],
            "scope":"synthetic input timestamp to native scoring handler completion"}


def check_course_scores(engine, presses, intermediate):
    """Independently reproduce MAX2/5th Nonstop integer scoring from native grades.

    The two fixed charts have exactly TAP_COUNT single-note rows each,
    no holds or mines. Check every score update, not merely a positive total.
    """
    rows=[r for r in engine["judgments"] if r["stamp"]>=presses[0]["stamp"]-1]
    expected_total=100_000_000
    denominator=TAP_COUNT*(TAP_COUNT+1)//2
    checks=[]
    for player in (0,1):
        score=remainder=0
        actual=[r for r in rows if r["player"]==player]
        assert len(actual)==2*TAP_COUNT,actual
        for song_index in (0,1):
            # Two songs have relative weights 1:2; integer division leaves
            # one final point to reconcile at the final perfect/marvelous.
            maximum=expected_total*(song_index+1)//3
            base=maximum//10
            bonus=maximum
            grades=actual[song_index*TAP_COUNT:(song_index+1)*TAP_COUNT]
            for note,row in enumerate(grades,1):
                assert row["hits"]==1 and row["courseIndex"]==song_index,row
                assert row["roundTo"] in (1,5),row
                grade=row["grade"]
                points={"marvelous":10,"perfect":9 if row["marvelous"] else 10,
                        "great":5,"good":0}[grade]
                score+=points*base*note//denominator
                bonus-=10*base*note//denominator
                if note==TAP_COUNT and grade in ("marvelous","perfect"):
                    score+=bonus
                    if song_index==1:score+=expected_total-expected_total//3-expected_total*2//3
                score+=remainder
                remainder=score%row["roundTo"]
                score-=remainder
                assert score==row["score"],(player,song_index,note,score,row)
            assert score==intermediate[song_index][player],(song_index,score,intermediate)
        assert score==engine["scores"][player],(player,score,engine["scores"])
        checks.append({"player":player,"score":score,"judged_rows":len(actual)})
    return checks


def run_deployed(site, output, url, expected_songs=None, skip_frame_pacing_gates=False,
                 skip_warm_gameplay=False):
    """Test the exact HTTPS Pages release, not a local imitation of it.

    A fresh browser context keeps profile and service-worker state isolated
    from users. No diagnostic API changes the native chart or game state.
    """
    output.mkdir(parents=True,exist_ok=True)
    result, errors, records = {}, [], []
    result["frame_pacing_gates_enabled"] = not skip_frame_pacing_gates
    expected = {name:json.loads((site/name).read_text(encoding="utf-8"))
                for name in ("engine-manifest.json","demo-manifest.json")}
    url=url.rstrip("/")+"/"
    result["url"]=url
    result["release"]={name:data["version"] for name,data in expected.items()}
    with sync_playwright() as pw:
        browser=pw.chromium.launch(headless=False,args=[
            "--no-sandbox","--disable-dev-shm-usage","--use-gl=angle",
            "--use-angle=swiftshader","--enable-unsafe-swiftshader"])
        context=browser.new_context(viewport={"width":1280,"height":960})
        page=context.new_page()
        page.on("pageerror",lambda e:errors.append(str(e)))
        page.on("console",lambda m:records.append({"type":m.type,"text":m.text}))
        cdp=context.new_cdp_session(page)
        requests, transfers = {}, []
        def started(e):
            address=e["request"]["url"]
            if address.startswith(url+"engine/") or address.startswith(url+"packs/"):
                requests[e["requestId"]]=address
        def finished(e):
            address=requests.pop(e["requestId"],None)
            if address:
                transfers.append({"url":address,"encodedBytes":e["encodedDataLength"]})
        cdp.on("Network.requestWillBeSent",started)
        cdp.on("Network.loadingFinished",finished)
        cdp.send("Network.enable")
        def transfer_summary(offset):
            rows=transfers[offset:]
            counts={}
            for row in rows:
                counts[row["url"]]=counts.get(row["url"],0)+1
            return {"scope":"Chromium CDP page target; worker requests may not be visible",
                    "requests":len(rows),"uniqueUrls":len(counts),
                    "repeatedRequests":sum(n-1 for n in counts.values()),
                    "encodedBytes":sum(row["encodedBytes"] for row in rows)}
        # A pacing failure must block deployment, but should not prevent
        # collecting the rest of the cold/warm native route. Keep every
        # original threshold and report all violations at the end.
        acceptance_failures=[]
        def require_pacing(condition,phase,metric,measured):
            if not condition:
                failure={"phase":phase,"metric":metric,"measured":measured}
                if skip_frame_pacing_gates:
                    print("Frame-pacing gate disabled:",json.dumps(failure),flush=True)
                else:
                    acceptance_failures.append(failure)
                    print("Native acceptance violation:",json.dumps(failure),flush=True)
        def play_round(report,round_dir,start,require_pending):
            round_dir.mkdir(parents=True,exist_ok=True)
            if expected_songs is not None:
                # The catalog probe retains its original scope. A second
                # probe records every native frame through final evaluation,
                # including menu construction and stage transitions.
                page.evaluate("""() => {
                    const old=Module.presentFrame;
                    let previous=performance.now();
                    const empty=()=>({gaps:[],maxMs:0,frames:0,slowest:[]});
                    const catalog=window.openitgCatalogFrameProbe=empty();
                    const full=window.openitgFullFrameProbe=empty();
                    function observe(stats,now,gap){
                        stats.frames++;stats.maxMs=Math.max(stats.maxMs,gap);
                        if(stats.gaps.length<20000)stats.gaps.push(gap);
                        if(gap>50 && (stats.slowest.length<12 || gap>stats.slowest.at(-1).gapMs)){
                            stats.slowest.push({gapMs:gap,atMs:now,screen:Module.gameScreen,
                                costs:{...window.openitgFrameCost}});
                            stats.slowest.sort((a,b)=>b.gapMs-a.gapMs);
                            if(stats.slowest.length>12)stats.slowest.pop();
                        }
                    }
                    Module.presentFrame=function(...args){
                        const now=performance.now(),gap=now-previous;
                        if(Module.libraryReady===false)observe(catalog,now,gap);
                        observe(full,now,gap);
                        full.maxHeapBytes=Math.max(full.maxHeapBytes||0,Module.HEAPU8.buffer.byteLength);
                        previous=now;
                        return old.apply(this,args);
                    };
                }""")
            page.wait_for_function("""() => window.openitgMenuState?.screen==='ScreenTitleMenu' &&
                openitgMenuState.ready""",timeout=60000)
            # Demonstrate actual native acceptance before catalog readiness;
            # a rendered title alone is not proof of an interactive core.
            page.keyboard.press("Enter",delay=80)
            page.wait_for_function("() => window.openitgMenuAccepted?.screen==='ScreenTitleMenu'",timeout=15000)
            report["first_native_input_ms"]=round((time.monotonic()-start)*1000)
            report["title_acceptance"]=page.evaluate("() => openitgMenuAccepted")
            if require_pending:assert report["title_acceptance"]["libraryPending"], report["title_acceptance"]
            page.wait_for_function("() => Module.gameScreen==='ScreenSelectStyle2'",timeout=60000)
            page.locator("#canvas").screenshot(path=str(round_dir/"native-style.png"))
            page.wait_for_function("""() => openitgMenuState?.screen==='ScreenSelectStyle2' &&
                openitgMenuState.ready""",timeout=60000)
            choice=page.evaluate("() => openitgMenuState.choice")
            page.keyboard.press("ArrowRight",delay=80)
            page.wait_for_function("choice => openitgMenuState.choice!==choice",arg=choice,timeout=15000)
            hold_preview_art=bool(expected["demo-manifest.json"].get("catalogIndex")) and require_pending and expected_songs is None
            if hold_preview_art:
                arm_preview_artwork_gate(page)
                arm_cdtitle_gate(page)
            page.keyboard.press("Enter",delay=80)
            page.wait_for_function("() => Module.gameScreen==='ScreenSelectMusic'",timeout=180000)
            report["style_to_music"]=verify_style_song_transition(page)
            assert page.evaluate("() => Module.songLibraryReady === true && openitgDiagnostics.players.every(Boolean)")
            report["song_metadata_ready_ms"]=page.evaluate("() => openitgPerformance.startup.songLibraryReadyMs")
            report["catalog_index"]=page.evaluate("() => openitgPerformance.catalogIndex")
            if expected["demo-manifest.json"].get("catalogIndex"):
                index=report["catalog_index"]
                assert index["used"] and not index["fallback"] and index["startupAssetReads"]==0,index
            report["selection_before_full_catalog"]=page.evaluate("() => !Module.libraryReady")
            held=page.evaluate("() => !!window.openitgHoldCatalog")
            if held:
                assert report["selection_before_full_catalog"], "Wheel waited for the held catalog"
                assert not page.evaluate("()=>window.openitgHeldSongScan"), "Index attempted a full song scan"
            else:
                page.wait_for_function("() => Module.libraryReady === true",timeout=180000)
                report["library_ready_ms"]=page.evaluate("() => openitgPerformance.startup.libraryReadyMs")
            if expected_songs is not None:
                catalog=page.evaluate("""() => ({
                    songs:openitgPerformance.library.songs,courses:openitgPerformance.library.courses,io:{...openitgPerformance.io},
                    heapBytes:Module.HEAPU8.buffer.byteLength,
                    shared:openitgPages.sharedPack.snapshot(),
                    windowChunks:openitgStaticChunks.size,
                    frames:window.openitgCatalogFrameProbe,
                    tasks:openitgPages.catalogTaskTimings,
                    rendering:openitgPerformance.catalogRendering
                })""")
                gaps=sorted(catalog["frames"].pop("gaps"))
                assert gaps, "No native catalog presentation samples"
                catalog["frames"]["p95Ms"]=gaps[(95*len(gaps)+99)//100-1]
                report["large_catalog"]=catalog
                print("Large native catalog:",json.dumps(catalog),flush=True)
                assert catalog["songs"]==expected_songs and catalog["courses"]==108,catalog
                assert catalog["io"]["mainMisses"]==0,catalog
                assert catalog["windowChunks"]<=24,catalog
                assert catalog["shared"]["capacityBytes"]==16*1024*1024,catalog
                # Explicit test budget for 1,000 small charts, not a claim
                # about every user library or arbitrary full-size media.
                assert catalog["heapBytes"]<=256*1024*1024,catalog
                # Leave 1 ms for compositor/scheduler jitter around the 20 fps floor.
                require_pacing(catalog["frames"]["p95Ms"]<=51,round_dir.name,"catalog p95 <= 51ms",catalog["frames"]["p95Ms"])
                require_pacing(catalog["frames"]["maxMs"]<=250,round_dir.name,"catalog max <= 250ms",catalog["frames"]["maxMs"])
            # The public pack includes user songs. Use the actual music wheel,
            # never a debug setter, to find the deterministic fixture.
            target="songs/browser verification/clock test"
            page.wait_for_function("() => window.openitgSongChoice && !openitgSongChoice.transitioning",timeout=60000)
            max_moves=min(4000,2*page.evaluate("() => openitgPerformance.library.songs")+32)
            for _ in range(max_moves):
                wheel=page.evaluate("() => openitgWheelSelection")
                if wheel["song"].strip("/").replace("//","/").lower()==target:break
                key="Enter" if wheel["section"].casefold()=="browser verification" else "ArrowRight"
                page.keyboard.press(key,delay=80)
                # Wait for the native wheel's movement/selection messages.
                page.wait_for_timeout(350)
            else:
                raise RuntimeError("Fixture not reachable through native wheel")
            if hold_preview_art:
                report["preview_while_artwork_held"]=verify_preview_artwork_gate(page,records)
                report["banner_while_cdtitle_held"]=verify_banner_before_cdtitle(page,records)
            page.locator("#canvas").screenshot(path=str(round_dir/"native-song-select.png"))
            selection=time.monotonic()
            if hold_preview_art: arm_stage_media_gate(page)
            confirm_fixture_song(page)
            if hold_preview_art:
                report["stage_while_media_pending"]=verify_stage_media_gate(page)
            page.wait_for_function("""() => Module.gameScreen==='ScreenGameplay' &&
                openitgDiagnostics.music>0.3""",timeout=180000)
            report["gameplay_ready_ms"]=round((time.monotonic()-selection)*1000)
            if held:
                assert page.evaluate("()=>Module.songLibraryReady && !Module.libraryReady"), "Gameplay waited for catalog"
                report["gameplay_before_full_catalog"]=True
                # Release the artificial course hold in active gameplay.
                # Native maintenance must remain suspended until a menu.
                task_count=page.evaluate("()=>openitgPages.catalogTaskTimings.count")
                page.evaluate("()=>{window.openitgHoldCatalog=false;}")
            assert page.evaluate("() => openitgDiagnostics.songDir.toLowerCase().replace(/\\/+/g,'/').replace(/^\\/|\\/$/g,'')")==target
            baseline=page.evaluate("() => ({audio:openitgAudio.snapshot(),io:{...openitgPerformance.io},shared:openitgPages.sharedPack.snapshot()})")
            page.locator("#canvas").screenshot(path=str(round_dir/"native-gameplay.png"))
            assert page.evaluate("() => openitgDiagnostics.beat") < FIRST_BEAT-0.1
            page.evaluate("() => {window.fixtureKeys=[];window.fixturePresses=[];}")
            for beat in range(FIRST_BEAT,FIRST_BEAT+TAP_COUNT):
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
                if page.evaluate("() => Module.gameScreen")!="ScreenGameplay":break
            page.wait_for_timeout(150)
            page.evaluate("""() => {for(const code of window.fixtureKeys)
                document.dispatchEvent(new KeyboardEvent("keyup",{code,bubbles:true}));}""")
            presses=page.evaluate("() => window.fixturePresses")
            assert len(presses)==TAP_COUNT
            end=page.evaluate("() => ({audio:openitgAudio.snapshot(),io:{...openitgPerformance.io},shared:openitgPages.sharedPack.snapshot(),heapBytes:Module.HEAPU8.buffer.byteLength,performance:openitgPerformance})")
            report["gameplay"]=end
            if held:
                assert page.evaluate("()=>!Module.libraryReady && openitgPages.catalogTaskTimings.count") == task_count
                report["catalog_paused_during_gameplay"]=True
            assert end["audio"]["missing"]==baseline["audio"]["missing"]
            assert end["audio"]["sourceUnderruns"]==baseline["audio"]["sourceUnderruns"]
            assert end["io"]["mainGameplayMisses"]==baseline["io"]["mainGameplayMisses"]
            assert end["shared"]["workerNetworkMisses"]==baseline["shared"]["workerNetworkMisses"]
            page.wait_for_function("() => Module.gameScreen.startsWith('ScreenEvaluation')",timeout=60000)
            page.wait_for_timeout(3500)
            engine=page.evaluate("() => openitgDiagnostics")
            assert engine["hits"]==[TAP_COUNT,TAP_COUNT] and min(engine["scores"])>0,engine
            report["hits"]=engine["hits"]
            report["judgment_latency"]=check_judgments(engine,presses)
            page.locator("#canvas").screenshot(path=str(round_dir/"native-evaluation.png"))
            g=end["performance"]["gameplay"]
            fps=1000*g["frames"]/g["elapsedMs"]
            over50=g["over50ms"]/g["frames"]
            report["gameplay_pacing"]={"fps":fps,"over50_fraction":over50,"max_ms":g["maxGapMs"]}
            require_pacing(fps>=28 and over50<0.02,round_dir.name,"gameplay >=28fps and <2% over 50ms",report["gameplay_pacing"])
            report["final_io"]=page.evaluate("() => ({...openitgPerformance.io})")
            report["final_heap_bytes"]=page.evaluate("() => Module.HEAPU8.buffer.byteLength")
            assert report["final_heap_bytes"]<=256*1024*1024,report["final_heap_bytes"]
            if held:
                page.keyboard.press("Enter",delay=80)
                page.wait_for_function("()=>Module.gameScreen==='ScreenSelectMusic' || Module.gameScreen==='ScreenTitleMenu'",timeout=60000)
                page.wait_for_function("()=>Module.libraryReady===true",timeout=180000)
                report["library_ready_ms"]=page.evaluate("()=>openitgPerformance.startup.libraryReadyMs")
                report["library_readiness_includes_deliberate_hold"]=True
                page.evaluate("""()=>{const u=new URL(location.href);u.searchParams.delete('holdcatalog');
                    history.replaceState(null,'',u.href);}""")
            if expected_songs is not None:
                full=page.evaluate("() => window.openitgFullFrameProbe")
                gaps=sorted(full.pop("gaps"))
                assert len(gaps)==full["frames"] and gaps,full
                full["p95Ms"]=gaps[(95*len(gaps)+99)//100-1]
                report["full_pacing"]=full
                print("Full native large-library round:",json.dumps({"phase":round_dir.name,
                    "frames":full,"gameplay":report["gameplay_pacing"],"io":report["final_io"],
                    "heap":report["final_heap_bytes"]}),flush=True)
                require_pacing(full["p95Ms"]<=50,round_dir.name,"complete-path p95 <= 50ms",full["p95Ms"])
                require_pacing(full["maxMs"]<=250,round_dir.name,"complete-path max <= 250ms",full["maxMs"])
                assert full["maxHeapBytes"]<=256*1024*1024,full
                assert report["final_io"]["mainMisses"]==0,report["final_io"]
        try:
            # Pages/CDN propagation is asynchronous. Require the exact
            # published manifests before testing, never a previous release.
            deadline=time.monotonic()+180
            while True:
                try:
                    matched=True
                    for name,data in expected.items():
                        response=context.request.get(urljoin(url,name)+"?verify="+data["version"],
                            headers={"Cache-Control":"no-cache"},timeout=15000)
                        matched=matched and response.ok and response.json()==data
                    # Shell-only changes may retain the same WASM/pack
                    # digests. Verify both HTML entry points as well.
                    if matched:
                        for name in ("index.html","audio-test.html"):
                            body=(site/name).read_bytes()
                            digest=hashlib.sha256(body).hexdigest()
                            response=context.request.get(urljoin(url,name)+"?verify="+digest,
                                headers={"Cache-Control":"no-cache"},timeout=15000)
                            matched=matched and response.ok and response.body()==body
                    if matched:break
                except Exception:
                    matched=False
                if time.monotonic()>=deadline:
                    raise RuntimeError("Exact deployed manifests unavailable")
                page.wait_for_timeout(2000)
            # Real touch events on the isolated audio probe, with no game
            # or content requests. This validates controls, not physical latency.
            touch=browser.new_context(viewport={"width":393,"height":320},is_mobile=True,has_touch=True)
            try:
                probe=touch.new_page()
                probe.goto(urljoin(url,"audio-test.html"),wait_until="domcontentloaded")
                for mode in ("interactive","exact","media"):
                    probe.locator(f'button[data-mode="{mode}"]').tap()
                    probe.wait_for_function("mode => document.querySelector('#report').dataset.mode===mode",arg=mode,timeout=15000)
                result["standalone_audio_test"]=probe.locator("#report").inner_text()
            finally:
                touch.close()
            link={"offline":False,"latency":80,"downloadThroughput":3*1024*1024,
                  "uploadThroughput":1024*1024}
            cdp.send("Network.emulateNetworkConditions",link)
            result["link"]=link
            start=time.monotonic()
            # No extra gameplay round: use the actual cold scored release
            # test to prove the native wheel and song remain playable while
            # the rest of the catalog is unavailable. Stress run retains its
            # original complete-catalog metrics.
            hold_catalog=expected_songs is None and bool(expected["demo-manifest.json"].get("catalogIndex"))
            if hold_catalog:
                page.add_init_script("""(() => {
                    if(!new URLSearchParams(location.search).has('holdcatalog'))return;
                    let state;
                    window.openitgHoldCatalog=true;
                    Object.defineProperty(window,'openitgPages',{configurable:true,get(){return state;},set(p){
                        state=p; let prepare;
                        Object.defineProperty(p,'prepareLibraryTask',{configurable:true,get(){return prepare;},set(fn){
                            prepare=key=>{
                                if(window.openitgHoldCatalog && key.startsWith('1:')){
                                    window.openitgHeldSongScan=key;return false;
                                }
                                if(window.openitgHoldCatalog && key.startsWith('4:'))return false;
                                return fn(key);
                            };
                        }});
                    }});
                })()""")
            page.goto(url+"?diagnostics=1"+("&holdcatalog=1" if hold_catalog else ""),wait_until="commit")
            page.wait_for_function("""() => Module?.gameScreen === 'ScreenTitleMenu' ||
                window.openitgPagesError""",timeout=180000)
            assert not page.evaluate("() => window.openitgPagesError || null")
            assert page.evaluate("() => crossOriginIsolated && openitgEngineDownload.verified")
            assert page.evaluate("() => openitgPages.manifest.version")==expected["demo-manifest.json"]["version"]
            assert page.evaluate("() => openitgPages.manifest.screenTextures.ScreenSelectStyle2.length>0")
            result["cold_title_ms"]=round((time.monotonic()-start)*1000)
            if expected_songs is not None:
                # Actual native chart/media in the stress pack have logical
                # addresses above signed 32-bit range, without a 2 GiB transfer.
                high_offset=page.evaluate("() => openitgPages.manifest.files['Songs/Browser Verification/Clock Test/clock.ogg'][0]")
                assert high_offset >= 2**31,high_offset
                result["stress_audio_pack_offset"]=high_offset
            play_round(result,output,start,True)
            result["cold_transfers"]=transfer_summary(0)
            offset=len(transfers)
            start=time.monotonic()
            if skip_warm_gameplay:
                page.goto(url+"?diagnostics=1&audio-debug=1",wait_until="commit")
            else:
                page.reload(wait_until="commit")
            page.wait_for_function("() => Module?.gameScreen==='ScreenTitleMenu' || window.openitgPagesError",timeout=180000)
            assert not page.evaluate("() => window.openitgPagesError || null")
            result["warm_title_ms"]=round((time.monotonic()-start)*1000)
            assert page.evaluate("() => crossOriginIsolated && openitgEngineDownload.verified")
            assert page.evaluate("() => openitgPages.manifest.version")==expected["demo-manifest.json"]["version"]
            page.locator("#canvas").screenshot(path=str(output/"native-warm-title.png"))
            # Routine deploys already played a complete chart cold. Warm
            # reload still proves real native input and catalog readiness;
            # keep the second complete chart for the extended test.
            warm=result["warm"]={}
            if skip_warm_gameplay:
                assert expected_songs is None, "Stress tests require full cold and warm routes"
                page.wait_for_function("() => window.openitgMenuState?.screen==='ScreenTitleMenu' && openitgMenuState.ready",timeout=60000)
                # The diagnostic toolbar must be tappable on a compact screen.
                page.set_viewport_size({"width":393,"height":320})
                page.locator("#audio-debug-ping").click()
                page.wait_for_function("() => document.querySelector('#audio-debug-result').dataset.count==='1'",timeout=15000)
                warm["diagnostic_beep"]=page.locator("#audio-debug-result").inner_text()
                page.evaluate("() => document.getElementById('audio-debug').hidden=true")
                page.set_viewport_size({"width":1280,"height":960})
                # Exercise the actual shipped title sound, not only the
                # generated click used by the standalone engine fixture.
                page.locator("#canvas").click(position={"x":100,"y":100})
                page.wait_for_function("() => openitgAudio?.context.state==='running'",timeout=15000)
                start_choice=page.evaluate("() => openitgMenuState.choice")
                count=page.evaluate("() => openitgAudio.feedback?.played||0")
                page.locator("#controls-toggle").click()
                page.locator("button[data-code='ArrowDown']").click()
                page.wait_for_function("choice => openitgMenuState.choice!==choice",arg=start_choice,timeout=15000)
                page.wait_for_function("n => openitgAudio.feedback?.played===n+1",arg=count,timeout=15000)
                warm["actual_title_feedback"]=page.evaluate("() => openitgAudio.feedback.last")
                assert warm["actual_title_feedback"]["nonzero"]>0,warm
                page.locator("button[data-code='ArrowUp']").click()
                page.wait_for_function("choice => openitgMenuState.choice===choice",arg=start_choice,timeout=15000)
                page.wait_for_function("n => openitgAudio.feedback?.played===n+2",arg=count,timeout=15000)
                page.locator("#controls-toggle").click()
                before=arm_style_transition_regression(page)
                page.keyboard.press("Enter",delay=80)
                page.wait_for_function("() => window.openitgMenuAccepted?.screen==='ScreenTitleMenu'",timeout=15000)
                warm["title_acceptance"]=page.evaluate("() => openitgMenuAccepted")
                verify_style_transition_regression(page,before)
                warm["viewport_fit"]=warm["transition_blank"]=True
                page.wait_for_function("() => Module.gameScreen==='ScreenSelectStyle2'",timeout=60000)
                page.wait_for_function("() => openitgMenuState?.screen==='ScreenSelectStyle2' && openitgMenuState.ready",timeout=60000)
                choice=page.evaluate("() => openitgMenuState.choice")
                page.keyboard.press("ArrowRight",delay=80)
                page.wait_for_function("choice => openitgMenuState.choice!==choice",arg=choice,timeout=15000)
                page.keyboard.press("Enter",delay=80)
                page.wait_for_function("() => Module.gameScreen==='ScreenSelectMusic'",timeout=180000)
                warm["style_to_music"]=verify_style_song_transition(page)
                assert page.evaluate("() => Module.songLibraryReady === true && openitgDiagnostics.players.every(Boolean)")
                warm["selection_before_full_catalog"]=page.evaluate("() => !Module.libraryReady")
                page.wait_for_function("() => Module.libraryReady === true",timeout=180000)
                warm["library_ready_ms"]=page.evaluate("() => openitgPerformance.startup.libraryReadyMs")
                result["warm_gameplay_skipped"]=True
            else:
                play_round(warm,output/"warm",start,False)
            result["warm_library_ms"]=warm["library_ready_ms"]
            result["warm_transfers"]=transfer_summary(offset)
            if skip_warm_gameplay:
                # A tiny local pack from generated test material only; no
                # user's private archive is needed or included in CI.
                base=expected["demo-manifest.json"]
                prefix="Songs/Browser Verification/Clock Test/"
                with tempfile.TemporaryDirectory(prefix="openitg-private-") as directory:
                    directory=Path(directory)
                    content=directory/"content"
                    song=content/"Songs"/"Private Verification"/"Private Clock"
                    song.mkdir(parents=True)
                    for name,(offset,size) in base["files"].items():
                        if not name.startswith(prefix) or "/" in name[len(prefix):]:
                            continue
                        # Use existing generated fixture bytes already in the
                        # local build, not a downloaded song.
                        if not name.endswith((".sm",".ogg",".png")):continue
                        data=bytearray()
                        while len(data)<size:
                            absolute=offset+len(data)
                            i,relative=divmod(absolute,base["chunkSize"])
                            chunk=(site/"packs"/base["version"]/f"{i}.bin").read_bytes()
                            assert chunk[0]==1
                            data.extend(chunk[1+relative:1+relative+min(size-len(data),base["chunkSize"]-relative)])
                        if name.endswith(".sm"):
                            data=bytes(data).replace(b"#TITLE:Browser Clock Test;",b"#TITLE:Private Clock;").replace(b"#MUSIC:clock.ogg;",b"#MUSIC:old-filename.ogg;")
                        (song/name[len(prefix):]).write_bytes(data)
                    pack=directory/"test.itgpack"
                    prepare_private_pack(content,pack,directory/"report.json")
                    assert json.loads((directory/"report.json").read_text())["repaired_music"]
                    before_songs=page.evaluate("() => openitgPerformance.library.songs")
                    page.goto(url+"?private=1&diagnostics=1",wait_until="domcontentloaded")
                    page.locator("#private-pack-input").set_input_files(str(pack))
                    page.wait_for_function("() => Module?.gameScreen==='ScreenTitleMenu' || window.openitgPagesError",timeout=180000)
                    assert not page.evaluate("() => window.openitgPagesError || null")
                    assert page.evaluate("""() => openitgPages.privatePack.imported>0 &&
                        openitgPages.manifest.files['Songs/Private Verification/Private Clock/clock.ogg'][0]
                            >= openitgPages.privatePack.start*1048576 &&
                        !openitgPages.manifest.files['Cache/index.cache']""")
                    page.wait_for_function("() => openitgMenuState?.screen==='ScreenTitleMenu' && openitgMenuState.ready",timeout=60000)
                    page.locator("#canvas").click(position={"x":100,"y":100})
                    page.keyboard.press("Enter",delay=80)
                    page.wait_for_function("() => Module.gameScreen==='ScreenSelectStyle2' && openitgMenuState?.ready",timeout=60000)
                    page.keyboard.press("Enter",delay=80)
                    page.wait_for_function("() => Module.gameScreen==='ScreenSelectMusic' && Module.libraryReady",timeout=180000)
                    count=page.evaluate("() => openitgPerformance.library.songs")
                    assert count==before_songs+1,(before_songs,count)
                    result["private_mount"]={"public_songs":before_songs,"combined_songs":count,
                        "local_assets":page.evaluate("() => openitgPages.privatePack.imported")}
            if expected_songs is not None:
                assert page.evaluate("() => [openitgPerformance.library.songs,openitgPerformance.library.courses]")==[expected_songs,108]
                result["warm_heap_bytes"]=warm["large_catalog"]["heapBytes"]
                assert result["warm_heap_bytes"]<=256*1024*1024
            result["acceptance_failures"]=acceptance_failures
            assert not acceptance_failures,acceptance_failures
            assert not errors, errors
            result["passed"]=True
            print("Exact deployed native verification:",json.dumps(result),flush=True)
        except Exception:
            try:
                result["failure"]=page.evaluate("""() => ({screen:Module?.gameScreen,
                    wheel:window.openitgWheelSelection,menu:window.openitgMenuState,
                    io:window.openitgPerformance?.io,error:window.openitgPagesError})""")
                page.screenshot(path=str(output/"failure.png"))
            except Exception:
                pass
            raise
        finally:
            (output/"result.json").write_text(json.dumps({**result,"errors":errors},indent=2))
            (output/"console.json").write_text(json.dumps(records,indent=2))
            browser.close()


def run_course(site, output, skip_frame_pacing_gates=False):
    """Use actual native menus, course wheel, transition and score handlers."""
    output.mkdir(parents=True,exist_ok=True)
    manifest=json.loads((site/"demo-manifest.json").read_text())
    start,size=manifest["files"]["Songs/Browser Verification/Clock Second/second.wav"]
    first_chunk,last_chunk=start//manifest["chunkSize"],(start+size-1)//manifest["chunkSize"]
    delivery={"armed":False,"until":0.0,"attempts":[],"blocked":False}
    class CourseHost(SimpleHTTPRequestHandler):
        def do_GET(self):
            path=self.path.split("?",1)[0]
            key=path.rsplit("/",1)[-1][:-4]
            if "/packs/" in path and path.endswith(".bin") and key.isdigit() and first_chunk<=int(key)<=last_chunk:
                if delivery["armed"]:
                    delivery["armed"]=False
                    delivery["until"]=time.monotonic()+2
                if delivery["blocked"] or time.monotonic()<delivery["until"]:
                    delivery["attempts"].append(self.path)
                    self.send_error(503,"Course preparation outage")
                    return
            super().do_GET()
    result,errors,records={"frame_pacing_gates_enabled":not skip_frame_pacing_gates},[],[]
    with ThreadingHTTPServer(("127.0.0.1",0),
                             partial(CourseHost,directory=site.resolve().parent)) as server:
        thread=threading.Thread(target=server.serve_forever,daemon=True)
        thread.start()
        try:
            with sync_playwright() as pw:
                browser=pw.chromium.launch(headless=False,args=["--no-sandbox","--disable-dev-shm-usage",
                    "--use-gl=angle","--use-angle=swiftshader","--enable-unsafe-swiftshader"])
                page=browser.new_page(viewport={"width":1280,"height":960})
                page.on("pageerror",lambda e: errors.append(str(e)))
                page.on("console",lambda m: records.append({"type":m.type,"text":m.text}))
                link=page.context.new_cdp_session(page)
                link.send("Network.enable")
                url=f"http://127.0.0.1:{server.server_port}/{site.name}/?diagnostics=1"
                try:
                    page.goto(url,wait_until="commit")
                    page.wait_for_function("() => Module?.libraryReady===true && openitgMenuState?.screen==='ScreenTitleMenu' && openitgMenuState.ready",timeout=180000)
                    # Home menu choice 03 is Nonstop. Select through actual
                    # arrow events and observe native menu indices.
                    for _ in range(10):
                        choice=page.evaluate("() => openitgMenuState.choice")
                        if choice==2:break
                        page.keyboard.press("ArrowDown",delay=80)
                        page.wait_for_function("old => openitgMenuState.choice!==old",arg=choice,timeout=5000)
                    else:raise RuntimeError("Nonstop menu choice not reachable")
                    page.keyboard.press("Enter",delay=80)
                    page.wait_for_function("() => openitgMenuState?.screen==='ScreenSelectStyle2' && openitgMenuState.ready",timeout=60000)
                    page.keyboard.press("ArrowRight",delay=80)
                    page.wait_for_function("() => openitgMenuState.choice===1",timeout=10000)
                    page.keyboard.press("Enter",delay=80)
                    page.wait_for_function("() => Module.gameScreen==='ScreenSelectMusicCourse' && window.openitgSongChoice && !window.openitgSongChoice.transitioning && window.openitgWheelSelection",timeout=90000)
                    def play_course(report,round_dir,inject_outage,cancel_next=False):
                        round_dir.mkdir(parents=True,exist_ok=True)
                        failure_offset=len(delivery["attempts"])
                        for _ in range(256):
                            wheel=page.evaluate("() => openitgWheelSelection")
                            if wheel.get("course","").lower().endswith("/clock pair.crs"):break
                            page.keyboard.press("Enter" if wheel["section"].casefold()=="browser verification" else "ArrowRight",delay=80)
                            page.wait_for_timeout(350)
                        else:raise RuntimeError("Fixed course not reachable through native wheel")
                        page.locator("#canvas").screenshot(path=str(round_dir/"native-course-selection.png"))
                        link.send("Network.emulateNetworkConditions",{"offline":False,"latency":180,
                            "downloadThroughput":768*1024,"uploadThroughput":256*1024})
                        page.keyboard.press("Enter",delay=80)
                        all_presses=[]
                        report["songs"]=[]
                        def snapshot():
                            return page.evaluate("() => ({audio:openitgAudio.snapshot(),io:{...openitgPerformance.io},shared:openitgPages.sharedPack.snapshot(),pinned:openitgPages.pinnedPack.snapshot(),heap:Module.HEAPU8.buffer.byteLength,pacing:{...openitgPerformance.gameplay}})")
                        course_before=None
                        previous_finished=None
                        previous_end=None
                        for number,name in enumerate(("clock test","clock second")):
                            target="songs/browser verification/"+name
                            page.wait_for_function("""target=>Module.gameScreen==='ScreenGameplay' &&
                                openitgDiagnostics.songDir.toLowerCase().split('/').filter(Boolean).join('/')===target &&
                                openitgDiagnostics.music>0.3""",arg=target,timeout=180000)
                            assert page.evaluate("() => openitgDiagnostics.players.every(Boolean)")
                            assert page.evaluate("() => openitgDiagnostics.beat")<FIRST_BEAT-0.1
                            baseline=snapshot()
                            if course_before is None:
                                course_before=baseline
                                # The next-song warm-up starts after two seconds
                                # of native playback. Fail actual second-song
                                # media requests, not first-song assets.
                                if cancel_next:delivery["blocked"]=True
                                elif inject_outage:delivery["armed"]=True
                            else:
                                report["transition_wall_ms"]=round((time.monotonic()-previous_finished)*1000)
                                for counter in ("missing","sourceUnderruns","underruns"):
                                    assert baseline["audio"][counter]==previous_end["audio"][counter],(previous_end,baseline)
                            assert baseline["io"]["songPreparation"]["ready"],baseline
                            page.locator("#canvas").screenshot(path=str(round_dir/f"native-course-song-{number+1}.png"))
                            page.evaluate("() => {window.fixtureKeys=[];window.fixturePresses=[];}")
                            for beat in range(FIRST_BEAT,FIRST_BEAT+TAP_COUNT):
                                page.wait_for_function("""beat=>{
                                    const d=openitgDiagnostics;
                                    if(d.screen!=='ScreenGameplay'||d.beat<beat-0.04)return false;
                                    const direction=beat%4,stamp=performance.now();
                                    const emit=(type,code)=>document.dispatchEvent(new KeyboardEvent(type,{code,bubbles:true,cancelable:true}));
                                    for(const code of fixtureKeys)emit("keyup",code);
                                    window.fixtureKeys=[["ArrowLeft","ArrowDown","ArrowUp","ArrowRight"][direction],
                                        ["Numpad4","Numpad2","Numpad8","Numpad6"][direction]];
                                    for(const code of fixtureKeys)emit("keydown",code);
                                    fixturePresses.push({beat,stamp,observedBeat:d.beat});
                                    return true;
                                }""",arg=beat,timeout=20000)
                            page.wait_for_timeout(150)
                            page.evaluate("() => {for(const code of fixtureKeys)document.dispatchEvent(new KeyboardEvent('keyup',{code,bubbles:true}));}")
                            presses=page.evaluate("() => fixturePresses")
                            assert len(presses)==TAP_COUNT
                            all_presses.extend(presses)
                            end=snapshot()
                            d=page.evaluate("() => openitgDiagnostics")
                            assert d["hits"]==[TAP_COUNT*(number+1)]*2,d
                            assert end["audio"]["missing"]==baseline["audio"]["missing"],(baseline,end)
                            assert end["audio"]["sourceUnderruns"]==baseline["audio"]["sourceUnderruns"],(baseline,end)
                            assert end["audio"]["underruns"]==baseline["audio"]["underruns"],(baseline,end)
                            frames=end["pacing"]["frames"]-baseline["pacing"]["frames"]
                            elapsed=end["pacing"]["elapsedMs"]-baseline["pacing"]["elapsedMs"]
                            over50=end["pacing"]["over50ms"]-baseline["pacing"]["over50ms"]
                            pacing={"fps":frames*1000/elapsed,"over50_fraction":over50/frames,"frames":frames}
                            if not skip_frame_pacing_gates:
                                assert pacing["fps"]>=28 and pacing["over50_fraction"]<0.02,pacing
                            else:
                                print("Frame-pacing gates disabled; retaining measured metrics.",flush=True)
                            assert end["io"]["mainGameplayMisses"]==course_before["io"]["mainGameplayMisses"],end
                            assert end["shared"]["workerNetworkMisses"]==course_before["shared"]["workerNetworkMisses"],end
                            assert end["heap"]<=256*1024*1024,end
                            report["songs"].append({"dir":target,"hits":d["hits"],"scores":d["scores"],
                                "before":baseline,"after":end,"pacing":pacing})
                            if number==0:
                                warm=end["io"].get("courseWarmup",{})
                                assert warm.get("dir")=="songs/browser verification/clock second",warm
                                if cancel_next:
                                    assert not warm.get("ready") and warm.get("failures",0)>0,warm
                                    page.wait_for_function("""() => {
                                        const s=openitgPerformance.io.songPreparation;
                                        return Module.gameScreen==='ScreenGameplay' &&
                                            s?.dir==='songs/browser verification/clock second' &&
                                            !s.ready && s.failures>0;
                                    }""",timeout=90000)
                                    report["pending_next_song"]=snapshot()
                                    assert delivery["attempts"][failure_offset:],delivery
                                    page.keyboard.press("Escape",delay=2000)
                                    page.wait_for_function("() => Module.gameScreen==='ScreenSelectMusicCourse'",timeout=60000)
                                    delivery["blocked"]=False
                                    page.wait_for_function("""() => openitgSongChoice &&
                                        !openitgSongChoice.transitioning && !openitgSongChoice.chosen &&
                                        window.openitgWheelSelection""",timeout=60000)
                                    report["released"]=page.evaluate("() => openitgPages.reservationSnapshot()")
                                    assert report["released"]=={"active":False,"dir":None,"fixedSlots":0,"warmup":False},report
                                    report["decoder_release"]=check_movie_release(page)
                                    cancelled=snapshot()
                                    report["after_cancel"]=cancelled
                                    assert cancelled["io"]["mainMisses"]==course_before["io"]["mainMisses"],(course_before,cancelled)
                                    assert cancelled["shared"]["workerNetworkMisses"]==course_before["shared"]["workerNetworkMisses"],(course_before,cancelled)
                                    assert page.evaluate("() => openitgDiagnostics.profileCourseRecent")==0
                                    assert cancelled["heap"]<=256*1024*1024
                                    report["after_cancel"]=cancelled
                                    report["failed_delivery_attempts"]=delivery["attempts"][failure_offset:]
                                    page.locator("#canvas").screenshot(path=str(round_dir/"native-cancelled-next-song.png"))
                                    report["passed"]=True
                                    return
                                assert warm.get("ready"),warm
                                if inject_outage:
                                    assert warm.get("loadedChunks",0)>0 and warm.get("failures",0)>0,warm
                                else:
                                    assert warm.get("loadedChunks",0)+warm.get("reusedChunks",0)>0,warm
                                report["next_song_warmup"]=warm
                                previous_finished=time.monotonic()
                                previous_end=end
                        page.wait_for_function("() => openitgDiagnostics.screen.startsWith('ScreenEvaluation')",timeout=60000)
                        engine=page.evaluate("() => openitgDiagnostics")
                        assert engine["hits"]==[2*TAP_COUNT]*2 and min(engine["scores"])>0,engine
                        report["judgment_latency"]=check_judgments(engine,all_presses,2*TAP_COUNT)
                        report["exact_scores"]=check_course_scores(engine,all_presses,
                            [song["scores"] for song in report["songs"]])
                        report["failed_delivery_attempts"]=delivery["attempts"][failure_offset:]
                        if inject_outage:assert report["failed_delivery_attempts"],"No inter-song pack outage was exercised"
                        # Match the settled native evaluation capture used for single songs.
                        page.wait_for_timeout(3500)
                        page.locator("#canvas").screenshot(path=str(round_dir/"native-course-evaluation.png"))
                        assert not errors,errors
                        report["evaluation_heap_bytes"]=page.evaluate("() => Module.HEAPU8.buffer.byteLength")
                        assert report["evaluation_heap_bytes"]<=256*1024*1024,report["evaluation_heap_bytes"]
                        native=page.evaluate("() => ({count:openitgDiagnostics.profileCourseRecent, scores:[openitgDiagnostics.profileCoursePrevious,openitgDiagnostics.profileCourseLast]})")
                        assert sorted(native["scores"])==sorted(engine["scores"]), (native,engine["scores"])
                        report["native_profile"]=native
                        report["released"]=page.evaluate("() => openitgPages.reservationSnapshot()")
                        assert report["released"]=={"active":False,"dir":None,"fixedSlots":0,"warmup":False},report
                        report["decoder_release"]=check_movie_release(page)
                        report["passed"]=True
                    first={}
                    time_origin=page.evaluate("() => performance.timeOrigin")
                    interrupted=result["interrupted_next_song"]={}
                    play_course(interrupted,output/"interrupted-next-song",False,True)
                    assert page.evaluate("() => performance.timeOrigin")==time_origin
                    play_course(first,output,True)
                    result.update({k:v for k,v in first.items() if k!="passed"})
                    result["repeated_courses"]=[]
                    # In native Event Mode, evaluation returns directly to
                    # the course wheel. Repeat without page navigation,
                    # cache clearing, debug setters or new Wasm instances.
                    for attempt in (2,3):
                        page.keyboard.press("Enter",delay=80)
                        page.wait_for_function("""() => Module.gameScreen==='ScreenSelectMusicCourse' &&
                            window.openitgSongChoice && !window.openitgSongChoice.transitioning &&
                            !window.openitgSongChoice.chosen && window.openitgWheelSelection""",timeout=60000)
                        assert page.evaluate("() => performance.timeOrigin")==time_origin
                        repeat={"attempt":attempt}
                        result["repeated_courses"].append(repeat)
                        play_course(repeat,output/f"repeat-{attempt}",False)
                        assert repeat["evaluation_heap_bytes"]<=first["evaluation_heap_bytes"]+16*1024*1024,repeat["evaluation_heap_bytes"]
                        print("Repeated native course:",json.dumps({"attempt":attempt,"scores":repeat["exact_scores"],
                            "heap":repeat["evaluation_heap_bytes"],"transition_ms":repeat["transition_wall_ms"],
                            "warmup":repeat["next_song_warmup"]}),flush=True)
                    result["same_session"]=True
                    completed=[first,*result["repeated_courses"]]
                    expected_scores=[score for report in completed for score in report["songs"][-1]["scores"]]
                    assert [report["native_profile"]["count"] for report in completed]==[2,4,6],completed
                    def persisted_course_scores():
                        page.wait_for_function("() => openitgPages.pending===0",timeout=60000)
                        xml=page.evaluate("""async () => {
                            const response=await fetch('./state/Data/MachineProfile/Stats.xml',{cache:'no-store'});
                            if(!response.ok)throw Error('Machine profile: '+response.status);
                            return response.text();
                        }""")
                        tree=ET.fromstring(xml)
                        return {"recent":[int(node.text) for node in tree.findall("./RecentCourseScores//HighScore/Score")],
                            "high":[int(node.text) for node in tree.findall("./CourseScores//HighScore/Score")]}
                    saved=persisted_course_scores()
                    assert saved["recent"]==expected_scores,(saved,expected_scores)
                    assert saved["high"] and max(saved["high"])==max(expected_scores),saved
                    result["persisted_course_scores"]=saved
                    # Fourth attempt uses the same native wheel and actually
                    # registers a note, then backs out without evaluation.
                    page.keyboard.press("Enter",delay=80)
                    page.wait_for_function("""() => Module.gameScreen==='ScreenSelectMusicCourse' &&
                        window.openitgSongChoice && !openitgSongChoice.transitioning &&
                        !openitgSongChoice.chosen && window.openitgWheelSelection""",timeout=60000)
                    for _ in range(256):
                        wheel=page.evaluate("() => openitgWheelSelection")
                        if wheel.get("course","").lower().endswith("/clock pair.crs"):break
                        page.keyboard.press("Enter" if wheel["section"].casefold()=="browser verification" else "ArrowRight",delay=80)
                        page.wait_for_timeout(350)
                    else:raise RuntimeError("Fixed course not reachable for cancellation")
                    page.keyboard.press("Enter",delay=80)
                    page.wait_for_function("() => Module.gameScreen==='ScreenGameplay' && openitgDiagnostics.beat>0",timeout=180000)
                    page.wait_for_function("""beat=>{
                        if(openitgDiagnostics.beat<beat-0.04)return false;
                        const code=["ArrowLeft","ArrowDown","ArrowUp","ArrowRight"][beat%4];
                        document.dispatchEvent(new KeyboardEvent("keydown",{code,bubbles:true,cancelable:true}));
                        document.dispatchEvent(new KeyboardEvent("keyup",{code,bubbles:true,cancelable:true}));
                        return true;
                    }""",arg=FIRST_BEAT,timeout=20000)
                    page.wait_for_function("() => openitgDiagnostics.hits[0]>0",timeout=5000)
                    page.keyboard.press("Escape",delay=2000)
                    page.wait_for_function("() => Module.gameScreen==='ScreenSelectMusicCourse'",timeout=60000)
                    assert page.evaluate("() => openitgDiagnostics.profileCourseRecent")==6
                    assert persisted_course_scores()==saved
                    assert page.evaluate("() => openitgPages.reservationSnapshot()")=={"active":False,"dir":None,"fixedSlots":0,"warmup":False}
                    result["cancelled_course"]={"native_recent":6,"persisted":saved,
                        "heap":page.evaluate("() => Module.HEAPU8.buffer.byteLength")}
                    result["cancelled_course"]["decoder_release"]=check_movie_release(page)
                    assert result["cancelled_course"]["heap"]<=256*1024*1024
                    page.locator("#canvas").screenshot(path=str(output/"native-course-cancelled.png"))
                    # Read the saved course records through native profile
                    # loading in a new engine instance, not only IndexedDB.
                    page.reload(wait_until="commit")
                    page.wait_for_function("() => Module.gameScreen==='ScreenTitleMenu' && Module.libraryReady===true",timeout=180000)
                    native=page.evaluate("() => ({count:openitgDiagnostics.profileCourseRecent,scores:[openitgDiagnostics.profileCoursePrevious,openitgDiagnostics.profileCourseLast]})")
                    assert native==completed[-1]["native_profile"],(native,completed[-1]["native_profile"])
                    assert persisted_course_scores()==saved
                    result["reloaded_course_profile"]=native
                    result["passed"]=True
                    print("Native course acceptance:",json.dumps(result),flush=True)
                finally:
                    if not result.get("passed"):
                        try:page.screenshot(path=str(output/"failure.png"))
                        except Exception:pass
                    browser.close()
        finally:
            server.shutdown()
            thread.join(timeout=5)
            (output/"result.json").write_text(json.dumps({**result,"errors":errors},indent=2))
            (output/"console.json").write_text(json.dumps(records,indent=2))


def run_large_library(site, output, skip_frame_pacing_gates=False):
    # Same native static release format, no range API or injected isolation.
    # The stress library is separate from the published user library.
    with ThreadingHTTPServer(("127.0.0.1",0),
                             partial(SimpleHTTPRequestHandler,directory=site.resolve().parent)) as server:
        thread=threading.Thread(target=server.serve_forever,daemon=True)
        thread.start()
        try:
            run_deployed(site,output,
                         f"http://127.0.0.1:{server.server_port}/{site.name}/",
                         expected_songs=1000,
                         skip_frame_pacing_gates=skip_frame_pacing_gates)
        finally:
            server.shutdown()
            thread.join(timeout=5)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--site", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--deployed-url",help="Verify the exact deployed HTTPS release instead of a static test host")
    parser.add_argument("--large-library",action="store_true",help="Exercise the separate 1,000-song native stress pack")
    parser.add_argument("--oversized",action="store_true",help="Verify oversized native PCM playback through real outage")
    parser.add_argument("--course",action="store_true",help="Verify actual two-song native course and delivery retry")
    parser.add_argument("--multi-media",action="store_true",help="Verify concurrent native PCM and looping external movie")
    parser.add_argument("--skip-frame-pacing-gates",action="store_true",
                        help="Record frame-pacing metrics without enforcing performance thresholds")
    parser.add_argument("--skip-warm-gameplay",action="store_true",
                        help="After a complete deployed cold route, check warm native startup, input and library readiness")
    args = parser.parse_args()
    if args.skip_warm_gameplay and (not args.deployed_url or args.large_library or args.course or args.oversized or args.multi_media):
        parser.error("--skip-warm-gameplay requires the normal deployed release verification")
    if args.course:
        run_course(args.site,args.output,args.skip_frame_pacing_gates)
    elif args.large_library:
        run_large_library(args.site,args.output,args.skip_frame_pacing_gates)
    elif args.deployed_url:
        run_deployed(args.site,args.output,args.deployed_url,
                     skip_frame_pacing_gates=args.skip_frame_pacing_gates,
                     skip_warm_gameplay=args.skip_warm_gameplay)
    else:
        run(args.site, args.output, oversized=args.oversized or args.multi_media,
            multi_media=args.multi_media,skip_frame_pacing_gates=args.skip_frame_pacing_gates)
        if args.oversized and not args.multi_media:
            run_oversized_exhaustion(args.site,args.output/"exhaustion")
