"""Exercise the actual WASM engine using a generated song, never user content."""
import argparse
import array
import json
import math
import os
from contextlib import contextmanager
from pathlib import Path
import socket
from urllib.request import urlopen
import shutil
import subprocess
import tempfile
import threading
import time
import wave
from playwright.sync_api import sync_playwright
from serve import Server

# Allow menu-transition, audio and input diagnostics before the first note.
# The chart itself has 48 taps and must be completed from start to finish.
FIRST_BEAT = 24
TAP_COUNT = 48
SONG_SECONDS = (FIRST_BEAT + TAP_COUNT) // 2 + 3

def fixture(source, target, audio_format):
    shutil.copytree(source, target)
    for name in ("Songs", "Cache"):
        shutil.rmtree(target / name, ignore_errors=True)
    song = target / "Songs" / "Browser Verification" / "Clock Test"
    song.mkdir(parents=True)
    # A real, non-power-of-two RGB banner exercises native cached-banner
    # conversion. Generate it without Pillow (also used in the Pages job).
    import struct
    import zlib
    def png_chunk(kind, data):
        return (struct.pack(">I", len(data)) + kind + data +
                struct.pack(">I", zlib.crc32(kind + data) & 0xffffffff))
    width, height = 418, 164
    rows = b"".join(b"\0" + bytes((30, 180, 230)) * (width // 2) +
                    bytes((230, 150, 30)) * (width - width // 2)
                    for _ in range(height))
    (song / "clock-banner.png").write_bytes(
        b"\x89PNG\r\n\x1a\n" +
        png_chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) +
        png_chunk(b"IDAT", zlib.compress(rows)) + png_chunk(b"IEND", b""))
    # A separate CD title lets the browser test hold it while the banner loads.
    cd_rows = (b"\0" + bytes((90, 160, 210)) * 80) * 32
    (song / "clock-cdtitle.png").write_bytes(
        b"\x89PNG\r\n\x1a\n" +
        png_chunk(b"IHDR", struct.pack(">IIBBBBB", 80, 32, 8, 2, 0, 0, 0)) +
        png_chunk(b"IDAT", zlib.compress(cd_rows)) + png_chunk(b"IEND", b""))
    # Decoder regression fixtures: hand-built byte-exact PNG, BMP and GIF
    # images independent of native decoding and installed Python libraries.
    render = target / "Data" / "BrowserRenderFixtures"
    render.mkdir(parents=True, exist_ok=True)
    def tiny_png(name, bits, color_type, scan, extra):
        (render / name).write_bytes(
            b"\x89PNG\r\n\x1a\n" +
            png_chunk(b"IHDR", struct.pack(">IIBBBBB", 2, 1, bits, color_type, 0, 0, 0)) +
            b"".join(png_chunk(kind,data) for kind,data in extra) +
            png_chunk(b"IDAT", zlib.compress(b"\0" + scan)) + png_chunk(b"IEND", b""))
    tiny_png("gray1.png", 1, 0, b"\x40", [(b"tRNS",b"\0\1")])
    tiny_png("gray16.png", 16, 0, b"\x12\x34\x12\xff", [(b"tRNS",b"\x12\x34")])
    tiny_png("indexed.png", 2, 3, b"\x10",
             [(b"PLTE",b"\xff\0\0\0\xff\0"),(b"tRNS",b"\x80\0")])
    def tiny_bmp(name, height, bits, pixels, palette=b""):
        offset = 14 + 40 + len(palette)
        (render / name).write_bytes(
            b"BM" + struct.pack("<IHHI",offset+len(pixels),0,0,offset) +
            struct.pack("<IiiHHIIiiII",40,2,height,1,bits,0,len(pixels),0,0,len(palette)//4,0) +
            palette + pixels)
    tiny_bmp("indexed4.bmp",1,4,b"\x12\0\0\0",
             b"\0\0\0\0\0\0\xff\0\0\xff\0\0")
    tiny_bmp("topdown.bmp",-2,24,
             b"\0\0\xff\0\0\xff\0\0" + b"\xff\0\0\xff\0\0\0\0")
    # Three rows in GIF interlace order 0,2,1. A clear code before every
    # literal keeps LZW codes exactly three bits long.
    codes = [v for pixel in (0,0,2,3,1,1) for v in (4,pixel)] + [5]
    packed = sum(code << (3*i) for i,code in enumerate(codes)).to_bytes((len(codes)*3+7)//8,"little")
    gif_prefix = (b"GIF89a" + struct.pack("<HHBBB",2,3,0x81,0,0) +
                  b"\xff\0\0\0\xff\0\0\0\xff\xff\xff\xff")
    (render/"short-interlace.gif").write_bytes(
        gif_prefix + b"\x21\xf9\x04\x01\0\0\x03\0" +
        b"," + struct.pack("<HHHHB",0,0,2,3,0x40) +
        b"\x02" + bytes([len(packed)]) + packed + b"\0;")
    (render/"truncated.gif").write_bytes(gif_prefix + b"\x21\xfe\x05ab")
    # Independent reference JPEG encodings (solid RGB and grayscale).
    import base64
    (render/"rgb.jpg").write_bytes(base64.b64decode(
        "/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAIBAQEBAQIBAQECAgICAgQDAgICAgUEBAMEBgUGBgYFBgYGBwkIBgcJBwYGCAsICQoKCgoKBggLDAsKDAkKCgr/2wBDAQICAgICAgUDAwUKBwYHCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgr/wAARCAAIAAgDAREAAhEBAxEB/8QAFAABAAAAAAAAAAAAAAAAAAAAB//EABQQAQAAAAAAAAAAAAAAAAAAAAD/xAAUAQEAAAAAAAAAAAAAAAAAAAAI/8QAFBEBAAAAAAAAAAAAAAAAAAAAAP/aAAwDAQACEQMRAD8AIzUEN//Z"))
    (render/"gray.jpg").write_bytes(base64.b64decode(
        "/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAIBAQEBAQIBAQECAgICAgQDAgICAgUEBAMEBgUGBgYFBgYGBwkIBgcJBwYGCAsICQoKCgoKBggLDAsKDAkKCgr/wAALCAAIAAgBAREA/8QAFAABAAAAAAAAAAAAAAAAAAAACP/EABQQAQAAAAAAAAAAAAAAAAAAAAD/2gAIAQEAAD8ANb//2Q=="))
    # Invalid persisted banner cache: negative palette count must be a
    # cache miss (regenerate), never a huge read or abort.
    (render/"bad-cache.bin").write_bytes(struct.pack("<9i",2,1,2,0,0,0,0,8,-1))
    # Solid quadrant colors make rotation/crop observable in actual actor pixels.
    grid_rows=b"".join(b"\0"+(bytes((255,0,0))*4+bytes((0,255,0))*4 if y<4 else
                                   bytes((0,0,255))*4+bytes((255,255,0))*4) for y in range(8))
    (render/"sprite-grid.png").write_bytes(
        b"\x89PNG\r\n\x1a\n"+
        png_chunk(b"IHDR",struct.pack(">IIBBBBB",8,8,8,2,0,0,0))+
        png_chunk(b"IDAT",zlib.compress(grid_rows))+png_chunk(b"IEND",b""))
    # Solid glyph cells distinguish atlas mappings from fallback glyphs.
    glyph_rows=(b"\0"+bytes((255,255,255))*8+bytes((0,255,0))*8)*8
    (render/"font-probe 2x1.png").write_bytes(
        b"\x89PNG\r\n\x1a\n"+
        png_chunk(b"IHDR",struct.pack(">IIBBBBB",16,8,8,2,0,0,0))+
        png_chunk(b"IDAT",zlib.compress(glyph_rows))+png_chunk(b"IEND",b""))
    (render/"font-probe.ini").write_text(
        "[main]\nTop=0\nBaseline=8\nLineSpacing=4\nAdvanceExtraPixels=0\n"
        "range NUMBERS #1-2=0\n", encoding="utf-8")
    # Two meshes: mixed per-vertex bones and an optimized rigid bone.
    # Root has translation-only keys; child has a rotated bind pose and
    # no keys. The alternate animation reverses file bone order.
    mesh_data = (
        'Meshes: 2\n"mixed" 0 -1\n3\n'
        '0 10 0 0 0 0 0\n0 20 0 0 1 0 1\n0 10 10 0 0 1 0\n'
        '1\n0 1 0\n1\n0 0 1 2 0 0 0 1\n'
        '"rigid" 0 -1\n3\n'
        '0 30 0 0 0 0 1\n0 40 0 0 1 0 1\n0 30 10 0 0 1 1\n'
        '1\n0 1 0\n1\n0 0 1 2 0 0 0 1\n'
        'Materials: 0\n')
    root = '"root"\n""\n0 10 0 0 0 0 0\n2\n0 0 0 0\n60 {distance} 0 0\n0\n'
    child = '"child"\n"root"\n0 20 0 0 0 0 1.570796327\n0\n0\n'
    (render/"skin.txt").write_text(mesh_data+'Bones: 2\n'+root.format(distance=120)+child,
                                  encoding="utf-8")
    (render/"skin-reordered.txt").write_text('Bones: 2\n'+child+root.format(distance=200),
                                            encoding="utf-8")
    (render/"animation.ini").write_text(
        "[AnimatedTexture]\nTexVelocityX=1\n" +
        "".join(f"Frame{i:04d}=gray1.png\nDelay{i:04d}={delay}\nTranslateX{i:04d}={i}\n"
                for i,delay in enumerate((0.25,0.25,0.5))), encoding="utf-8")
    (render/"normals.txt").write_text(
        'Meshes: 1\n"hard-edge" 0 -1\n4\n'
        '1 0 0 0 0 0 -1\n0 1 0 0 1 0 -1\n0 0 1 0 0 1 -1\n0 0 0 1 1 1 -1\n'
        '2\n0 0 1\n1 0 0\n2\n0 0 1 2 0 0 0 1\n0 0 2 3 1 1 1 1\n',
        encoding="utf-8")
    with wave.open(str(song / "clock.wav"), "wb") as w:
        w.setparams((1, 2, 44100, 0, "NONE", "not compressed"))
        w.writeframes(array.array("h", (int(7000 * math.sin(2 * math.pi * 440 * i / 44100))
                                      for i in range(44100 * SONG_SECONDS))).tobytes())
    if audio_format != "wav":
        encoder = {"mp3": "libmp3lame", "ogg": "libvorbis"}[audio_format]
        subprocess.run(["ffmpeg", "-hide_banner", "-loglevel", "error", "-i", str(song / "clock.wav"),
                        "-c:a", encoder, str(song / ("clock." + audio_format))], check=True)
        (song / "clock.wav").unlink()
    subprocess.run(["ffmpeg", "-hide_banner", "-loglevel", "error", "-f", "lavfi", "-i",
                    "testsrc=size=320x240:rate=15", "-t", str(SONG_SECONDS), "-c:v", "mpeg4",
                    "-pix_fmt", "yuv420p", "-an", str(song / "clock.avi")], check=True)
    notes = ",\n".join(["0000\n0000\n0000\n0000"] * (FIRST_BEAT // 4) +
                       ["1000\n0100\n0010\n0001"] * (TAP_COUNT // 4))
    header = "#TITLE:Browser Clock Test;\n#ARTIST:Generated fixture;\n#BANNER:clock-banner.png;\n#MUSIC:clock.wav;\n#OFFSET:0;\n#BPMS:0=120;\n#SAMPLESTART:0;\n#SAMPLELENGTH:10;\n#BGCHANGES:0.000=clock.avi=1.000=0=0=1;\n"
    header = header.replace("clock.wav", "clock." + audio_format)
    chart = "".join(f"#NOTES:dance-single::{difficulty}:3:0,0,0,0,0:\n{notes}\n;\n"
                    for difficulty in ("Beginner", "Easy", "Medium", "Hard"))
    (song / "clock.sm").write_text(header + chart)
    (target / "Data" / "Static.ini").write_text(
        "[Options]\nShowLogOutput=1\nWindowed=1\nCoinMode=0\nSignProfileData=0\n"
        "FastLoad=0\nShowCaution=0\nShowInstructions=0\nMenuTimer=0\nEventMode=1\n"
        "VideoRenderers=opengl\nMovieDrivers=FFMpeg\n")
    (target / "Data" / "GamePrefs.ini").write_text("[Options]\nGame=dance\n\n[dance]\nTheme=home\nDefaultModifiers=1.5x, metal\n")
    metrics = target / "Themes" / "home" / "metrics.ini"
    with metrics.open("a") as out:
        out.write("\n[Common]\nInitialScreen=ScreenTitleMenu\n\n[ScreenGameplay]\nFailAfter30Misses=0\n")

def require_native_banner(page, records, asset_path, timeout=10000):
    """Prove the selected asset actually became a native texture and sprite.

    A compact-index release fetches the selected full-resolution artwork
    asynchronously instead of preloading the low-resolution banner cache.
    Retain the old native cached-texture proof for non-index builds.
    """
    path = "/" + asset_path.strip("/")
    indexed = page.evaluate("() => !!window.openitgPerformance?.catalogIndex?.used")
    def uploaded():
        texts = [m["text"] for m in records]
        if indexed:
            return (any("RageBitmapTexture: Loaded '" + path + "'" in t for t in texts) and
                    any("Sprite::LoadFromTexture( " + path + " )" in t for t in texts))
        return any("Browser cached banner ready:" in t and path in t for t in texts)
    deadline=time.monotonic()+timeout/1000
    while not uploaded() and time.monotonic()<deadline:
        page.wait_for_timeout(100)
    assert uploaded(), "Selected native banner texture was not uploaded: " + asset_path
    return "on-demand full resolution" if indexed else "native cached banner"


def audio_stall_probe(page):
    """Prove rendered, nonzero PCM advances while the game thread is blocked.
    Run during the generated sine song, before the first scored note.
    """
    page.wait_for_function("""() => openitgAudio?.backend === 'worklet' &&
        openitgAudio.context.state === 'running' && openitgAudio.nonzeroFrames > 22050""",
        timeout=15000)
    result = page.evaluate("""() => {
        const a=openitgAudio, before=a.snapshot(), start=performance.now();
        while(performance.now()-start<350) {}
        return {before,after:a.snapshot(),stallMs:performance.now()-start};
    }""")
    before, after = result["before"], result["after"]
    assert after["frames"] - before["frames"] > before["rate"] * 0.20, result
    assert after["nonzero"] - before["nonzero"] > before["rate"] * 0.20, result
    assert after["missing"] == before["missing"], result
    assert after["sourceUnderruns"] == before["sourceUnderruns"], result
    return result


@contextmanager
def game_service(build, content, state, output, launcher=None):
    if launcher is None:
        with Server(build, content, state, port=0) as server:
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                yield server.server_port
            finally:
                server.shutdown()
                thread.join(timeout=5)
        return
    # Exercise the exact launcher shipped in the downloaded artifact.
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    command = ["powershell.exe", "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass",
               "-File", str(launcher.resolve()), "-Build", str(build.resolve()),
               "-Content", str(content.resolve()), "-State", str(state.resolve()), "-Port", str(port)]
    with (output / "launcher.log").open("wb") as log:
        proc = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT)
        try:
            deadline = time.monotonic() + 30
            while time.monotonic() < deadline:
                if proc.poll() is not None:
                    raise RuntimeError("Packaged launcher exited: " + str(proc.returncode))
                try:
                    with urlopen(f"http://127.0.0.1:{port}/", timeout=1) as response:
                        assert response.headers["Cross-Origin-Opener-Policy"] == "same-origin"
                        assert response.headers["Cross-Origin-Embedder-Policy"] == "require-corp"
                        assert response.status == 200
                    break
                except OSError:
                    time.sleep(0.25)
            else:
                raise RuntimeError("Packaged launcher did not start")
            yield port
        finally:
            # Stop the launcher and its Python child; keep the run self-contained.
            subprocess.run(["taskkill", "/PID", str(proc.pid), "/T", "/F"],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
            proc.wait(timeout=15)


def run(build, content, output, audio_format, restart, launcher=None):
    output.mkdir(parents=True, exist_ok=True)
    result, records, ranges, errors = {}, [], [], []
    with tempfile.TemporaryDirectory(prefix="openitg play ") as tmp:
        tmp = Path(tmp)
        fixture(content, tmp / "content", audio_format)
        # Test-only PCM click. Never replace the public game's theme assets.
        sounds = tmp / "content" / "Themes" / "default" / "Sounds"
        for original in sounds.glob("ScreenTitleMenu change.*"):
            original.unlink()
        with wave.open(str(sounds / "ScreenTitleMenu change.wav"), "wb") as w:
            w.setparams((1, 2, 44100, 0, "NONE", "not compressed"))
            w.writeframes(array.array("h", (int(9000 * math.sin(2 * math.pi * 880 * i / 44100)
                * (1-i/2205)) for i in range(2205))).tobytes())
        result["audio_format"] = audio_format
        state = tmp / "state"
        result["platform"] = os.name
        result["packaged_launcher"] = launcher is not None
        with game_service(build, tmp / "content", state, output, launcher) as port:
            try:
                with sync_playwright() as pw:
                    # Linux captures visual evidence under Xvfb. Windows
                    # validates the real engine via telemetry in headless Chrome.
                    browser = pw.chromium.launch(headless=os.name == "nt",
                                                 channel="chrome" if os.name == "nt" else None, args=[
                        "--no-sandbox", "--disable-dev-shm-usage", "--use-gl=angle",
                        "--use-angle=swiftshader", "--enable-unsafe-swiftshader"])
                    page = browser.new_page(viewport={"width": 1280, "height": 960})
                    page.add_init_script("""(() => {
                        window.testPads = [];
                        window.addEventListener("error", e => {
                            window.openitgFatal = e.message;
                            console.error("Runtime exception:", e.message, e.filename, e.lineno, e.colno, e.error?.stack || "");
                        });
                        Object.defineProperty(navigator, 'getGamepads', {
                            value: () => window.testPads
                        });
                    })()""")
                    page.on("console", lambda m: records.append({"type": m.type, "text": m.text}))
                    page.on("pageerror", lambda e: errors.append(e.stack or str(e)))
                    page.on("response", lambda r: ranges.append({"url": r.url, "range": r.headers.get("content-range")})
                            if r.status == 206 else None)
                    def diagnostic():
                        return page.evaluate("() => window.openitgDiagnostics || {}")
                    def wait_screen(name, timeout=60000):
                        page.wait_for_function("(name) => window.openitgFatal || window.openitgDiagnostics?.screen === name",
                                               arg=name, timeout=timeout)
                        page.wait_for_timeout(1200)
                        assert not errors, errors
                    def key(name):
                        page.keyboard.press(name, delay=80)
                        page.wait_for_timeout(500)
                    def picture(name):
                        if os.name != "nt":
                            page.locator("canvas#canvas").screenshot(path=str(output / (name + ".png")), timeout=15000)
                    try:
                        page.goto(f"http://127.0.0.1:{port}/?diagnostics=1", timeout=60000)
                        wait_screen("ScreenTitleMenu", 180000)
                        assert page.evaluate("() => crossOriginIsolated"), "SharedArrayBuffer isolation missing"
                        result["browser"] = browser.version
                        assert any("Browser UV transform self-test passed" in m["text"] for m in records), "UV transform regression test missing"
                        render_check = "Browser render pixels: strip=1 normal=1 additive=1 no-color=1 mask=1 light=1 GL=1"
                        assert any(render_check in m["text"] for m in records), "Native framebuffer regression: " + str([m for m in records if "Browser render pixels:" in m["text"]])
                        assert not any("GL emulation unsafe opts" in m["text"] for m in records), "Unsafe GL state reuse remains enabled"
                        result["render_pixel_checks"] = True
                        extended_check = "Browser render extended: emission=1 reset=1 texture=1 glow=1 alpha-mask=1 update=1 line=1"
                        assert any(extended_check in m["text"] for m in records), "Extended framebuffer regression: " + str([m for m in records if "Browser render extended:" in m["text"]])
                        result["render_extended_checks"] = True
                        surface_check = "Browser surface fixtures: gray1=1 gray16=1 palette=1 copy=1 bmp4=1 bmp-rows=1 gif=1 truncated=1 padding=1 edge=1"
                        assert any(surface_check in m["text"] for m in records), "Native image fixture regression: " + str([m for m in records if "Browser surface fixtures:" in m["text"]])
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
                        picture("title")
                        # Native accepted menu movement must schedule the
                        # predecoded one-shot separately from the music ring.
                        page.locator("canvas#canvas").click(position={"x":100,"y":100})
                        page.wait_for_function("() => openitgAudio?.context.state==='running'")
                        page.wait_for_function("() => openitgMenuState?.ready")
                        before = page.evaluate("() => openitgAudio.feedback?.played || 0")
                        choice = page.evaluate("() => openitgMenuState.choice")
                        page.keyboard.press("ArrowDown", delay=80)
                        page.wait_for_function("choice => openitgMenuState.choice!==choice", arg=choice)
                        page.wait_for_function("n => openitgAudio.feedback?.played===n+1", arg=before)
                        result["immediate_menu_feedback"] = page.evaluate("() => openitgAudio.feedback.last")
                        assert result["immediate_menu_feedback"]["nonzero"] > 0, result
                        assert result["immediate_menu_feedback"]["frames"] > 0, result
                        page.keyboard.press("ArrowUp", delay=80)
                        page.wait_for_function("choice => openitgMenuState.choice===choice", arg=choice)
                        page.wait_for_function("n => openitgAudio.feedback?.played===n+2", arg=before)
                        key("Enter")
                        wait_screen("ScreenSelectStyle2")
                        key("ArrowRight")
                        key("Enter")
                        wait_screen("ScreenSelectMusic")
                        result["players"] = diagnostic().get("players")
                        assert result["players"] == [True, True], "Versus style did not join both players"
                        picture("song-select")
                        assert any("Browser cached banner ready:" in m["text"] and "clock-banner.png" in m["text"]
                                   for m in records), "Native banner texture was not uploaded"
                        for _ in range(4):
                            if diagnostic().get("screen") != "ScreenSelectMusic":
                                break
                            key("Enter")
                            page.wait_for_timeout(2200)
                        wait_screen("ScreenGameplay", 90000)
                        picture("gameplay")
                        page.wait_for_function("() => window.openitgDiagnostics?.music > 0.3", timeout=30000)
                        start = diagnostic()["music"]
                        pcm_before = page.evaluate("() => window.openitgAudio?.nonzeroFrames || 0")
                        result["audio_main_thread_stall"] = audio_stall_probe(page)
                        key("ArrowLeft")
                        key("Numpad4")
                        page.evaluate("""() => {
                            window.testPads = [0,1].map(index => ({
                                index, id:'Verification pad '+index, connected:true, mapping:'standard',
                                timestamp:performance.now(), axes:[0,0,0,0],
                                buttons:Array.from({length:17}, (_, i) => ({
                                    pressed:i===14,value:i===14?1:0,touched:i===14
                                }))
                            }));
                        }""")
                        page.wait_for_timeout(500)
                        page.evaluate("""() => window.testPads.forEach(p => {
                            p.timestamp=performance.now();
                            p.buttons[14]={pressed:false,value:0,touched:false};
                        })""")
                        page.wait_for_timeout(1000)
                        d = diagnostic()
                        result["music_advance"] = d["music"] - start
                        result["audio"] = page.evaluate("""() => {
                            const a = window.openitgAudio;
                            return a && {state:a.context.state, output:a.lastOutput,
                                queued:a.queuedFrames, nonzero:a.nonzeroFrames, backend:a.backend,
                                baseLatency:a.context.baseLatency, outputLatency:a.context.outputLatency};
                        }""")
                        result["input_events"] = d["inputs"]
                        presses = [e for e in d["inputs"] if e["pressed"] and e["screen"] == "ScreenGameplay"]
                        assert all(-1 <= e["age"] < 1000 for e in presses), "Input timestamps use a different clock origin"
                        result["input_ages_ms"] = [e["age"] for e in presses]
                        assert {0,1}.issubset({e["controller"] for e in presses if e["device"] == 0}), "Missing independent player keyboard inputs"
                        assert {(1,0),(2,1)}.issubset({(e["device"],e["controller"]) for e in presses}), "Missing independent mapped gamepad inputs"
                        keymaps = state / "Data" / "Keymaps.ini"
                        saved_keymaps = keymaps.read_bytes()
                        assert b"Joy1" in saved_keymaps and b"Joy2" in saved_keymaps, "Hot-plug mappings were not persisted while the page was active"
                        result["pad_mappings_persisted"] = True
                        assert result["music_advance"] > 1, "Game music clock did not advance"
                        result["audio"]["gameplay_nonzero_frames"] = result["audio"]["nonzero"] - pcm_before
                        assert result["audio"]["state"] == "running" and result["audio"]["gameplay_nonzero_frames"] > 22050, "No sustained mixed PCM during song playback"
                        assert any(("clock." + audio_format) in r["url"] for r in ranges), "Missing streamed music"
                        assert any("clock.avi" in r["url"] for r in ranges), "Missing streamed AVI"
                        assert any("Browser video decoder: mpeg4" in m["text"] for m in records), "AVI decoder was not selected"
                        picture("active-gameplay")
                        # Play identical charts with synchronized input pairs:
                        # first half via the real DOM keyboard handler, second
                        # half via independently mapped Gamepad API devices.
                        # Neither path alters timing data, judgments or scores.
                        import xml.etree.ElementTree as ET
                        assert diagnostic()["beat"] < FIRST_BEAT - 0.1, "Diagnostics overran the chart lead-in"
                        page.evaluate("() => { window.fixturePresses = []; window.fixtureKeys = []; }")
                        for beat in range(FIRST_BEAT, FIRST_BEAT + TAP_COUNT):
                            page.wait_for_function(
                                """args => {
                                    const [beat, first, count] = args;
                                    const d = window.openitgDiagnostics;
                                    if (d.screen !== 'ScreenGameplay') return true;
                                    if (d.beat < beat - 0.04) return false;
                                    const stamp = performance.now();
                                    const direction = beat % 4;
                                    const keyboard = beat < first + count / 2;
                                    const emit = (type, code) => document.dispatchEvent(
                                        new KeyboardEvent(type, {code, bubbles:true, cancelable:true}));
                                    for (const code of window.fixtureKeys) emit("keyup", code);
                                    window.fixtureKeys = keyboard ? [
                                        ["ArrowLeft","ArrowDown","ArrowUp","ArrowRight"][direction],
                                        ["Numpad4","Numpad2","Numpad8","Numpad6"][direction]
                                    ] : [];
                                    for (const code of window.fixtureKeys) emit("keydown", code);
                                    for (const pad of window.testPads) {
                                        pad.timestamp = stamp;
                                        for (let i = 0; i < pad.buttons.length; i++) {
                                            const down = !keyboard && i === [14, 13, 12, 15][direction];
                                            pad.buttons[i] = {pressed:down, value:down?1:0, touched:down};
                                        }
                                    }
                                    window.fixturePresses.push({beat, stamp, observedBeat:d.beat, device:keyboard?"keyboard":"gamepad"});
                                    return true;
                                }""", arg=[beat, FIRST_BEAT, TAP_COUNT], timeout=20000)
                            if diagnostic()["screen"] != "ScreenGameplay":
                                break
                        result["chart_presses"] = page.evaluate("() => window.fixturePresses")
                        # Allow the native input loop to consume the final note
                        # before releasing it (the next beat is an empty tail).
                        page.wait_for_timeout(150)
                        page.evaluate("""() => {
                            const stamp = performance.now();
                            for (const code of window.fixtureKeys)
                                document.dispatchEvent(new KeyboardEvent("keyup", {code, bubbles:true}));
                            for (const pad of window.testPads) {
                                pad.timestamp = stamp;
                                pad.buttons = pad.buttons.map(() => ({pressed:false,value:0,touched:false}));
                            }
                        }""")
                        # Canvas screenshots can stall Playwright dispatch for
                        # nearly a second under SwiftShader. Capture the score
                        # only after the final note, never during the tap loop.
                        picture("scoring-gameplay")
                        result["protected_model_uv"] = any("Browser fixed UV regression:" in m["text"] for m in records)
                        page.wait_for_function(
                            "() => window.openitgDiagnostics?.screen.startsWith('ScreenEvaluation')", timeout=45000)
                        page.wait_for_timeout(3500)
                        picture("evaluation")
                        result["judged_hits"] = diagnostic()["hits"]
                        result["scores"] = diagnostic()["scores"]
                        attempts = result["chart_presses"]
                        assert len(attempts) == TAP_COUNT, "Chart ended before all taps were attempted"
                        assert sum(a["device"] == "keyboard" for a in attempts) == TAP_COUNT // 2
                        result["dispatch_offsets_ms"] = [(a["observedBeat"] - a["beat"]) * 500 for a in attempts]
                        chart_inputs = [e for e in diagnostic()["inputs"]
                                        if e["pressed"] and e["screen"] == "ScreenGameplay"
                                        and e["stamp"] >= attempts[0]["stamp"] - 1]
                        result["chart_input_ages_ms"] = [e["age"] for e in chart_inputs]
                        assert len(chart_inputs) == TAP_COUNT * 2, "Native input handler did not deliver every chart tap to both players"
                        assert all(-1 <= e["age"] < 1000 for e in chart_inputs), "Chart input clock origin mismatch"
                        assert result["judged_hits"] == [TAP_COUNT, TAP_COUNT], "Both players must judge every chart tap"
                        assert min(result["scores"]) > 0, "No actual score"
                        stats = state / "Data" / "MachineProfile" / "Stats.xml"
                        assert stats.is_file(), "No persisted machine profile"
                        root = ET.parse(stats).getroot()
                        assert any(node.tag == "HighScore" for node in root.iter()), "No saved high score"
                        result["grades"] = [node.text for node in root.findall("RecentSongScores/HighScoreForASongAndSteps/HighScore/Grade")]
                        assert len(result["grades"]) >= 2 and all(grade.startswith("Tier") for grade in result["grades"]), "Both players must pass the complete chart"
                        result["machine_profile_bytes"] = stats.stat().st_size
                        # The original XSL files include UTF-8 BOMs. Verify the
                        # engine copied their exact bytes through the HTTP VFS.
                        for name in ("Common", "Catalog"):
                            source = tmp / "content" / "Themes" / "default" / "Other" / ("Profile " + name + ".xsl")
                            saved = state / "Data" / "MachineProfile" / (name + ".xsl")
                            assert saved.read_bytes() == source.read_bytes(), "Corrupted profile stylesheet: " + name
                        assert not any("HTTP range read failed or file changed" in m["text"] for m in records), "Engine reported a failed range read"
                        result["profile_stylesheets_exact"] = True
                        result["state_files"] = [str(p.relative_to(state)) for p in state.rglob("*") if p.is_file()]
                        assert any(p.lower().endswith(".ini") for p in result["state_files"]), "No persistent settings written"
                        assert not errors, errors
                        # Save evidence before restarting; diagnostics are from
                        # the real Profile object, not the HTTP file itself.
                        result["gameplay_diagnostics"] = diagnostic()
                        result["performance"] = page.evaluate("() => openitgPerformance")
                        assert result["performance"]["gameplay"]["frames"] > 0, "Missing frame pacing telemetry"
                        ages = sorted(result["chart_input_ages_ms"])
                        result["input_age_p95_ms"] = ages[(95*len(ages)+99)//100-1]
                        saved_profile = {
                            "profileSongs": int(root.findtext("GeneralData/NumTotalSongsPlayed", "0")),
                            "profileRecent": len(root.findall("RecentSongScores/HighScoreForASongAndSteps")),
                        }
                        assert min(saved_profile.values()) > 0, "Played song was not recorded in the machine profile"
                        result["saved_profile"] = saved_profile
                        assert all(diagnostic().get(k) == v for k, v in saved_profile.items()), "Disk and engine profile differ before restart"
                        if restart:
                            # Close the first page and its storage context. A fresh
                            # runtime must read the persisted server-side data.
                            page.context.close()
                            assert keymaps.read_bytes() == saved_keymaps, "Page dismissal changed committed keymaps"
                            assert not any("Synchronous XHR in page dismissal" in m["text"] for m in records), "Native engine attempted synchronous I/O during browser dismissal"
                            page = browser.new_page(viewport={"width": 1280, "height": 960})
                            page.on("console", lambda m: records.append({"type": m.type, "text": m.text}))
                            page.on("pageerror", lambda e: errors.append(e.stack or str(e)))
                            restarted_ranges = []
                            page.on("response", lambda r: restarted_ranges.append(r.url) if r.status == 206 else None)
                            page.goto(f"http://127.0.0.1:{port}/?diagnostics=1", timeout=60000)
                            wait_screen("ScreenTitleMenu", 180000)
                            result["restored_profile"] = {k: diagnostic().get(k) for k in saved_profile}
                            assert result["restored_profile"] == saved_profile, "Native profile state was not restored"
                            assert any("/state/Data/MachineProfile/Stats.xml" in url for url in restarted_ranges), "Restart did not read persisted profile"
                            assert any("/state/Data/Keymaps.ini" in url for url in restarted_ranges), "Restart did not read persisted input mappings"
                            assert keymaps.read_bytes() == saved_keymaps, "Restart did not preserve saved mappings"
                            result["dismissal_io_errors"] = 0
                            assert not errors, errors
                            picture("restarted-title")
                            result["profile_restored"] = True
                        result["passed"] = True
                    finally:
                        try:
                            result["last_diagnostics"] = diagnostic()
                            picture("last-frame")
                        except Exception:
                            pass
                        browser.close()
            finally:
                for name, value in (("result", {**result, "errors": errors}), ("console", records), ("ranges", ranges)):
                    (output / (name + ".json")).write_text(json.dumps(value, indent=2))

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("build", "content", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--audio-format", choices=("wav", "mp3", "ogg"), default="wav")
    parser.add_argument("--skip-restart", action="store_true", help="Only run gameplay, not the additional cold-start persistence test")
    parser.add_argument("--launcher", type=Path, help="Test the packaged Windows PowerShell launcher")
    args = parser.parse_args()
    if args.launcher and os.name != "nt":
        parser.error("--launcher requires Windows")
    run(args.build, args.content, args.output, args.audio_format, not args.skip_restart, args.launcher)
