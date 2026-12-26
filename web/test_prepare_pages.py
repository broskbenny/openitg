"""Check repository-song import and packed manifest integrity."""
import json
from pathlib import Path
import tempfile
import unittest

from prepare_pages import (merge_songs, pack, CHUNK_SIZE, strip_wasm_debug,
                           package_engine, publish, native_cache_path, repack_native_cache,
                           write_startup_plan, validate_native_cache_index, remap_screen_ranges, adapt_imported_themes, write_catalog_folder_index, write_browser_catalog)
import hashlib
import gzip


class TestPagesSongs(unittest.TestCase):
    def test_imported_theme_compatibility_keeps_originals(self):
        with tempfile.TemporaryDirectory() as root:
            content = Path(root)
            legacy = content / "Themes" / "itg2-legacy"
            header = legacy / "Graphics" / "ScreenWithMenuElements header.xml"
            header.parent.mkdir(parents=True)
            header.write_text("original actor")
            color = legacy / "Scripts" / "Colors.lua"
            color.parent.mkdir()
            color.write_text("original palette")
            ps2 = content / "Themes" / "itg2ps2"
            ps2.mkdir()
            (ps2 / "metrics.ini").write_bytes(b"[Global]\nFallbackTheme=home\n[ScreenTitleMenu]\r\nPerChoiceScrollElement=0\r\n[ScreenEvaluationStage]\nHiddenNativeScores=1\n[Other]\nSetting=1\n")
            points = ps2 / "BGAnimations/_shared background normal/points-blue.xml"
            points.parent.mkdir(parents=True)
            original_points = (b'<ActorFrame><children><Layer Type="ActorFrame" '
                               b'InitCommand="%function(self) local child = self:GetChild(\'1\') '
                               b'local roty = child:GetRotationY() if roty < 110 then child:visible(1) '
                               b'else child:visible(0) end end"><children><Layer Name="1" '
                               b'OnCommand="rotationy,45;spin"/></children></Layer></children></ActorFrame>')
            points.write_bytes(original_points)
            home = content / "Themes" / "itg1home"
            background = home / "BGAnimations" / "_shared background base.png"
            background.parent.mkdir(parents=True)
            background.write_bytes(b"original image")
            (home / "metrics.ini").write_text("original metrics")
            adapt_imported_themes(content)
            archive = content / "LegacyThemeData"
            self.assertFalse(header.exists())
            self.assertEqual((archive / "itg2-legacy" / "Graphics" / header.name).read_text(), "original actor")
            self.assertEqual((archive / "itg2-legacy" / "Scripts/Colors.lua").read_text(), "original palette")
            self.assertIn("return value", color.read_text())
            import xml.etree.ElementTree as ET
            self.assertEqual((archive / "itg2ps2" / points.relative_to(ps2)).read_bytes(), original_points)
            actor = ET.fromstring(points.read_bytes()).find("./children/Layer")
            self.assertNotIn("InitCommand", actor.attrib)
            self.assertIn("SetUpdateFunction", actor.attrib["OnCommand"])
            self.assertIn("child:getrotation()", actor.attrib["OnCommand"])
            self.assertEqual(actor.find("./children/Layer").attrib["OnCommand"], "rotationy,45;spin")
            self.assertNotIn("PerChoiceScrollElement", (ps2 / "metrics.ini").read_text())
            self.assertNotIn("HiddenNativeScores", (ps2 / "metrics.ini").read_text())
            self.assertIn("Setting=1", (ps2 / "metrics.ini").read_text())
            self.assertIn("PerChoiceScrollElement", (archive / "itg2ps2/metrics.ini").read_text())
            self.assertEqual((archive / "itg1home/metrics.ini").read_text(), "original metrics")
            self.assertIn("FallbackTheme=home", (home / "metrics.ini").read_text())
            self.assertEqual((home / "BGAnimations/_itg1 blue grid.png").read_bytes(), b"original image")
            self.assertIn("_itg1 blue grid.png", (home / "BGAnimations/ScreenTitleMenu background.xml").read_text())

    def test_native_rejected_folder_index_is_exact(self):
        with tempfile.TemporaryDirectory() as root:
            content = Path(root) / "content"
            for name in ("Song with audio", "Chart only"):
                (content / "Songs" / "Group" / name).mkdir(parents=True)
            out = Path(root) / "pack"
            out.mkdir()
            pack(content, out)
            decisions = {"Songs/Group/Song with audio": True, "Songs/Group/Chart only": False}
            write_catalog_folder_index(out, decisions)
            manifest = json.loads((out / "demo-manifest.json").read_text())
            self.assertEqual(manifest["catalogRejectedSongFolders"], ["Songs/Group/Chart only"])
            with self.assertRaises(RuntimeError):
                write_catalog_folder_index(out, {"Songs/Group/Chart only": False})

    def test_metadata_catalog_bound_to_exact_native_cache(self):
        with tempfile.TemporaryDirectory() as root:
            content = Path(root) / "content"
            folder = "Songs/Group/Track"
            (content / folder).mkdir(parents=True)
            cache = content / "Cache/Songs/123"
            cache.parent.mkdir(parents=True)
            cache.write_bytes(b"fixture")
            out = Path(root) / "pack"
            out.mkdir()
            pack(content, out)
            record = ["//" + folder + "/", "Group", "", False, "Cache/Songs/123",
                      "#HASMUSIC:1;\n#CACHENOTE:dance-single::Easy:3:0,0,0,0,0:123;"]
            write_browser_catalog(out, [record], {folder: True})
            manifest = json.loads((out / "demo-manifest.json").read_text())
            self.assertEqual(manifest["catalogIndex"]["packVersion"], manifest["version"])
            self.assertEqual(manifest["catalogIndex"]["records"], [record])
            bad = record[:]
            bad[5] += "\n#NOTES:fixture;"
            with self.assertRaises(RuntimeError):
                write_browser_catalog(out, [bad], {folder: True})

    def test_native_paths_and_same_size_updates(self):
        with tempfile.TemporaryDirectory() as root:
            root = Path(root)
            source = root / "Songs"
            song = source / "My Pack" / "My Song \u00c5"
            song.mkdir(parents=True)
            (source / ".gitkeep").touch()
            chart = song / "My Song.sm"
            chart.write_bytes(b"#TITLE:First;\n#MUSIC:music.ogg;")
            media = bytes(range(256)) * (CHUNK_SIZE // 256 + 20)
            (song / "music.ogg").write_bytes(media)
            first = root / "first"
            merge_songs(source, first / "Songs")
            out = root / "pack1"
            out.mkdir()
            pack(first, out)
            m = json.loads((out / "demo-manifest.json").read_text(encoding="utf-8"))
            path = "Songs/My Pack/My Song \u00c5/music.ogg"
            self.assertNotIn("Songs/.gitkeep", m["files"])
            offset, length = m["files"][path]
            chunks = out / "packs" / m["version"]
            packed = b"".join((chunks / f"{i}.bin").read_bytes()[1:]
                              for i in range(len(list(chunks.glob("*.bin")))))
            self.assertEqual(packed[offset:offset+length], media)
            self.assertTrue(all(p.read_bytes()[0] == 1 for p in chunks.glob("*.bin")))
            chart.write_bytes(b"#TITLE:Other;\n#MUSIC:music.ogg;")
            second = root / "second"
            merge_songs(source, second / "Songs")
            out2 = root / "pack2"
            out2.mkdir()
            pack(second, out2)
            n = json.loads((out2 / "demo-manifest.json").read_text(encoding="utf-8"))
            chart_path = "Songs/My Pack/My Song \u00c5/My Song.sm"
            old, new = ({r[1]: r for r in p["rows"]}[chart_path] for p in (m, n))
            self.assertEqual(old[2], new[2])
            self.assertNotEqual(old[3], new[3])
            self.assertNotEqual(m["version"], n["version"])

    def test_native_cache_repack_keeps_song_hashes_and_excludes_state(self):
        for name in ("Cache/index.cache", "Cache/banners.cache", "Cache/Songs/123", "Cache/Banners/456", "Cache/Courses/123"):
            self.assertTrue(native_cache_path(name))
        for name in ("Data/Preferences.ini", "Save/Profiles/00000000/Stats.xml",
                     "Cache/Songs/../index.cache", "Cache/Songs/12/3",
                     "Cache/Songs/123.txt"):
            self.assertFalse(native_cache_path(name))
        with tempfile.TemporaryDirectory() as root:
            root = Path(root)
            content, site = root / "content", root / "site"
            song = content / "Songs" / "Pack" / "Song"
            song.mkdir(parents=True)
            (song / "chart.sm").write_bytes(b"#TITLE:Unchanged;")
            course = content / "Courses" / "Example.crs"
            course.parent.mkdir()
            course.write_bytes(b"#COURSE:Original;")
            site.mkdir()
            pack(content, site)
            manifest_path = site / "demo-manifest.json"
            before = json.loads(manifest_path.read_text())
            cache = content / "Cache" / "Songs"
            cache.mkdir(parents=True)
            (cache / "123").write_bytes(b"native cache data")
            (cache.parent / "index.cache").write_text(
                "[Cache]\nCacheVersion=144\n/Songs/Pack/Song/=123\n/Courses/Example.crs=456\n")
            repack_native_cache(content, site)
            after = json.loads(manifest_path.read_text())
            self.assertNotEqual(before["version"], after["version"])
            self.assertEqual([r for r in before["rows"] if r[1].startswith("Songs/")],
                             [r for r in after["rows"] if r[1].startswith("Songs/")])
            self.assertFalse((site / "packs" / before["version"]).exists())
            self.assertIn("Cache/Songs/123", after["files"])
            self.assertIn("Cache/index.cache", after["files"])
            self.assertEqual([r for r in before["rows"] if r[1].startswith("Courses/")],
                             [r for r in after["rows"] if r[1].startswith("Courses/")])
            course.write_bytes(b"#COURSE:Modified;")
            with self.assertRaisesRegex(RuntimeError, "Original content hashes changed"):
                repack_native_cache(content, site)

    def test_native_cache_index_comment_regression(self):
        # The actual failed fixture produced this cache filename from the
        # root-mounted "//Songs/..." path. Its index key was an INI comment.
        prefix = b"[Cache]\nCacheVersion=144\n"
        with self.assertRaisesRegex(ValueError, "unreadable"):
            validate_native_cache_index(prefix + b"//Songs/Browser Verification/Clock Test/=123\n")
        self.assertEqual(validate_native_cache_index(
            prefix + b"/Songs/Browser Verification/Clock Test/=4294967295\n"),
            {"/Songs/Browser Verification/Clock Test/"})
        for entry in (b"", b"/Songs/Pack/Song/=0\n",
                      b"/Songs/Pack/Song/=4294967296\n",
                      b"/Songs/Pack/Song/=123\n/Songs/Pack/Song/=456\n"):
            with self.assertRaises(ValueError):
                validate_native_cache_index(prefix + entry)

    def test_core_pack_never_contains_song_payload_and_trace_is_bounded(self):
        with tempfile.TemporaryDirectory() as root:
            root = Path(root)
            content, site = root / "content", root / "site"
            expected = {
                "Data/Static.ini": b"prefs",
                "Themes/home/title.png": b"graphics" * 100,
                "Cache/Songs/123": b"native chart cache",
                "Songs/Pack/Song/music.ogg": b"\x7f" * (CHUNK_SIZE * 2 + 19),
                "Songs/Pack/Song/chart.sm": b"chart",
            }
            for name, data in expected.items():
                target = content / name
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(data)
            site.mkdir()
            pack(content, site)
            path = site / "demo-manifest.json"
            m = json.loads(path.read_text())
            boundary = m["songDataOffset"]
            self.assertEqual(boundary, CHUNK_SIZE)
            self.assertEqual(boundary % CHUNK_SIZE, 0)
            folder = site / "packs" / m["version"]
            raw = b"".join((folder / f"{i}.bin").read_bytes()[1:]
                           for i in range(len(list(folder.glob("*.bin")))))
            self.assertEqual(len(raw), m["packSize"])
            for name, data in expected.items():
                offset, size = m["files"][name]
                self.assertEqual(raw[offset:offset+size], data)
                if name.startswith("Songs/"):
                    self.assertGreaterEqual(offset, boundary)
                else:
                    self.assertLessEqual(offset+size, boundary)
            self.assertNotIn(b"\x7f", raw[:boundary])
            write_startup_plan(site, [0], {"1:group:song":[1],"4:course":[]})
            manifest = json.loads(path.read_text())
            self.assertEqual(manifest["startupChunks"], [0])
            self.assertEqual(manifest["libraryTasks"], {"1:group:song":[1],"4:course":[]})
            with self.assertRaises(ValueError):
                write_startup_plan(site, [0], {"bad":[999]})
            # A plan can exceed the old 12-chunk cap while remaining
            # within the existing 24-chunk LRU. Test independently of the
            # small synthetic pack's actual chunk count.
            large = json.loads(path.read_text())
            large["packSize"] = 25 * CHUNK_SIZE
            path.write_text(json.dumps(large))
            write_startup_plan(site, list(range(24)))
            self.assertEqual(json.loads(path.read_text())["startupChunks"], list(range(24)))
            for bad in ([], [0, 0], [-1], [99], [True], ["0"], list(range(25))):
                with self.assertRaises(ValueError):
                    write_startup_plan(site, bad)

    def test_sparse_high_offset_pack_and_repack(self):
        with tempfile.TemporaryDirectory() as root:
            root = Path(root)
            content, site = root / "content", root / "site"
            (content / "Data").mkdir(parents=True)
            (content / "Data" / "core.ini").write_bytes(b"core")
            song = content / "Songs" / "Pack" / "Track"
            song.mkdir(parents=True)
            payload = bytes(range(256)) * (CHUNK_SIZE // 256 + 5)
            (song / "audio.wav").write_bytes(payload)
            site.mkdir()
            high = 2**31 + CHUNK_SIZE
            pack(content, site, song_data_floor=high)
            manifest = json.loads((site / "demo-manifest.json").read_text())
            offset, length = manifest["files"]["Songs/Pack/Track/audio.wav"]
            self.assertEqual((offset, length), (high, len(payload)))
            folder = site / "packs" / manifest["version"]
            self.assertEqual(sorted(int(x.stem) for x in folder.glob("*.bin")), [0,high//CHUNK_SIZE,high//CHUNK_SIZE+1])
            self.assertEqual(b"".join((folder / f"{i}.bin").read_bytes()[1:] for i in
                             (high//CHUNK_SIZE,high//CHUNK_SIZE+1)), payload)
            write_startup_plan(site, [0,high//CHUNK_SIZE])
            (content / "Cache").mkdir()
            (content / "Cache" / "index.cache").write_text("[Cache]\nCacheVersion=144\n/Songs/Pack/Track/=123\n")
            repack_native_cache(content, site, song_data_floor=high)
            after = json.loads((site / "demo-manifest.json").read_text())
            self.assertEqual(after["files"]["Songs/Pack/Track/audio.wav"], [high,len(payload)])
            self.assertFalse(folder.exists())

    def test_screen_ranges_remap_to_changed_pack_offsets(self):
        trace = {"ScreenGameplay": [["Themes/home/asset.png", 4, 8]]}
        first = {"files": {"Themes/home/asset.png": [CHUNK_SIZE-8, 24]}}
        second = {"files": {"Themes/home/asset.png": [2*CHUNK_SIZE+20, 24]}}
        self.assertEqual(remap_screen_ranges(first, trace), {"ScreenGameplay": [0, 1]})
        self.assertEqual(remap_screen_ranges(second, trace), {"ScreenGameplay": [2]})
        for row in (["Themes/home/asset.png", 20, 8], ["Songs/Pack/Song/music.ogg", 0, 1],
                    ["Themes/home/missing.png", 0, 1]):
            with self.assertRaises(ValueError):
                remap_screen_ranges(first, {"ScreenGameplay":[row]})

    def test_engine_debug_stripping_and_chunk_integrity(self):
        def custom(name, data):
            payload = bytes([len(name)]) + name + data
            return b"\0" + bytes([len(payload)]) + payload
        header = b"\0asm\x01\0\0\0"
        kept = custom(b"name", b"names")
        debug = custom(b".debug_info", b"DWARF")
        executable = b"\x01\x01\0"
        original = header + debug + kept + executable
        expected = header + kept + executable
        self.assertEqual(strip_wasm_debug(original), expected)
        with self.assertRaises(ValueError):
            strip_wasm_debug(original + b"\x01\x7f")
        with tempfile.TemporaryDirectory() as root:
            root = Path(root)
            (root / "openitg.wasm").write_bytes(original)
            package_engine(root, root / "site")
            index = json.loads((root / "site" / "engine-manifest.json").read_text())
            part = index["parts"][0]
            chunk = root / "site" / "engine" / index["version"] / "0.bin"
            self.assertEqual(chunk.read_bytes(), expected)
            self.assertEqual(part["size"], len(expected))
            self.assertEqual(part["sha256"], hashlib.sha256(expected).hexdigest())
            self.assertEqual(part["encoding"], "raw")
            self.assertEqual(part["wireSize"], len(expected))
            self.assertEqual(index["transferSize"], len(expected))
            self.assertEqual(index["version"], hashlib.sha256(expected).hexdigest())

    def test_lossless_engine_wire_compression(self):
        # A large valid custom section is compressible but must survive
        # exactly, including all raw executable checksums.
        def leb(n):
            out = bytearray()
            while n >= 128:
                out.append((n & 127) | 128)
                n >>= 7
            out.append(n)
            return bytes(out)
        name = b"preserved"
        payload = leb(len(name)) + name + b"A" * (CHUNK_SIZE + 100)
        raw = b"\x00asm\x01\x00\x00\x00" + b"\x00" + leb(len(payload)) + payload
        with tempfile.TemporaryDirectory() as root:
            root = Path(root)
            (root / "openitg.wasm").write_bytes(raw)
            package_engine(root, root / "site")
            index = json.loads((root / "site" / "engine-manifest.json").read_text())
            rebuilt = bytearray()
            for i, part in enumerate(index["parts"]):
                suffix = ".gz.bin" if part["encoding"] == "gzip" else ".bin"
                wire = (root / "site" / "engine" / index["version"] / f"{i}{suffix}").read_bytes()
                self.assertEqual(len(wire), part["wireSize"])
                self.assertEqual(hashlib.sha256(wire).hexdigest(), part["wireSha256"])
                data = gzip.decompress(wire) if part["encoding"] == "gzip" else wire
                self.assertEqual(len(data), part["size"])
                self.assertEqual(hashlib.sha256(data).hexdigest(), part["sha256"])
                rebuilt.extend(data)
            self.assertEqual(bytes(rebuilt), raw)
            self.assertEqual(index["version"], hashlib.sha256(raw).hexdigest())
            self.assertLess(index["transferSize"], len(raw)//10)

    def test_single_application_entrypoint(self):
        with tempfile.TemporaryDirectory() as root:
            root = Path(root)
            build, content = root / "build", root / "content"
            build.mkdir()
            content.mkdir()
            (build / "openitg.html").write_text('<canvas id="canvas"></canvas><script async type="text/javascript" src="openitg.js"></script>')
            (build / "openitg.js").write_text("")
            (build / "openitg.wasm").write_bytes(b"\0asm\x01\0\0\0")
            publish(build, content, root / "site")
            a = (root / "site" / "index.html").read_bytes()
            self.assertEqual(a, (root / "site" / "openitg.html").read_bytes())
            self.assertIn(b'pages-runtime.js', a)
            self.assertNotIn(b'location.replace', a)

    def test_no_overwriting_reserved_song(self):
        with tempfile.TemporaryDirectory() as root:
            root = Path(root)
            for name in ("source", "target"):
                folder = root / name / "Pack" / "Song"
                folder.mkdir(parents=True)
                (folder / "test.sm").write_text(name)
            with self.assertRaisesRegex(ValueError, "already exists"):
                merge_songs(root / "source", root / "target")


if __name__ == "__main__":
    unittest.main()
