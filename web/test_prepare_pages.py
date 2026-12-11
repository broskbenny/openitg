"""Check repository-song import and packed manifest integrity."""
import json
from pathlib import Path
import tempfile
import unittest

from prepare_pages import merge_songs, pack, CHUNK_SIZE, strip_wasm_debug, package_engine, publish
import hashlib


class TestPagesSongs(unittest.TestCase):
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
            self.assertEqual(index["version"], hashlib.sha256(expected).hexdigest())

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
