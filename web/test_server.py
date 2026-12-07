import base64
import http.client
import json
from pathlib import Path
import tempfile
import threading
import unittest
from serve import Server


class ServerTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.build = self.root / "build"
        self.content = self.root / "content"
        self.state = self.root / "state"
        self.build.mkdir()
        (self.content / "Songs" / "Test").mkdir(parents=True)
        (self.build / "openitg.html").write_bytes(b"<!doctype html><title>Test</title>")
        self.media = bytes(range(256)) * 1024
        (self.content / "Songs" / "Test" / "track.ogg").write_bytes(self.media)
        (self.content / "empty").touch()
        self.server = Server(self.build, self.content, self.state, 0)
        thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        thread.start()
        self.addCleanup(self.server.server_close)
        self.addCleanup(thread.join, 5)
        self.addCleanup(self.server.shutdown)

    def request(self, method, path, body=None, headers=None):
        conn = http.client.HTTPConnection("127.0.0.1", self.server.server_port, timeout=5)
        try:
            conn.request(method, path, body, headers or {})
            resp = conn.getresponse()
            return resp.status, dict(resp.getheaders()), resp.read()
        finally:
            conn.close()

    def test_ranges(self):
        path = "/content/Songs/Test/track.ogg"
        status, headers, body = self.request("HEAD", path)
        self.assertEqual((status, body), (200, b""))
        self.assertEqual(headers["Content-Length"], str(len(self.media)))
        self.assertEqual(headers["Accept-Ranges"], "bytes")
        for header, expected in (("bytes=4-20", self.media[4:21]),
                                 ("bytes=262140-", self.media[262140:]),
                                 ("bytes=-12", self.media[-12:]),
                                 ("bytes=262140-999999", self.media[262140:])):
            status, headers, data = self.request("GET", path, headers={"Range": header})
            self.assertEqual((status, data), (206, expected))
            self.assertEqual(int(headers["Content-Length"]), len(expected))
        for header in ("bytes=999999-", "bytes=9-1", "bytes=-0", "bytes=0-1,4-5"):
            self.assertEqual(self.request("GET", path, headers={"Range": header})[0], 416)
        self.assertEqual(self.request("GET", "/content/empty")[2], b"")
        self.assertEqual(self.request("GET", "/content/empty", headers={"Range": "bytes=0-"})[0], 416)

    def test_keepalive_ranges(self):
        conn = http.client.HTTPConnection("127.0.0.1", self.server.server_port, timeout=5)
        try:
            for start in range(0, 256, 8):
                conn.request("GET", "/content/Songs/Test/track.ogg",
                             headers={"Range": f"bytes={start}-{start+7}"})
                response = conn.getresponse()
                self.assertEqual((response.status, response.read()), (206, self.media[start:start+8]))
                if start == 0:
                    sock = conn.sock
                self.assertIs(conn.sock, sock)
        finally:
            conn.close()

    def test_encoded_binary_ranges(self):
        # BOMs and arbitrary binary bytes must survive synchronous text XHR.
        payload = b"\xef\xbb\xbf" + bytes(range(256)) * 1025
        (self.content / "binary").write_bytes(payload)
        path = "/content/binary?encoding=base64"
        for start, end in ((0, 262143), (262144, len(payload) - 1)):
            status, headers, body = self.request("GET", path, headers={"Range": f"bytes={start}-{end}"})
            self.assertEqual(status, 200)
            self.assertEqual(headers["X-OpenITG-Content-Range"], f"bytes {start}-{end}/{len(payload)}")
            self.assertEqual(base64.b64decode(body, validate=True), payload[start:end+1])
        self.assertEqual(self.request("GET", path)[0], 400)
        self.assertEqual(self.request("GET", path, headers={"Range": "bytes=0-262144"})[0], 413)
        self.assertEqual(self.request("GET", path, headers={"Range": "bytes=999999-"})[0], 416)
        self.assertEqual(self.request("GET", "/openitg.html?encoding=base64", headers={"Range": "bytes=0-1"})[0], 400)
        self.assertEqual(self.request("PUT", "/state/binary", payload)[0], 204)
        status, headers, body = self.request("GET", "/state/binary?encoding=base64", headers={"Range": "bytes=0-10"})
        self.assertEqual((status, base64.b64decode(body, validate=True)), (200, payload[:11]))

    def test_manifest_and_persistence(self):
        path = "/state/Save/Profiles/P1/Stats.xml"
        payload = b"<Stats/>"
        self.assertEqual(self.request("PUT", path, payload)[0], 204)
        self.assertEqual(self.request("GET", path)[2], payload)
        self.assertEqual((self.state / "Save/Profiles/P1/Stats.xml").read_bytes(), payload)
        status, headers, body = self.request("GET", "/api/manifest")
        self.assertEqual(status, 200)
        rows = json.loads(body)
        self.assertTrue(any(row[:3] == ["content", "Songs/Test/track.ogg", len(self.media)] for row in rows))
        self.assertTrue(any(row[:3] == ["state", "Save/Profiles/P1/Stats.xml", len(payload)] for row in rows))
        moved = "/state/Save/Profiles/P1/LastGood/Stats.xml"
        move = json.dumps({"from": path[len("/state/"):], "to": moved[len("/state/"):]})
        self.assertEqual(self.request("POST", "/api/move", move)[0], 204)
        self.assertEqual(self.request("GET", moved)[2], payload)
        self.assertEqual(self.request("GET", path)[0], 404)
        self.assertEqual(self.request("DELETE", moved)[0], 204)
        self.assertEqual(self.request("DELETE", "/state/Save/Profiles/P1/LastGood")[0], 204)
        self.assertEqual(self.request("DELETE", path)[0], 204)
        self.assertEqual(self.request("GET", path)[0], 404)
        self.assertEqual(self.request("PUT", "/content/empty", b"bad")[0], 405)
        self.assertEqual((self.content / "empty").read_bytes(), b"")

    def test_origin_and_paths(self):
        status, headers, _ = self.request("GET", "/")
        self.assertEqual(status, 200)
        self.assertEqual(headers["Cross-Origin-Opener-Policy"], "same-origin")
        self.assertEqual(headers["Cross-Origin-Embedder-Policy"], "require-corp")
        self.assertEqual(self.request("GET", "/content/%2e%2e/build/openitg.html")[0], 400)
        self.assertEqual(self.request("PUT", "/state/../content/empty", b"bad")[0], 400)
        self.assertEqual(self.request("GET", "/", headers={"Host": "evil.example"})[0], 403)
        self.assertEqual(self.request("PUT", "/state/test", b"bad", {"Origin": "http://evil.example"})[0], 403)
        self.assertEqual(self.request("GET", "/", headers={"Sec-Fetch-Site": "cross-site"})[0], 403)


if __name__ == "__main__":
    unittest.main()
