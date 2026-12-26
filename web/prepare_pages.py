"""Build the static Pages library from bundled assets, optional visuals and repository Songs/."""
import argparse
import base64
import hashlib
import gzip
import json
from pathlib import Path
import re
import shutil
import tempfile
import threading
import time
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer

from playwright.sync_api import sync_playwright

from gameplay_browser import fixture, FIRST_BEAT, TAP_COUNT
import subprocess

CHUNK_SIZE = 1024 * 1024
MAX_FILE_SIZE = 2**31 - 1
MAX_PACK_SIZE = MAX_FILE_SIZE * CHUNK_SIZE
STRESS_SONG_OFFSET = 2**31 + CHUNK_SIZE


def merge_songs(source, target):
    """Preserve native Songs/Group/Song filenames and relative references."""
    if not source.is_dir():
        raise ValueError(f"Song directory does not exist: {source}")
    target.mkdir(parents=True, exist_ok=True)
    names = {p.relative_to(target).as_posix().casefold():
             p.relative_to(target).as_posix() for p in target.rglob("*")}
    for path in sorted(source.rglob("*")):
        relative = path.relative_to(source)
        if any(part.startswith(".") or part == "__MACOSX" for part in relative.parts):
            continue
        if path.is_symlink() or any("\\" in part or ":" in part for part in relative.parts):
            raise ValueError(f"Invalid song path: {relative}")
        name = relative.as_posix()
        key = name.casefold()
        if key in names and names[key] != name:
            raise ValueError(f"Case-insensitive song path collision: {names[key]} / {name}")
        names[key] = name
        destination = target / relative
        if path.is_dir():
            destination.mkdir(parents=True, exist_ok=True)
        elif path.is_file():
            if destination.exists():
                raise ValueError(f"Song file already exists: {relative}")
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(path, destination)
        else:
            raise ValueError(f"Unsupported song file: {relative}")


def pack(content, output, song_data_floor=0):
    # The optional sparse address gap belongs only to a separate test
    # pack. Production remains contiguous and does not download padding.
    if song_data_floor < 0 or song_data_floor % CHUNK_SIZE or song_data_floor > MAX_PACK_SIZE:
        raise ValueError("Invalid song data floor")
    rows, files, offset = [], {}, 0
    digest = hashlib.sha256(b"OpenITG sentinel pack v3\0")
    songs_start = None
    packs = output / "packs"
    packs.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=packs) as tmp:
        tmp = Path(tmp)
        buffer = bytearray()
        index = 0
        # Keep the application, generated caches and theme assets together.
        # Song payloads start at a separate chunk boundary so a core read
        # can never pull unrelated music/video into the startup cache.
        def order(path):
            relative = path.relative_to(content)
            return (relative.parts[0].casefold() == "songs", relative.as_posix())
        for path in sorted(content.rglob("*"), key=order):
            if path.is_symlink():
                raise ValueError(f"Unexpected symlink: {path}")
            name = path.relative_to(content).as_posix()
            if path.is_dir():
                rows.append(["content", name, None, 0])
                continue
            if songs_start is None and path.relative_to(content).parts[0].casefold() == "songs":
                if buffer:
                    padding = bytes(CHUNK_SIZE - len(buffer))
                    digest.update(padding)
                    buffer.extend(padding)
                    offset += len(padding)
                    (tmp / f"{index}.bin").write_bytes(b"\x01" + buffer)
                    index += 1
                    buffer.clear()
                if offset < song_data_floor:
                    digest.update(b"\x00sparse-test-gap\x00" + str(song_data_floor-offset).encode())
                    offset = song_data_floor
                    index = offset // CHUNK_SIZE
                songs_start = offset
            size = path.stat().st_size
            if size > MAX_FILE_SIZE or offset + size > MAX_PACK_SIZE:
                raise ValueError("Static asset exceeds native file/pack address bounds: " + name)
            files[name] = [offset, size]
            offset += size
            file_digest = hashlib.sha256()
            with path.open("rb") as stream:
                while data := stream.read(CHUNK_SIZE - len(buffer)):
                    digest.update(data)
                    file_digest.update(data)
                    buffer.extend(data)
                    if len(buffer) == CHUNK_SIZE:
                        (tmp / f"{index}.bin").write_bytes(b"\x01" + buffer)
                        index += 1
                        buffer.clear()
            # Stable per-file hash in the manifest's mtime field. Native
            # OpenITG invalidates its song cache even for same-size edits.
            file_hash = int.from_bytes(file_digest.digest()[:4], "big") % 2147483647
            rows.append(["content", name, size, file_hash])
        if buffer:
            (tmp / f"{index}.bin").write_bytes(b"\x01" + buffer)
        # Content-addressed chunk paths avoid mixing releases in CDN caches.
        digest.update(json.dumps(files, ensure_ascii=False, sort_keys=True).encode())
        version = digest.hexdigest()[:24]
        # A second identical pack needs no duplicate directory.
        if not (packs / version).exists():
            shutil.copytree(tmp, packs / version)
    (output / "demo-manifest.json").write_text(json.dumps({
        "rows": sorted(rows, key=lambda row: row[1]), "files": files,
        "chunkSize": CHUNK_SIZE, "version": version, "packSize": offset,
        "songDataOffset": offset if songs_start is None else songs_start,
        "startupChunks": [],
    }, ensure_ascii=False, separators=(",", ":")), encoding="utf-8")
    print(f"Packed {len(files)} public files, {offset} bytes")


def read_uleb(data, pos, end):
    value = 0
    for shift in range(0, 35, 7):
        if pos >= end:
            raise ValueError("Truncated WASM section length")
        byte = data[pos]
        pos += 1
        value |= (byte & 127) << shift
        if not byte & 128:
            if value > 0xffffffff:
                raise ValueError("Invalid WASM section length")
            return value, pos
    raise ValueError("Invalid WASM section length")


def strip_wasm_debug(data):
    """Preserve all executable sections and non-debug custom sections."""
    if data[:8] != b"\0asm\x01\0\0\0":
        raise ValueError("Invalid WebAssembly header")
    out = bytearray(data[:8])
    pos = 8
    while pos < len(data):
        start = pos
        section_id = data[pos]
        size, payload = read_uleb(data, pos + 1, len(data))
        pos = payload + size
        if pos > len(data):
            raise ValueError("Truncated WASM section")
        if section_id == 0:
            length, name_start = read_uleb(data, payload, pos)
            if name_start + length > pos:
                raise ValueError("Truncated WASM custom section name")
            name = data[name_start:name_start + length]
            if name.startswith((b".debug_", b".zdebug_")):
                continue
        out.extend(data[start:pos])
    return bytes(out)


def package_engine(build, output):
    # Pages clients do not need compiler DWARF data. Keep the unmodified
    # downloadable desktop build; only strip debug sections for public hosting.
    original = (build / "openitg.wasm").read_bytes()
    wasm = strip_wasm_debug(original)
    version = hashlib.sha256(wasm).hexdigest()
    folder = output / "engine" / version
    folder.mkdir(parents=True)
    parts = []
    for index, offset in enumerate(range(0, len(wasm), CHUNK_SIZE)):
        chunk = wasm[offset:offset + CHUNK_SIZE]
        compressed = gzip.compress(chunk, compresslevel=6, mtime=0)
        # Never enlarge tiny/incompressible chunks. Use a distinct URL for
        # gzip so a browser/CDN cannot reuse the old raw chunk under it.
        encoding, wire = ("gzip", compressed) if len(compressed) < len(chunk) else ("raw", chunk)
        suffix = ".gz.bin" if encoding == "gzip" else ".bin"
        (folder / f"{index}{suffix}").write_bytes(wire)
        parts.append({"size": len(chunk), "sha256": hashlib.sha256(chunk).hexdigest(),
                      "encoding": encoding, "wireSize": len(wire),
                      "wireSha256": hashlib.sha256(wire).hexdigest()})
    transfer_size = sum(part["wireSize"] for part in parts)
    (output / "engine-manifest.json").write_text(json.dumps({
        "version": version, "size": len(wasm), "transferSize": transfer_size, "parts": parts,
    }, separators=(",", ":")), encoding="utf-8")
    print(f"Pages WASM: {len(original)} -> {len(wasm)} executable bytes -> {transfer_size} transfer bytes in {len(parts)} verified chunks")


def publish(build, content, output, song_data_floor=0):
    output.mkdir(parents=True, exist_ok=False)
    here = Path(__file__).resolve().parent
    shutil.copyfile(build / "openitg.js", output / "openitg.js")
    package_engine(build, output)
    # Delay the native entrypoint until the static manifest and saved state
    # are available. The packaged loopback HTML remains unchanged.
    html = (build / "openitg.html").read_text(encoding="utf-8")
    engine = '<script async type="text/javascript" src="openitg.js"></script>'
    if html.count(engine) != 1:
        raise ValueError("Unexpected Emscripten engine script tag")
    # The root and legacy deep link use the same application surface.
    application = html.replace(engine, '<script src="pages-runtime.js"></script>')
    for name in ("index.html", "openitg.html"):
        (output / name).write_text(application, encoding="utf-8")
    shutil.copyfile(here / "pages_runtime.js", output / "pages-runtime.js")
    shutil.copyfile(here / "private_pack.js", output / "private-pack.js")
    shutil.copyfile(here / "audio_test.html", output / "audio-test.html")
    for worker in build.glob("openitg*.worker.js"):
        shutil.copyfile(worker, output / worker.name)
    shutil.copyfile(here / "pages_sw.js", output / "pages-sw.js")
    (output / ".nojekyll").touch()
    pack(content, output, song_data_floor)


def native_cache_path(path):
    """Only derived native caches of this immutable release may enter public content."""
    return re.fullmatch(
        r"Cache/(?:index\.cache|banners\.cache|(?:Songs|Banners|Courses)/[0-9]+)",
        path, flags=re.IGNORECASE) is not None


def validate_native_cache_index(data):
    """Reject generated INI entries the native reader would skip.

    Keep native cache files byte-for-byte; never repair or synthesize the
    index on the publication side. The engine must write a readable key.
    """
    lines = data.decode("utf-8-sig").splitlines()
    section = None
    version = None
    keys = set()
    for line in lines:
        if line.startswith("[") and line.endswith("]"):
            section = line[1:-1]
            continue
        if section != "Cache" or "=" not in line:
            continue
        key, value = line.split("=", 1)
        if key == "CacheVersion":
            version = int(value)
            continue
        if key.startswith(("//", "#")) or not key or key in keys:
            raise ValueError(f"Native cache index contains unreadable or duplicate key: {key!r}")
        number = int(value)
        if not 0 < number <= 0xffffffff:
            raise ValueError(f"Invalid native directory hash for {key!r}")
        keys.add(key)
    if version is None or not keys:
        raise ValueError("Native cache index contains no usable song entries")
    return keys


def repack_native_cache(content, output, song_data_floor=0):
    """Pack generated cache files without changing native song-file hashes."""
    manifest_path = output / "demo-manifest.json"
    previous = json.loads(manifest_path.read_text(encoding="utf-8"))
    index = content / "Cache" / "index.cache"
    keys = validate_native_cache_index(index.read_bytes())
    song_keys = sum(key.lstrip("/").lower().startswith("songs/") for key in keys)
    print(f"Native index contains {song_keys} song keys and {len(keys)-song_keys} other keys", flush=True)
    pack(content, output, song_data_floor)
    current = json.loads(manifest_path.read_text(encoding="utf-8"))
    # Every original file (including courses) must keep its native hash.
    # Only the allowlisted generated cache files may be added.
    before = {r[1]: r[2:] for r in previous["rows"]
              if r[2] is not None and not native_cache_path(r[1])}
    after = {r[1]: r[2:] for r in current["rows"]
             if r[2] is not None and not native_cache_path(r[1])}
    if before != after:
        raise RuntimeError("Original content hashes changed during native cache publication")
    if previous["version"] != current["version"]:
        shutil.rmtree(output / "packs" / previous["version"])


def write_catalog_folder_index(output, results):
    """Use only the exact native scanner's decisions for immutable folders."""
    path = output / "demo-manifest.json"
    manifest = json.loads(path.read_text(encoding="utf-8"))
    folders = {r[1] for r in manifest["rows"] if r[2] is None
               and len(r[1].split("/")) == 3 and r[1].split("/")[0].casefold() == "songs"}
    if not isinstance(results, dict) or set(results) != folders or any(
            type(v) is not bool for v in results.values()):
        raise RuntimeError("Published native folder decisions do not cover the exact song directories")
    manifest["catalogRejectedSongFolders"] = sorted(folder for folder, accepted in results.items()
                                                     if not accepted)
    path.write_text(json.dumps(manifest, ensure_ascii=False, separators=(",", ":")), encoding="utf-8")
    print(f"Native catalog index: {sum(results.values())} playable folders, "
          f"{len(results)-sum(results.values())} prevalidated unavailable folders", flush=True)


def write_browser_catalog(output, records, folders):
    """Ship native metadata only; the full charts remain in lazy cache files."""
    path = output / "demo-manifest.json"
    manifest = json.loads(path.read_text(encoding="utf-8"))
    normalize = lambda name: "/".join(part for part in name.split("/") if part)
    files = {name.casefold() for name in manifest["files"]}
    accepted = {folder for folder, playable in folders.items() if playable}
    visited = set()
    for record in records:
        if not isinstance(record, list) or len(record) != 6:
            raise RuntimeError("Invalid native catalog record")
        directory, group, banner, alias, cache, metadata = record
        if not all(isinstance(s, str) for s in (directory, group, banner, cache, metadata)) or type(alias) is not bool:
            raise RuntimeError("Invalid native catalog fields")
        if (normalize(cache).casefold() not in files or not directory.endswith("/") or not group or
                "#HASMUSIC:1;" not in metadata or re.search(r"(?m)^#NOTES2?:", metadata)):
            raise RuntimeError("Native catalog entry is missing its lazy cache or contains note rows")
        if not alias:
            folder = normalize(directory)
            if folder in visited or folder not in accepted:
                raise RuntimeError("Duplicate or unknown native catalog folder")
            visited.add(folder)
    if visited != accepted:
        raise RuntimeError("Native metadata catalog does not match the actual accepted folders")
    manifest["catalogIndex"] = {"format": "native-sm-metadata-v1", "packVersion": manifest["version"],
                                "folderCount": len(folders), "records": records}
    path.write_text(json.dumps(manifest, ensure_ascii=False, separators=(",", ":")), encoding="utf-8")
    print(f"Compact native song catalog: {len(records)} records, "
          f"{sum(len(item[5].encode('utf-8')) for item in records)} metadata bytes", flush=True)


def remap_screen_ranges(manifest, traces):
    """Translate native file-relative reads into this pack's chunk numbers."""
    files = {name.casefold(): (offset, size)
             for name, (offset, size) in manifest["files"].items()}
    result = {}
    for screen, rows in traces.items():
        if not isinstance(screen, str) or not screen or not isinstance(rows, list) or len(rows) > 4096:
            raise ValueError("Invalid native screen trace")
        keys = {}
        for row in rows:
            if not isinstance(row, list) or len(row) != 3:
                raise ValueError("Invalid native screen range")
            name, start, length = row
            if (not isinstance(name, str) or name.casefold().split("/")[0] not in
                    ("themes", "noteskins", "characters", "announcers", "data", "bganimations", "randommovies") or
                    type(start) is not int or type(length) is not int or start < 0 or length <= 0):
                raise ValueError("Invalid native screen range")
            if name.casefold() not in files:
                raise ValueError("Native screen dependency missing: " + name)
            offset, size = files[name.casefold()]
            if start + length > size:
                raise ValueError("Native screen range exceeds file: " + name)
            first, last = (offset + start)//CHUNK_SIZE, (offset + start + length - 1)//CHUNK_SIZE
            for index in range(first, last+1):
                keys[index] = None
        if len(keys) > 24:
            print(f"Native screen trace {screen}: {len(keys)} chunks, bounded to 24", flush=True)
        result[screen] = list(keys)[:24]
    return result


def write_startup_plan(output, chunks, library_tasks=None, screen_ranges=None, screen_textures=None):
    """Attach the exact measured native cold-boot chunk order to this pack."""
    path = output / "demo-manifest.json"
    manifest = json.loads(path.read_text(encoding="utf-8"))
    count = (manifest["packSize"] + CHUNK_SIZE - 1) // CHUNK_SIZE
    if (not isinstance(chunks, list) or not 1 <= len(chunks) <= 24 or
            any(type(i) is not int or not 0 <= i < count for i in chunks) or
            len(set(chunks)) != len(chunks)):
        raise ValueError("Invalid native startup chunk trace")
    manifest["startupChunks"] = chunks
    if library_tasks is not None:
        if not isinstance(library_tasks, dict):
            raise ValueError("Invalid native library task trace")
        for key, values in library_tasks.items():
            if (not isinstance(key, str) or not key or not isinstance(values, list) or
                    len(values) > 24 or any(type(i) is not int or not 0 <= i < count for i in values) or
                    len(set(values)) != len(values)):
                raise ValueError("Invalid native library task trace")
        manifest["libraryTasks"] = library_tasks
    if screen_ranges is not None:
        manifest["screenChunks"] = remap_screen_ranges(manifest, screen_ranges)
        print("Native screen dependency plans:", json.dumps(manifest["screenChunks"]), flush=True)
    if screen_textures is not None:
        files={name.casefold():size for name,(_,size) in manifest["files"].items()}
        validated={}
        for screen,rows in screen_textures.items():
            if not isinstance(screen,str) or not isinstance(rows,list) or len(rows)>128:
                raise ValueError("Invalid native texture plan")
            valid=[]
            for row in rows:
                if not isinstance(row,list) or len(row)!=11 or not all(isinstance(s,str) for s in row[:2]) or not all(type(n) is int for n in row[2:]):
                    raise ValueError("Invalid native texture ID")
                name="/".join(part for part in row[0].replace("\\","/").split("/") if part)
                if name.casefold().split("/")[0] not in ("themes","noteskins","characters","bganimations"):
                    raise ValueError("Invalid native texture path")
                if not 0<row[2]<=8192 or any(row[i] not in (0,1) for i in (3,7,8,9)) or not 0<=row[10]<=3:
                    raise ValueError("Invalid native texture settings")
                if 0<files.get(name.casefold(),0)<=2*CHUNK_SIZE:valid.append(row)
            validated[screen]=valid
        manifest["screenTextures"]=validated
        print("Native texture preparation counts:",json.dumps({k:len(v) for k,v in validated.items()}),flush=True)
    path.write_text(json.dumps(manifest, ensure_ascii=False, separators=(",", ":")),
                    encoding="utf-8")
    print(f"Native startup prefetch plan: {chunks}", flush=True)


class CacheHost(SimpleHTTPRequestHandler):
    def log_message(self, fmt, *args):
        # A large library can produce thousands of ordinary range reads.
        # Keep errors visible without flooding the publication log.
        if len(args) < 2 or not str(args[1]).startswith(("2", "3")):
            super().log_message(fmt, *args)


def confirm_fixture_song(page):
    """Confirm exactly one concrete native selection, not a timed Start loop.

    Start is also the native options shortcut once the choice is made.
    Media preparation can take many frames, so repeated presses are not
    a valid way to wait for readiness.
    """
    page.wait_for_function("""() => Module.gameScreen === 'ScreenSelectMusic' &&
        window.openitgWheelSelection?.song &&
        window.openitgSongChoice && !openitgSongChoice.transitioning &&
        !openitgSongChoice.pending && !openitgSongChoice.chosen""", timeout=60000)
    page.keyboard.press("Enter", delay=80)
    page.wait_for_function("""() => Module.gameScreen !== 'ScreenSelectMusic' ||
        window.openitgSongChoice?.pending || window.openitgSongChoice?.chosen""", timeout=15000)


def native_cache_boot(browser, url, content=None, trace_screens=False, expected_library=None, expected_catalog=None):
    """Run the exact Pages engine in a fresh, isolated browser context.

    The first pass exports only generated cache files. The second pass
    requires a native cache hit: no song-cache/index regeneration on title.
    No alternative parser, duration estimate, chart rewrite or profile export.
    """
    context = browser.new_context(viewport={"width": 1280, "height": 960})
    page = context.new_page()
    errors, recent, cache_log = [], [], []
    page.on("pageerror", lambda error: errors.append(str(error)))
    def console(message):
        if any(term in message.text.lower() for term in
               ("cache format", "cache/index.cache", "cache/songs/", "useless cache entry",
                "browser cache index write")):
            if len(cache_log) < 30:
                cache_log.append(message.text)
        recent.append(message.text)
        if len(recent) > 40:
            recent.pop(0)
    page.on("console", console)
    started = time.monotonic()
    try:
        query = ["assettrace=1", "diagnostics=1"] if trace_screens else []
        # The second pass reads the serialized native caches, which have
        # exact persisted edit hashes. The third reconstructs the index.
        if content is None: query.append("catalogbuild=1")
        page.goto(url + ("?" + "&".join(query) if query else ""), wait_until="commit")
        page.wait_for_function(
            """() => window.Module?.gameScreen === 'ScreenTitleMenu' ||
                      window.openitgPagesError || window.openitgPages?.error""",
            timeout=600000)
        title_wall_ms = round((time.monotonic() - started) * 1000)
        title_io = page.evaluate("() => ({...openitgPerformance.io})")
        page.wait_for_function("() => window.Module?.libraryReady !== false", timeout=600000)
        page.wait_for_function("() => window.openitgPages?.pending === 0", timeout=120000)
        if errors or page.evaluate("() => window.openitgPagesError || openitgPages.error"):
            raise RuntimeError("Native cache boot failed: " + str(errors + recent))
        rows = page.evaluate("""async () =>
            (await (await fetch('./api/manifest')).json())
                .filter(row => row[0] === 'state')""")
        cache = [(name, size) for _, name, size, _ in rows if native_cache_path(name)]
        stats = page.evaluate("""() => ({startup:openitgPerformance.startup,
            io:openitgPerformance.io, shared_pack:openitgPages.sharedPack?.snapshot(),
            catalog_tasks:openitgPages.catalogTaskTimings})""")
        stats["title_wall_ms"] = title_wall_ms
        stats["title_io"] = title_io
        stats["library_wall_ms"] = round((time.monotonic() - started) * 1000)
        stats["library"] = page.evaluate("() => openitgPerformance.library || null")
        folder_results = page.evaluate("() => openitgPages.catalogFolderResults")
        if len(folder_results) != stats["library"]["total"]:
            raise RuntimeError("Native folder decisions incomplete")

        # A complete persisted native catalog, not just a ready flag, is
        # required after the incremental export. Parse using browser XML.
        stats["catalog_xml"] = page.evaluate("""async () => {
            const response=await fetch('./state/Data/Catalog.xml');
            if(!response.ok)throw Error('Missing native Catalog.xml: '+response.status);
            const xml=await response.text();
            const doc=new DOMParser().parseFromString(xml,'application/xml');
            if(doc.querySelector('parsererror') || doc.documentElement.tagName!=='Catalog')
                throw Error('Invalid persisted native Catalog.xml');
            for(const section of ['Totals','Songs','Courses','Types'])
                if(!doc.querySelector('Catalog > '+section))throw Error('Missing catalog section '+section);
            const dirs=Array.from(doc.querySelectorAll('Catalog > Songs > Song'),s=>s.getAttribute('Dir'));
            if(dirs.some(d=>!d)||new Set(dirs).size!==dirs.length)throw Error('Missing or duplicate native song ID');
            return {songs:dirs.length,stressSongs:dirs.filter(d=>d.toLowerCase().includes('stress group ')).length,
                courses:doc.querySelectorAll('Catalog > Courses > Course').length,bytes:new TextEncoder().encode(xml).length};
        }""")
        if stats["library"]["songs"] == 1000:
            if stats["catalog_xml"]["songs"] != 1000 or stats["catalog_xml"]["stressSongs"] != 999:
                raise RuntimeError("Incomplete native stress catalog XML: "+json.dumps(stats["catalog_xml"]))
        # Native course radar caches are release-specific. Private mounts
        # remove all generated cache content and regenerate for their library.
        stats["local_course_cache_files"] = sum(
            name.lower().startswith("cache/courses/") for _, name, _, _ in rows)
        if content is None:
            if expected_library is not None and stats["library"] != expected_library:
                raise RuntimeError("Published native catalog differs from uncached catalog: "
                                   + json.dumps({"expected": expected_library, "actual": stats["library"]})
                                   + "; native cache log: " + str(cache_log))
            manifest_rejected = page.evaluate("() => openitgPages.manifest.catalogRejectedSongFolders || []")
            if sorted(k for k, v in folder_results.items() if not v) != manifest_rejected:
                raise RuntimeError("Native folder acceptance differs from published decisions")
            regenerated = [name for name, _ in cache
                           if name.lower().startswith(("cache/songs/", "cache/banners/", "cache/courses/")) or
                           name.lower() in ("cache/index.cache", "cache/banners.cache")]
            if regenerated:
                raise RuntimeError("Published native cache missed: " + str(regenerated[:20]) +
                                   "; boot metrics: " + json.dumps(stats) +
                                   "; native cache log: " + str(cache_log))
            records = page.evaluate("() => openitgPages.catalogExportRecords")
            if len(records) != stats["library"]["songs"]:
                raise RuntimeError("Native metadata export has missing songs")
            if expected_catalog is not None:
                index_stats = page.evaluate("() => openitgPerformance.catalogIndex")
                if not index_stats["used"] or index_stats["fallback"] or index_stats["startupAssetReads"]:
                    raise RuntimeError("Indexed catalog touched per-song assets or fell back: " + json.dumps(index_stats))
                # Compare the native reserialization of every restored
                # field: BPM/sample/timing, IDs, radar, difficulty, meter,
                # paths, group aliases and exact persisted edit hashes.
                if records != expected_catalog:
                    first = next((i for i,(a,b) in enumerate(zip(records,expected_catalog)) if a!=b),None)
                    details = {}
                    if first is not None:
                        a,b=records[first],expected_catalog[first]
                        details["fields"]=[i for i,(x,y) in enumerate(zip(a,b)) if x!=y]
                        for x,y in zip(a[5].splitlines(),b[5].splitlines()):
                            if x!=y:
                                details["first_metadata_tag"]=[x.split(":",1)[0],y.split(":",1)[0]]
                                details["line_lengths"]=[len(x),len(y)]
                                break
                        details["metadata_line_counts"]=[len(a[5].splitlines()),len(b[5].splitlines())]
                    raise RuntimeError("Indexed native catalog metadata differs from the cached scan at record " + str(first) + ": " + json.dumps(details))
                stats["catalog_index"] = index_stats
            stats["startup_chunks"] = page.evaluate("() => openitgPages.startupChunks")
            stats["published_plan"] = page.evaluate("() => openitgPages.manifest.startupChunks")
            print("Native cached boot:", json.dumps(stats), flush=True)
            library_traces = page.evaluate("() => openitgPages.libraryTraces")
            screen_ranges = None
            screen_textures = None
            if trace_screens:
                # Trace the complete native route, including late gameplay
                # sound requests, evaluation and the return to selection.
                # Course-only dependencies are traced in the fixed-course pack.
                course = trace_screens == "course"
                def key(name):
                    page.keyboard.press(name, delay=80)
                    page.wait_for_timeout(500)
                page.wait_for_function("() => openitgMenuState?.screen==='ScreenTitleMenu' && openitgMenuState.ready", timeout=60000)
                if course:
                    for _ in range(10):
                        if page.evaluate("() => openitgMenuState.choice") == 2:
                            break
                        key("ArrowDown")
                    else:
                        raise RuntimeError("Cannot reach native course mode")
                key("Enter")
                page.wait_for_function("() => openitgMenuState?.screen==='ScreenSelectStyle2' && openitgMenuState.ready", timeout=60000)
                key("ArrowRight")
                key("Enter")
                selection = "ScreenSelectMusicCourse" if course else "ScreenSelectMusic"
                page.wait_for_function("name => Module.gameScreen===name && window.openitgSongChoice && !openitgSongChoice.transitioning && window.openitgWheelSelection", arg=selection, timeout=60000)
                if course:
                    for _ in range(256):
                        wheel = page.evaluate("() => openitgWheelSelection")
                        if wheel.get("course", "").lower().endswith("/clock pair.crs"):
                            break
                        key("Enter" if wheel["section"].casefold()=="browser verification" else "ArrowRight")
                    else:
                        raise RuntimeError("Cannot trace native fixed course")
                    key("Enter")
                else:
                    confirm_fixture_song(page)
                for number, name in enumerate(("clock test", "clock second") if course else ("clock test",)):
                    page.wait_for_function("""name => Module.gameScreen==='ScreenGameplay' &&
                        openitgDiagnostics?.songDir.toLowerCase().split('/').filter(Boolean).at(-1)===name &&
                        openitgDiagnostics.music>0.3""", arg=name, timeout=180000)
                    page.evaluate("() => {window.traceKeys=[];}")
                    for beat in range(FIRST_BEAT, FIRST_BEAT+TAP_COUNT):
                        page.wait_for_function("""beat=>{
                            const d=openitgDiagnostics;
                            if(d.screen!=='ScreenGameplay'||d.beat<beat-0.04)return false;
                            const emit=(type,code)=>document.dispatchEvent(new KeyboardEvent(type,{code,bubbles:true,cancelable:true}));
                            for(const code of traceKeys)emit('keyup',code);
                            traceKeys=[['ArrowLeft','ArrowDown','ArrowUp','ArrowRight'][beat%4],
                                ['Numpad4','Numpad2','Numpad8','Numpad6'][beat%4]];
                            for(const code of traceKeys)emit('keydown',code);
                            return true;
                        }""", arg=beat, timeout=20000)
                    page.wait_for_timeout(150)
                    page.evaluate("() => {for(const code of traceKeys)document.dispatchEvent(new KeyboardEvent('keyup',{code,bubbles:true}));}")
                    if page.evaluate("() => openitgDiagnostics.hits") != [TAP_COUNT*(number+1)]*2:
                        raise RuntimeError("Native trace did not score the full fixture")
                page.wait_for_function("() => Module.gameScreen.startsWith('ScreenEvaluation')", timeout=60000)
                page.wait_for_timeout(3500)
                key("Enter")
                page.wait_for_function("name => Module.gameScreen===name && window.openitgSongChoice && !openitgSongChoice.transitioning", arg=selection, timeout=60000)
                page.wait_for_timeout(1200)
                screen_ranges = page.evaluate("() => openitgPages.screenRanges")
                screen_textures = page.evaluate("() => openitgPages.screenTextures")
                if not screen_textures.get("ScreenSelectStyle2"):
                    raise RuntimeError("Missing native style-screen texture trace")
                if not screen_ranges.get("ScreenGameplay") or not screen_ranges.get(selection) or not any(name.startswith("ScreenEvaluation") for name in screen_ranges):
                    raise RuntimeError("Incomplete native screen range trace")
                if errors or page.evaluate("() => openitgPages.error"):
                    raise RuntimeError("Native screen trace failed: " + str(errors + recent))
                print("Native screen range counts:", json.dumps(
                    {name:len(rows) for name, rows in screen_ranges.items()}), flush=True)
            return stats["startup_chunks"], library_traces, screen_ranges, screen_textures, records
        names = {name.lower() for name, _ in cache}
        if ("cache/index.cache" not in names or
                "cache/banners.cache" not in names or
                not any(name.startswith("cache/songs/") for name in names) or
                not any(name.startswith("cache/banners/") for name in names)):
            raise RuntimeError("Native song/banner cache incomplete: " + str(sorted(names)[:20]))
        for name, size in cache:
            encoded = page.evaluate("""async name => {
                const url = './state/' + name.split('/').map(encodeURIComponent).join('/');
                const response = await fetch(url);
                if (!response.ok) throw Error('Cache export HTTP ' + response.status);
                const bytes = new Uint8Array(await response.arrayBuffer());
                let binary = '';
                for (let i=0; i<bytes.length; i+=8192)
                    binary += String.fromCharCode(...bytes.subarray(i,i+8192));
                return btoa(binary);
            }""", name)
            data = base64.b64decode(encoded, validate=True)
            if len(data) != size or not data:
                raise RuntimeError("Invalid generated cache file: " + name)
            destination = content / name
            destination.parent.mkdir(parents=True, exist_ok=True)
            destination.write_bytes(data)
        print(f"Native uncached boot: {json.dumps(stats)}; exported {len(cache)} cache files", flush=True)
        return stats["library"], folder_results
    except Exception as error:
        raise RuntimeError("Native cache generation/verification failed: " + str(recent)) from error
    finally:
        context.close()


def publish_with_native_cache(build, content, output, trace_screens=False, screen_ranges=None,
                              song_data_floor=0, screen_textures=None):
    publish(build, content, output, song_data_floor)
    # Use the same immutable manifest metadata and native WASM engine as
    # the public client. A loopback file-server scan would hash mtimes
    # differently from the content-addressed Pages manifest.
    with ThreadingHTTPServer(("127.0.0.1", 0), partial(CacheHost, directory=output)) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            with sync_playwright() as pw:
                browser = pw.chromium.launch(headless=False, args=[
                    "--no-sandbox", "--disable-dev-shm-usage", "--use-gl=angle",
                    "--use-angle=swiftshader", "--enable-unsafe-swiftshader"])
                try:
                    url = f"http://127.0.0.1:{server.server_port}/"
                    expected_library, folder_results = native_cache_boot(browser, url, content)
                    repack_native_cache(content, output, song_data_floor)
                    write_catalog_folder_index(output, folder_results)
                    trace, library_tasks, measured_screens, measured_textures, catalog_records = native_cache_boot(
                        browser, url, trace_screens=trace_screens, expected_library=expected_library)
                    if measured_screens is not None:
                        def merge_trace(previous, measured, limit):
                            merged = {name:list(rows) for name,rows in (previous or {}).items()}
                            for name, rows in measured.items():
                                known = {tuple(row) for row in merged.get(name, [])}
                                target = merged.setdefault(name, [])
                                for row in rows:
                                    if tuple(row) not in known and len(target)<limit:
                                        target.append(row)
                                        known.add(tuple(row))
                            return merged
                        screen_ranges = merge_trace(screen_ranges, measured_screens, 4096)
                        screen_textures = merge_trace(screen_textures, measured_textures, 128)
                    write_browser_catalog(output, catalog_records, folder_results)
                    write_startup_plan(output, trace, library_tasks, screen_ranges, screen_textures)
                    # Verify the exact published trace in a third fresh
                    # context, after it actually exists in the manifest.
                    # The prior cached pass is the same-host no-plan baseline.
                    planned_trace, _, _, _, _ = native_cache_boot(browser, url, expected_library=expected_library, expected_catalog=catalog_records)
                    if not set(trace) & set(planned_trace):
                        raise RuntimeError("Published startup plan did not match native reads")
                finally:
                    browser.close()
        finally:
            server.shutdown()
            thread.join(timeout=5)
    return screen_ranges, screen_textures


def add_large_library_fixture(content, count=1000):
    """Populate only the test pack with real distinct native song folders.

    Reuse one existing generated recording and banner by native root-relative
    references. Avoid copying gigabytes of audio just to stress catalog size.
    """
    base = content / "Songs" / "Browser Verification" / "Clock Test"
    chart = (base / "clock.sm").read_text(encoding="utf-8")
    if "#MUSIC:clock.ogg;" not in chart or "#BANNER:clock-banner.png;" not in chart:
        raise ValueError("Unexpected generated stress chart")
    chart = chart.replace("#MUSIC:clock.ogg;",
                          "#MUSIC:Songs/Browser Verification/Clock Test/clock.ogg;")
    chart = chart.replace("#BANNER:clock-banner.png;",
                          "#BANNER:Songs/Browser Verification/Clock Test/clock-banner.png;")
    for number in range(1, count):
        name = f"Stress Track {number:04d}"
        folder = content / "Songs" / f"Stress Group {(number-1)//50+1:02d}" / name
        folder.mkdir(parents=True)
        (folder / "track.sm").write_text(
            chart.replace("#TITLE:Browser Clock Test;", f"#TITLE:{name};"), encoding="utf-8")


OVERSIZED_TAPS = 184

def add_oversized_fixture(content):
    """Actual 96 kHz stereo PCM, not padding: every streamed range is decoded."""
    song = content / "Songs" / "Browser Verification" / "Clock Test"
    seconds = (FIRST_BEAT + OVERSIZED_TAPS) // 2 + 3
    wav = song / "clock.wav"
    subprocess.run(["ffmpeg", "-hide_banner", "-loglevel", "error", "-f", "lavfi",
                    "-i", "sine=frequency=440:sample_rate=96000", "-t", str(seconds),
                    "-ac", "2", "-c:a", "pcm_s16le", str(wav)], check=True)
    assert wav.stat().st_size > 32*CHUNK_SIZE
    (song / "clock.ogg").unlink()
    chart = song / "clock.sm"
    old = ",\n".join(["0000\n0000\n0000\n0000"] * (FIRST_BEAT // 4) +
                     ["1000\n0100\n0010\n0001"] * (TAP_COUNT // 4))
    new = ",\n".join(["0000\n0000\n0000\n0000"] * (FIRST_BEAT // 4) +
                     ["1000\n0100\n0010\n0001"] * (OVERSIZED_TAPS // 4))
    text = chart.read_text()
    assert text.count(old) == 4
    chart.write_text(text.replace(old,new).replace("#MUSIC:clock.ogg;","#MUSIC:clock.wav;"))


def add_multi_media_fixture(content):
    """Stream real PCM plus a larger external MPEG4 movie, including a loop."""
    add_oversized_fixture(content)
    movie=content/"RandomMovies"/"BrowserVerificationClock.avi"
    # Roughly 150 KiB/s of changing decoded video, in addition to
    # 375 KiB/s PCM; both fit the existing 768 KiB/s link envelope.
    # A 60-second movie loops during the 100+ second chart.
    subprocess.run(["ffmpeg","-hide_banner","-loglevel","error","-y","-f","lavfi",
                    "-i","testsrc2=size=320x240:rate=15","-t","60","-c:v","mpeg4",
                    "-q:v","2","-g","15","-pix_fmt","yuv420p","-an",str(movie)],check=True)
    assert 6*CHUNK_SIZE < movie.stat().st_size < 14*CHUNK_SIZE


def add_course_fixture(content):
    """Two genuinely different recordings and native fixed course entries."""
    first = content / "Songs" / "Browser Verification" / "Clock Test"
    second = first.with_name("Clock Second")
    shutil.copytree(first, second)
    (second / "clock.ogg").unlink()
    subprocess.run(["ffmpeg","-hide_banner","-loglevel","error","-f","lavfi",
                    "-i","sine=frequency=660:sample_rate=44100","-t","39","-ac","2",
                    "-c:a","pcm_s16le",str(second / "second.wav")],check=True)
    chart = second / "clock.sm"
    chart.write_text(chart.read_text().replace("#TITLE:Browser Clock Test;","#TITLE:Browser Clock Second;")
                     .replace("#MUSIC:clock.ogg;","#MUSIC:second.wav;"))
    course = content / "Courses" / "Browser Verification" / "Clock Pair.crs"
    course.parent.mkdir(parents=True,exist_ok=True)
    # Exercise both native lookup forms: an unqualified title distinct from
    # its directory and a group-qualified directory. Same two recordings.
    course.write_text("#COURSE:Browser Clock Pair;\n"
                      "#SONG:Browser Clock Test:Medium:;\n"
                      "#SONG:Browser Verification/Clock Second:Medium:;\n")


def adapt_imported_themes(content):
    """Keep the original theme data and stage bootable OpenITG visual variants.

    ITG2's later Lua actors rely on Actor method inheritance, arbitrary
    userdata fields and classes which this older engine does not have.
    Preserve the archive-derived files outside the selectable theme where
    needed instead of making a missing method fatal in an ordinary menu.
    """
    themes = content / "Themes"
    legacy = content / "LegacyThemeData"

    def preserve(path, theme):
        if not path.exists():
            return
        target = legacy / theme / path.relative_to(themes / theme)
        target.parent.mkdir(parents=True, exist_ok=True)
        path.rename(target)

    # These three variants share an incompatible generic header: their
    # Actor:header_init is not a BitmapText method in the native Lua API.
    # Removing that override lets the parent's real, screen-specific text
    # and animation run, including the actual title and style headers.
    for name in ("itg2-legacy", "ITG2FUN", "itg2ps2"):
        root = themes / name
        if not root.is_dir():
            continue
        preserve(root / "Graphics" / "ScreenWithMenuElements header.xml", name)
        colors = root / "Scripts" / "Colors.lua"
        if colors.is_file():
            data = colors.read_bytes()
            preserve(colors, name)
            # Native RageColor metrics accept a hex string, not a newer
            # StepMania color object. Preserve the actual supplied palette.
            colors.write_bytes(b"local function color(value) return value end\n" + data)
        # Native Lua exposes the category-based GetPath method; these
        # imported actor files use the newer convenience names.
        scripts = root / "Scripts"
        scripts.mkdir(exist_ok=True)
        (scripts / "00 OpenITGCompatibility.lua").write_text(
            "function ThemeManager:GetPathB(c,e) return self:GetPath(EC_BGANIMATIONS,c,e) end\n"
            "function ThemeManager:GetPathG(c,e) return self:GetPath(EC_GRAPHICS,c,e) end\n"
            "function ThemeManager:GetPathF(c,e) return self:GetPath(EC_FONTS,c,e) end\n"
            "function ThemeManager:GetPathS(c,e) return self:GetPath(EC_SOUNDS,c,e) end\n"
            "function color(value) return value end\n")
        if name == "itg2ps2":
            # The PS2 scroller uses a later GameCommand:GetText and
            # arbitrary Actor userdata fields. Retain the PS2 background
            # and graphics, but use native title-menu controls/choices.
            preserve(root / "Graphics" / "ScreenTitleMenu scroll.redir", name)
            preserve(root / "Graphics" / "_ScreenTitleMenu scroll choice", name)
            preserve(scripts / "Other.lua", name)
            # The rotating point arrays assumed Init runs after children
            # exist and used a later GetRotationY binding. Native Init runs
            # before children are loaded. Register a native update callback
            # from On instead: after each spin update, hide only points
            # turned toward the rear, using the native getrotation tuple.
            # Keep all of the original geometry, animation and textures.
            for points in (root / "BGAnimations" / "_shared background normal").glob("points-*.xml"):
                data = points.read_bytes()
                replacement = (
                    b'OnCommand="%function(self) self:SetUpdateFunction(function(frame) '
                    b"local child = frame:GetChild('1'); if child then "
                    b'local _, roty = child:getrotation(); roty = math.mod(roty,360); '
                    b'if roty &lt; 110 or roty &gt; 250 then child:visible(1) '
                    b'else child:visible(0) end end end) end"'
                )
                adapted, count = re.subn(
                    rb'''(?:Init|On)Command="%function\(self\)(?=[^"]*local child = self:GetChild\('1'\))(?=[^"]*child:GetRotationY\(\))[^"]+"''',
                    lambda match: replacement, data)
                if count:
                    preserve(points, name)
                    points.write_bytes(adapted)
            # Its later evaluation actors use player(...) and percentage
            # display methods not present here, and hide native score rows.
            # Keep results readable using the native evaluation screen.
            preserve(root / "BGAnimations" / "ScreenEvaluation underlay", name)
            metrics = root / "metrics.ini"
            data = metrics.read_bytes()
            preserve(metrics, name)
            metrics.write_bytes(re.sub(rb"(?ms)^\[(?:ScreenTitleMenu|ScreenEvaluationStage)\][^\r\n]*\r?\n.*?(?=^\[|\Z)", b"", data))

    # ITG1 Home is a much later PC theme with unknown ScreenStatsOverlay,
    # missing judgment enum constants, unsupported actor properties,
    # color(), and incompatible menu/branch scripts. Its original metrics
    # and scripts remain in the release's LegacyThemeData and in the repo.
    # Build a functional native variant from its artwork, not a second copy
    # of the red home skin. Use native screen behavior and transition XML,
    # swapping original image assets only when name/size match a parent.
    name = "itg1home"
    root = themes / name
    if not root.is_dir():
        return
    original = legacy / name
    original.parent.mkdir(parents=True, exist_ok=True)
    root.rename(original)
    root.mkdir()
    (root / "metrics.ini").write_text("[Global]\nFallbackTheme=home\n[Common]\nWindowTitle=OpenITG - ITG1 Home\n")
    info = original / "ThemeInfo.ini"
    if info.is_file():
        shutil.copy2(info, root / info.name)

    def png_size(path):
        with path.open("rb") as stream:
            prefix = stream.read(24)
        return prefix[16:24] if prefix[:8] == b"\x89PNG\r\n\x1a\n" else None

    for image in (original / "Graphics").glob("*.png"):
        for parent in ("home", "default", "fallback"):
            existing = themes / parent / "Graphics" / image.name
            if existing.is_file():
                if png_size(image) and png_size(image) == png_size(existing):
                    target = root / "Graphics" / image.name
                    target.parent.mkdir(exist_ok=True)
                    shutil.copy2(image, target)
                break

    # The distinct blue grid is the supplied ITG1 home background. Use
    # ordinary native actor commands (no legacy Lua) for each main menu.
    # File is colocated with the actor XML so no parent redirect is needed.
    source = original / "BGAnimations" / "_shared background base.png"
    if source.is_file():
        bg = root / "BGAnimations"
        bg.mkdir()
        shutil.copy2(source, bg / "_itg1 blue grid.png")
        actor = ('<ActorFrame><children><Layer File="_itg1 blue grid.png" '
                 'OnCommand="stretchto,SCREEN_LEFT,SCREEN_TOP,SCREEN_RIGHT,SCREEN_BOTTOM" />'
                 '</children></ActorFrame>\n')
        for screen in ("ScreenTitleMenu", "ScreenSelectStyle2", "ScreenSelectMusic",
                       "ScreenSelectMusicCourse", "ScreenOptionsMenu", "ScreenOpenITGOptions"):
            (bg / (screen + " background.xml")).write_text(actor)


def prepare(build, assets, output, songs, verification_output=None, native_cache=False,
            stress_output=None, oversized_output=None, course_output=None, multi_media_output=None):
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        for directory in ("d4", "game-data", "patch-data"):
            shutil.copytree(assets / directory, tmp / "merged", dirs_exist_ok=True)
        fixture(tmp / "merged", tmp / "demo", "ogg")
        # Exercise the native global movie lookup, not just files colocated
        # with the chart. The generated clip and chart timing stay unchanged.
        fixture_chart = tmp / "demo" / "Songs" / "Browser Verification" / "Clock Test" / "clock.sm"
        external_movie = tmp / "demo" / "RandomMovies" / "BrowserVerificationClock.avi"
        external_movie.parent.mkdir(parents=True, exist_ok=True)
        (fixture_chart.parent / "clock.avi").rename(external_movie)
        fixture_chart.write_text(fixture_chart.read_text().replace("clock.avi", external_movie.name))
        # Import the generated song via exactly the same repository-song
        # path as user uploads. Test it alone so arbitrary uploads cannot
        # make the automated gameplay test select a different track.
        (tmp / "demo" / "Songs").rename(tmp / "verification-songs")
        merge_songs(tmp / "verification-songs", tmp / "demo" / "Songs")
        screen_ranges = None
        screen_textures = None
        if verification_output is not None:
            if native_cache:
                screen_ranges, screen_textures = publish_with_native_cache(build, tmp / "demo", verification_output,
                                                          trace_screens=True)
            else:
                publish(build, tmp / "demo", verification_output)
            # Rebuild against the exact merged public library in its own
            # fresh state. Do not mix verification and public cache indexes.
            shutil.rmtree(tmp / "demo" / "Cache", ignore_errors=True)
        if stress_output is not None:
            if not native_cache:
                raise ValueError("Large-library verification requires native caches")
            stress = tmp / "stress"
            shutil.copytree(tmp / "demo", stress, ignore=shutil.ignore_patterns("Cache"))
            add_large_library_fixture(stress)
            publish_with_native_cache(build, stress, stress_output, screen_ranges=screen_ranges,
                                      song_data_floor=STRESS_SONG_OFFSET,screen_textures=screen_textures)
        if oversized_output is not None:
            if not native_cache:
                raise ValueError("Oversized playback verification requires native caches")
            oversized = tmp / "oversized"
            shutil.copytree(tmp / "demo", oversized, ignore=shutil.ignore_patterns("Cache"))
            add_oversized_fixture(oversized)
            publish_with_native_cache(build, oversized, oversized_output, screen_ranges=screen_ranges,
                                      song_data_floor=STRESS_SONG_OFFSET,screen_textures=screen_textures)
        if multi_media_output is not None:
            if not native_cache:
                raise ValueError("Multi-media verification requires native caches")
            multi=tmp/"multi-media"
            shutil.copytree(tmp/"demo",multi,ignore=shutil.ignore_patterns("Cache"))
            add_multi_media_fixture(multi)
            publish_with_native_cache(build,multi,multi_media_output,screen_ranges=screen_ranges,
                                      song_data_floor=STRESS_SONG_OFFSET,screen_textures=screen_textures)
        if course_output is not None:
            if not native_cache:
                raise ValueError("Course verification requires native caches")
            course = tmp / "course"
            shutil.copytree(tmp / "demo", course, ignore=shutil.ignore_patterns("Cache"))
            add_course_fixture(course)
            screen_ranges, screen_textures = publish_with_native_cache(
                build, course, course_output, trace_screens="course",
                screen_ranges=screen_ranges,screen_textures=screen_textures)
        # Import the owner's visual-only archive separately from the stock
        # game. Do not let it replace existing engine assets or the isolated
        # verification fixture. Only the production library uses this tree.
        visual_overlay = assets / "itg2-visuals"
        if visual_overlay.is_dir():
            merge_songs(visual_overlay, tmp / "demo")
            adapt_imported_themes(tmp / "demo")
        merge_songs(songs, tmp / "demo" / "Songs")
        if native_cache:
            publish_with_native_cache(build, tmp / "demo", output, screen_ranges=screen_ranges,screen_textures=screen_textures)
        else:
            publish(build, tmp / "demo", output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("build", "assets", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--songs", type=Path, default=Path("Songs"))
    parser.add_argument("--verification-output", type=Path)
    parser.add_argument("--stress-output", type=Path,
                        help="Build a separate 1,000-song native test pack; never publish it")
    parser.add_argument("--oversized-output", type=Path, help="Build separate native streaming test pack")
    parser.add_argument("--course-output", type=Path, help="Build separate native fixed-course verification pack")
    parser.add_argument("--multi-media-output",type=Path,help="Build native concurrent audio/video streaming pack")
    parser.add_argument("--native-cache", action="store_true",
                        help="Generate and validate native caches in Chromium (run under Xvfb)")
    args = parser.parse_args()
    prepare(args.build, args.assets, args.output, args.songs, args.verification_output,
            native_cache=args.native_cache, stress_output=args.stress_output, oversized_output=args.oversized_output,
            course_output=args.course_output,multi_media_output=args.multi_media_output)
