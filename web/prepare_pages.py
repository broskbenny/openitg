"""Build the static Pages library from bundled assets and repository Songs/."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import tempfile

from gameplay_browser import fixture

CHUNK_SIZE = 1024 * 1024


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


def pack(content, output):
    rows, files, offset = [], {}, 0
    digest = hashlib.sha256(b"OpenITG sentinel pack v2\0")
    packs = output / "packs"
    packs.mkdir(parents=True)
    with tempfile.TemporaryDirectory(dir=packs) as tmp:
        tmp = Path(tmp)
        buffer = bytearray()
        index = 0
        for path in sorted(content.rglob("*")):
            if path.is_symlink():
                raise ValueError(f"Unexpected symlink: {path}")
            name = path.relative_to(content).as_posix()
            if path.is_dir():
                rows.append(["content", name, None, 0])
                continue
            size = path.stat().st_size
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
        shutil.copytree(tmp, packs / version)
    (output / "demo-manifest.json").write_text(json.dumps({
        "rows": rows, "files": files, "chunkSize": CHUNK_SIZE, "version": version,
    }, ensure_ascii=False, separators=(",", ":")), encoding="utf-8")
    print(f"Packed {len(files)} public files, {offset} bytes")


def publish(build, content, output):
    output.mkdir(parents=True, exist_ok=False)
    here = Path(__file__).resolve().parent
    for name in ("openitg.js", "openitg.wasm"):
        shutil.copyfile(build / name, output / name)
    # Delay the native entrypoint until the static manifest and saved state
    # are available. The packaged loopback HTML remains unchanged.
    html = (build / "openitg.html").read_text(encoding="utf-8")
    engine = '<script async type="text/javascript" src="openitg.js"></script>'
    if html.count(engine) != 1:
        raise ValueError("Unexpected Emscripten engine script tag")
    (output / "openitg.html").write_text(
        html.replace(engine, '<script src="pages-runtime.js"></script>'), encoding="utf-8")
    shutil.copyfile(here / "pages_runtime.js", output / "pages-runtime.js")
    for worker in build.glob("openitg*.worker.js"):
        shutil.copyfile(worker, output / worker.name)
    shutil.copyfile(here / "pages_index.html", output / "index.html")
    shutil.copyfile(here / "pages_sw.js", output / "pages-sw.js")
    (output / ".nojekyll").touch()
    pack(content, output)


def prepare(build, assets, output, songs, verification_output=None):
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        for directory in ("d4", "game-data", "patch-data"):
            shutil.copytree(assets / directory, tmp / "merged", dirs_exist_ok=True)
        fixture(tmp / "merged", tmp / "demo", "ogg")
        # Import the generated song via exactly the same repository-song
        # path as user uploads. Test it alone so arbitrary uploads cannot
        # make the automated gameplay test select a different track.
        (tmp / "demo" / "Songs").rename(tmp / "verification-songs")
        merge_songs(tmp / "verification-songs", tmp / "demo" / "Songs")
        if verification_output is not None:
            publish(build, tmp / "demo", verification_output)
        merge_songs(songs, tmp / "demo" / "Songs")
        publish(build, tmp / "demo", output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("build", "assets", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--songs", type=Path, default=Path("Songs"))
    parser.add_argument("--verification-output", type=Path)
    args = parser.parse_args()
    prepare(args.build, args.assets, args.output, args.songs, args.verification_output)
