"""Prepare *user-supplied* legacy assets for local browser playback.

The output includes the user's source media; keep it private. Do not commit
the .itgpack or the input directory to a public repository.
Usage: python web/private_pack.py extracted-content MyLibrary.itgpack
"""
import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path, PurePosixPath
import posixpath
import re
import shutil
import struct
import tempfile
import zipfile

MAGIC = b"OITGPK1\n"
CHUNK = 1024 * 1024
ROOTS = {s.casefold(): s for s in (
    "Songs", "Themes", "RandomMovies", "Courses", "NoteSkins",
    "BackgroundEffects", "BackgroundTransitions", "CDTitles",
    "Characters", "Announcers", "BGAnimations",
)}
EXT = set(".sm .dwi .ssc .crs .ogg .mp3 .wav .flac .mpg .mpeg .avi .mp4 .webm .png .jpg .jpeg .gif .bmp .xml .ini .redir .txt .lua .ms3d .xsl".split())
AUDIO = set(".ogg .mp3 .wav .flac".split())
TEXT = set(".ini .xml .lua .redir .txt .sm .dwi .ssc .crs .xsl".split())
MAX_SIZE = 8 * 1024**3


def collect(source):
    files = {}
    for p in sorted(source.rglob("*")):
        if p.is_symlink():
            raise ValueError(f"Unexpected symlink: {p.relative_to(source)}")
        if not p.is_file():
            continue
        rel = p.relative_to(source)
        if rel.parts[0].casefold() not in ROOTS or p.suffix.lower() not in EXT:
            continue
        if any(part.startswith(".") or any(c in part for c in ("\\", ":", "\0")) for part in rel.parts):
            continue
        parts = (ROOTS[rel.parts[0].casefold()], *rel.parts[1:])
        if len(parts) < 2:
            continue
        if parts[0] == "Themes" and parts[1].casefold() in {"default","fallback","fallback2"}:
            # Never replace the working OpenITG default or fallback theme.
            alias={"default":"itg2-legacy","fallback":"itg2-fallback","fallback2":"itg2-fallback2"}[parts[1].casefold()]
            parts = (parts[0], alias, *parts[2:])
        name = PurePosixPath(*parts).as_posix()
        key = name.casefold()
        if key in files:
            raise ValueError(f"Case-insensitive collision: {name} and {files[key][0]}")
        files[key] = (name, p)
    return files


def clean_metrics(data):
    # Legacy Roxor metrics use "key%\n" followed by a uint32 length and
    # native Lua 5.0 bytecode. Omit the incompatible override, letting the
    # compatible parent theme supply its own command instead.
    count = 0
    while (pos := data.find(b"\x1bLua")) >= 0:
        if pos < 4:
            raise ValueError("Unexpected compiled metric format")
        length = struct.unpack_from("<I", data, pos - 4)[0]
        before = data.rfind(b"\n", 0, pos - 5) + 1
        if not data[before:pos - 4].endswith(b"%\n") or length < 4 or pos + length > len(data):
            raise ValueError("Invalid compiled metric length")
        data = data[:before] + data[pos + length:].lstrip(b"\r\n")
        count += 1
    return data, count


def unpack_embedded(source, target):
    """Old packs occasionally store a ZIP under a .ogg name. Read only
    bounded known asset entries; no executables, links or recursive ZIPs."""
    recovered=[]
    total=0
    for p in source.rglob("*.ogg"):
        with p.open("rb") as f:
            if f.read(4)!=b"PK\x03\x04":continue
        with zipfile.ZipFile(p) as z:
            if len(z.infolist())>10000:raise ValueError("Oversized embedded asset index")
            for item in z.infolist():
                path=PurePosixPath(item.filename.replace("\\","/"))
                if item.is_dir() or not path.parts or path.parts[0].casefold() not in ROOTS or path.suffix.lower() not in EXT:
                    continue
                if path.is_absolute() or any(q in ("..",".","") or q.startswith(".") or ":" in q or "\0" in q for q in path.parts):
                    raise ValueError("Invalid embedded asset path")
                if (item.external_attr>>16)&0o170000==0o120000:
                    raise ValueError("Unexpected embedded link")
                if item.flag_bits&1 or item.file_size>64*CHUNK or total+item.file_size>256*CHUNK:
                    raise ValueError("Oversized or encrypted embedded asset")
                dest=target.joinpath(*path.parts)
                if dest.exists() or source.joinpath(*path.parts).exists():
                    continue
                dest.parent.mkdir(parents=True,exist_ok=True)
                with z.open(item) as src,dest.open("xb") as dst:
                    shutil.copyfileobj(src,dst,CHUNK)
                if dest.stat().st_size!=item.file_size:raise ValueError("Truncated embedded asset")
                recovered.append(path.as_posix());total+=item.file_size
    return recovered


def prepare(source, output, report_path):
    with tempfile.TemporaryDirectory(prefix="openitg-embedded-") as directory:
        recovered=unpack_embedded(source,Path(directory))
        files=collect(source)
        for key,value in collect(Path(directory)).items():
            files.setdefault(key,value)
        return prepare_files(files,output,report_path,recovered)


def prepare_files(files, output, report_path, recovered):
    if not files:
        raise ValueError("No OpenITG assets found; select the extracted game-data root")
    report = {"repaired_music": [], "missing_music": [], "omitted_bytecode": [],
              "theme_fallbacks": [], "compiled_metrics_removed": 0,
              "recovered_embedded_assets": recovered, "invalid_audio": []}
    modified = {}
    excluded = set()
    for key, (name, p) in files.items():
        ext = p.suffix.lower()
        if ext == ".ogg":
            with p.open("rb") as f:header=f.read(4)
            if header!=b"OggS":
                # Misnamed ZIP/redirect files are not decodable audio. The
                # ZIP's real assets were recovered separately, if present.
                report["invalid_audio"].append(name)
                excluded.add(key)
            continue
        if ext not in TEXT:
            continue
        data = p.read_bytes()
        if key.startswith("themes/") and key.endswith("/metrics.ini"):
            try:
                data, n = clean_metrics(data)
                report["compiled_metrics_removed"] += n
            except ValueError:
                report["omitted_bytecode"].append(name)
                excluded.add(key)
                continue
            # All imported themes keep a complete compatible parent. Old
            # fallback2 is absent in OpenITG; the archive's default is renamed.
            data, n = re.subn(rb"(?im)^FallbackTheme\s*=\s*(?:fallback2?|default)\s*\r?$",
                              b"FallbackTheme=default", data, count=1)
            if n:
                report["theme_fallbacks"].append(name)
            # Avoid the legacy PC product-registration/memory card startup.
            if name.split("/")[1].casefold() == "itg1home":
                data = re.sub(rb"(?im)^InitialScreen\s*=.*$", b"InitialScreen=ScreenTitleMenu", data)
            modified[key] = data
        elif b"\x1bLua" in data or b"\x00" in data:
            # Binary actor scripts are platform-specific. Keep the original
            # archive intact; skip this override rather than run bytecode.
            report["omitted_bytecode"].append(name)
            excluded.add(key)
        elif ext == ".lua" and re.search(rb"\b(?:os\.(?:execute|remove|rename)|io\.(?:popen|open)|package\.loadlib|loadfile|dofile)\s*\(", data):
            report["omitted_bytecode"].append(name)
            excluded.add(key)
    # A missing default.xml in an actor directory can shadow its parent
    # theme. Omit the entire broken override directory in that case.
    disabled = [key.rsplit("/", 1)[0]+"/" for key in excluded
                if key.startswith("themes/") and key.endswith("/default.xml")]
    for key in files:
        if any(key.startswith(prefix) for prefix in disabled):
            excluded.add(key)
    local_music = {}
    for key, (name, p) in files.items():
        if key not in excluded and p.suffix.lower() in AUDIO and key.startswith("songs/"):
            local_music.setdefault(key.rsplit("/",1)[0], []).append(name)
    for key, (name, p) in files.items():
        if key in excluded or not key.startswith("songs/") or p.suffix.lower() != ".sm":
            continue
        data = p.read_bytes()
        match = re.search(rb"(?im)(#MUSIC\s*:\s*)([^;]*)(;)", data)
        if not match:
            report["missing_music"].append(name)
            continue
        ref = match.group(2).decode("utf-8", "replace").strip().replace("\\","/")
        folder = name.rsplit("/", 1)[0]
        absolute = posixpath.normpath(ref.lstrip("/"))
        relative = posixpath.normpath(posixpath.join(folder, ref))
        if any(k in files and k not in excluded for k in (absolute.casefold(),relative.casefold())):
            continue
        # The archive often calls the audio music.ogg while the old
        # chart references a named track. Do not guess if ambiguous.
        candidates = local_music.get(folder.casefold(), [])
        if len(candidates) != 1 and relative.casefold().rsplit("/",1)[0].startswith("songs/"):
            candidates = local_music.get(relative.casefold().rsplit("/",1)[0], [])
        if len(candidates) == 1:
            fixed = posixpath.relpath(candidates[0], folder)
            modified[key] = data[:match.start(2)] + fixed.encode("utf-8") + data[match.end(2):]
            report["repaired_music"].append(name)
        else:
            report["missing_music"].append(name)
    # Omit charts with genuinely missing audio from the playable pack;
    # originals remain in the untouched source directory.
    excluded.update(p.casefold() for p in report["missing_music"])

    output.parent.mkdir(parents=True, exist_ok=True)
    offsets, rows, dirs, counters = {}, [], set(), Counter()
    digest = hashlib.sha256(b"OpenITG private asset pack v1\0")
    previous = set()
    offset = 0
    # Write a private raw file, then prepend a bounded JSON index. Each
    # browser range maps to a File.slice without loading the complete pack.
    with tempfile.TemporaryFile(dir=output.parent) as dataout:
        for key,(name,p) in sorted(files.items(), key=lambda item:(item[0].startswith("songs/"),item[0])):
            if key in excluded:
                continue
            value=modified.get(key)
            size=len(value) if value is not None else p.stat().st_size
            if size > 2**31-1 or offset+size > MAX_SIZE:
                raise ValueError(f"Asset exceeds native range limits: {name}")
            h=hashlib.sha256()
            if value is not None:
                dataout.write(value);h.update(value)
            else:
                with p.open("rb") as f:
                    while block := f.read(CHUNK):
                        h.update(block);dataout.write(block)
            digest.update(name.encode("utf-8")+b"\0"+h.digest())
            offsets[name] = [offset, size]
            rows.append(["content", name, size, int.from_bytes(h.digest()[:4],"big")%2147483647])
            offset += size
            counters[name.split("/")[0]] += 1
            dirs.update(str(parent) for parent in PurePosixPath(name).parents if str(parent)!=".")
        rows.extend(["content", name, None, 0] for name in sorted(dirs))
        index={"version":digest.hexdigest()[:24], "chunkSize":CHUNK, "packSize":offset,
            "rows":sorted(rows,key=lambda row:row[1]), "files":offsets}
        raw=json.dumps(index,ensure_ascii=False,separators=(",",":")).encode()
        if len(raw)>8*CHUNK:
            raise ValueError("Private asset index too large")
        dataout.seek(0)
        with output.open("xb") as f:
            f.write(MAGIC);f.write(struct.pack("<I",len(raw)));f.write(raw)
            shutil.copyfileobj(dataout,f,CHUNK)
    report.update({"asset_count":len(offsets),"asset_counts":dict(counters),"payload_bytes":offset,
                   "version":index["version"],"skipped_incompatible":len(excluded)})
    report_path.write_text(json.dumps(report,ensure_ascii=False,indent=2))
    print(f"Prepared {len(offsets)} files ({offset:,} bytes), fixed {len(report['repaired_music'])} music references, "
          f"{len(report['missing_music'])} missing audio charts excluded, {len(excluded)} incompatible/absent overrides omitted.")


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("content",type=Path)
    parser.add_argument("output",type=Path)
    parser.add_argument("--report",type=Path)
    args=parser.parse_args()
    prepare(args.content,args.output,args.report or args.output.with_suffix(".report.json"))
