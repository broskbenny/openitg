"""Build a static Pages demo from public fixture assets and the compiled engine."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import tempfile

from gameplay_browser import fixture

CHUNK_SIZE = 1024 * 1024


def pack(content, output):
    rows, files, offset = [], {}, 0
    digest = hashlib.sha256()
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
            rows.append(["content", name, size, 0])
            files[name] = [offset, size]
            offset += size
            with path.open("rb") as stream:
                while data := stream.read(CHUNK_SIZE - len(buffer)):
                    digest.update(data)
                    buffer.extend(data)
                    if len(buffer) == CHUNK_SIZE:
                        (tmp / f"{index}.bin").write_bytes(buffer)
                        index += 1
                        buffer.clear()
        if buffer:
            (tmp / f"{index}.bin").write_bytes(buffer)
        # Content-addressed chunk paths avoid mixing releases in CDN caches.
        digest.update(json.dumps(files, ensure_ascii=False, sort_keys=True).encode())
        version = digest.hexdigest()[:24]
        shutil.copytree(tmp, packs / version)
    (output / "demo-manifest.json").write_text(json.dumps({
        "rows": rows, "files": files, "chunkSize": CHUNK_SIZE, "version": version,
    }, ensure_ascii=False, separators=(",", ":")), encoding="utf-8")
    print(f"Packed {len(files)} public files, {offset} bytes")


def prepare(build, assets, output):
    output.mkdir(parents=True, exist_ok=False)
    here = Path(__file__).resolve().parent
    for name in ("openitg.html", "openitg.js", "openitg.wasm"):
        shutil.copyfile(build / name, output / name)
    for worker in build.glob("openitg*.worker.js"):
        shutil.copyfile(worker, output / worker.name)
    shutil.copyfile(here / "pages_index.html", output / "index.html")
    shutil.copyfile(here / "pages_sw.js", output / "pages-sw.js")
    (output / ".nojekyll").touch()
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        for directory in ("d4", "game-data", "patch-data"):
            shutil.copytree(assets / directory, tmp / "merged", dirs_exist_ok=True)
        fixture(tmp / "merged", tmp / "demo", "ogg")
        pack(tmp / "demo", output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("build", "assets", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    args = parser.parse_args()
    prepare(args.build, args.assets, args.output)
