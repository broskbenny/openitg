"""Loopback-only HTTP service for OpenITG browser builds (Python 3.9+)."""
import argparse
import base64
import json
import mimetypes
import os
import re
import tempfile
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import unquote, urlsplit

CHUNK = 64 * 1024
MAX_ENCODED_RANGE = 256 * 1024
MAX_STATE = 32 * 1024 * 1024
RANGE = re.compile(r"bytes=(\d*)-(\d*)\Z")
mimetypes.add_type("application/wasm", ".wasm")
mimetypes.add_type("text/javascript", ".js")


def safe_path(root, relative):
    parts = relative.split("/")
    if any(p in ("", ".", "..") or "\\" in p or ":" in p or "\0" in p for p in parts):
        raise ValueError("Invalid path")
    path = root.joinpath(*parts).resolve()
    path.relative_to(root)
    return path


def byte_range(header, size):
    if not header:
        return 0, size - 1, False
    match = RANGE.fullmatch(header)
    if not match or size == 0:
        raise ValueError("Invalid range")
    first, last = match.groups()
    if not first:
        count = int(last or 0)
        if count <= 0:
            raise ValueError("Invalid suffix")
        return max(0, size - count), size - 1, True
    start = int(first)
    end = min(int(last), size - 1) if last else size - 1
    if start >= size or end < start:
        raise ValueError("Unsatisfiable range")
    return start, end, True


class Server(ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self, build, content, state, port=8000):
        self.build, self.content, self.state = (Path(p).resolve() for p in (build, content, state))
        self.state.mkdir(parents=True, exist_ok=True)
        if not self.build.is_dir() or not self.content.is_dir():
            raise ValueError("Build and content roots must be directories")
        if any(self.state == root or self.state in root.parents or root in self.state.parents
               for root in (self.content, self.build)):
            raise ValueError("State root must be separate from build and content roots")
        super().__init__(("127.0.0.1", port), Handler)


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    # Range headers and small payloads are written separately. Nagle plus
    # delayed ACKs otherwise adds about 40 ms per keep-alive read on loopback.
    disable_nagle_algorithm = True

    def end_headers(self):
        # SharedArrayBuffer/pthreads require cross-origin isolation.
        self.send_header("Cross-Origin-Opener-Policy", "same-origin")
        self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
        self.send_header("Cross-Origin-Resource-Policy", "same-origin")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Cache-Control", "no-store")
        super().end_headers()

    def allowed(self):
        port = self.server.server_port
        hosts = {f"127.0.0.1:{port}", f"localhost:{port}"}
        host = self.headers.get("Host", "")
        origin = self.headers.get("Origin")
        return (host in hosts and (origin is None or origin == "http://" + host)
                and self.headers.get("Sec-Fetch-Site") != "cross-site")

    def error(self, code, message):
        self.close_connection = True
        self.send_error(code, message)

    def empty(self, status):
        self.send_response(status)
        self.send_header("Content-Length", "0")
        self.end_headers()

    def route(self):
        path = unquote(urlsplit(self.path).path, errors="strict")
        if path.startswith("/content/"):
            return self.server.content, path[len("/content/"):]
        if path.startswith("/state/"):
            return self.server.state, path[len("/state/"):]
        return self.server.build, path.lstrip("/") or "openitg.html"

    def do_HEAD(self):
        self.serve(False)

    def do_GET(self):
        self.serve(True)

    def serve(self, body):
        if not self.allowed():
            return self.error(403, "Loopback same-origin requests only")
        try:
            if urlsplit(self.path).path == "/api/manifest":
                entries = []
                for name, root in (("content", self.server.content), ("state", self.server.state)):
                    for parent, dirs, files in os.walk(root, followlinks=False):
                        dirs[:] = sorted(d for d in dirs if not (Path(parent) / d).is_symlink()
                                         and (Path(parent) / d).resolve() != self.server.state)
                        for d in dirs:
                            entries.append([name, (Path(parent) / d).relative_to(root).as_posix(), None, 0])
                        for f in sorted(files):
                            p = Path(parent) / f
                            if p.is_symlink() or not p.is_file():
                                continue
                            stat = p.stat()
                            entries.append([name, p.relative_to(root).as_posix(), stat.st_size, stat.st_mtime_ns // 1000000])
                data = json.dumps(entries, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "application/json; charset=utf-8")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                if body:
                    self.wfile.write(data)
                return
            root, relative = self.route()
            path = safe_path(root, relative)
            if not path.is_file():
                return self.error(404, "File not found")
            with path.open("rb") as file:
                size = os.fstat(file.fileno()).st_size
                try:
                    start, end, partial = byte_range(self.headers.get("Range"), size)
                except ValueError:
                    self.send_response(416)
                    self.send_header("Content-Range", f"bytes */{size}")
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                remaining = end - start + 1
                # Synchronous main-thread XHR cannot request an arraybuffer.
                # An ASCII representation is needed when a raw range starts
                # with a BOM. Keep standard binary HTTP ranges unchanged.
                if urlsplit(self.path).query == "encoding=base64":
                    if root not in (self.server.content, self.server.state) or not partial:
                        return self.error(400, "Encoded reads require a content or state range")
                    if remaining > MAX_ENCODED_RANGE:
                        return self.error(413, "Encoded range too large")
                    file.seek(start)
                    raw = file.read(remaining)
                    if len(raw) != remaining:
                        return self.error(409, "File changed during encoded read")
                    encoded = base64.b64encode(raw)
                    self.send_response(200)
                    self.send_header("Content-Type", "text/plain; charset=US-ASCII")
                    self.send_header("Content-Length", str(len(encoded)))
                    self.send_header("X-OpenITG-Content-Range", f"bytes {start}-{end}/{size}")
                    self.end_headers()
                    if body:
                        self.wfile.write(encoded)
                    return
                self.send_response(206 if partial else 200)
                self.send_header("Content-Type", mimetypes.guess_type(path.name)[0] or "application/octet-stream")
                self.send_header("Accept-Ranges", "bytes")
                self.send_header("Content-Length", str(remaining))
                if partial:
                    self.send_header("Content-Range", f"bytes {start}-{end}/{size}")
                self.end_headers()
                if body:
                    file.seek(start)
                    while remaining:
                        chunk = file.read(min(remaining, CHUNK))
                        if not chunk:
                            self.close_connection = True
                            break
                        self.wfile.write(chunk)
                        remaining -= len(chunk)
        except (BrokenPipeError, ConnectionResetError):
            self.close_connection = True
        except (ValueError, UnicodeError):
            self.error(400, "Invalid path")
        except OSError:
            self.error(500, "File access failed")

    def do_PUT(self):
        if not self.allowed():
            return self.error(403, "Loopback same-origin requests only")
        if not urlsplit(self.path).path.startswith("/state/"):
            return self.error(405, "Only state files can be written")
        tmp = None
        try:
            root, relative = self.route()
            path = safe_path(root, relative)
            length = int(self.headers.get("Content-Length", "-1"))
            if not 0 <= length <= MAX_STATE or self.headers.get("Transfer-Encoding"):
                return self.error(413, "Invalid state file length")
            path.parent.mkdir(parents=True, exist_ok=True)
            with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as file:
                tmp = Path(file.name)
                while length:
                    chunk = self.rfile.read(min(length, CHUNK))
                    if not chunk:
                        return self.error(400, "Incomplete request")
                    file.write(chunk)
                    length -= len(chunk)
                file.flush()
                os.fsync(file.fileno())
            os.replace(tmp, path)
            self.empty(204)
        except (ValueError, UnicodeError):
            self.error(400, "Invalid path or length")
        except OSError:
            self.error(500, "State write failed")
        finally:
            if tmp is not None:
                tmp.unlink(missing_ok=True)

    def do_POST(self):
        if not self.allowed():
            return self.error(403, "Loopback same-origin requests only")
        if urlsplit(self.path).path != "/api/move":
            return self.error(404, "Unknown operation")
        try:
            length = int(self.headers.get("Content-Length", "-1"))
            if not 0 < length <= 65536 or self.headers.get("Transfer-Encoding"):
                return self.error(413, "Invalid move request length")
            data = json.loads(self.rfile.read(length))
            if not isinstance(data, dict) or not all(isinstance(data.get(k), str) for k in ("from", "to")):
                return self.error(400, "Move requires from and to state paths")
            source = safe_path(self.server.state, data["from"])
            dest = safe_path(self.server.state, data["to"])
            if not source.exists():
                return self.error(404, "State file not found")
            dest.parent.mkdir(parents=True, exist_ok=True)
            os.replace(source, dest)
            self.empty(204)
        except (ValueError, UnicodeError):
            self.error(400, "Invalid move request")
        except OSError:
            self.error(409, "State move failed")

    def do_DELETE(self):
        if not self.allowed():
            return self.error(403, "Loopback same-origin requests only")
        if not urlsplit(self.path).path.startswith("/state/"):
            return self.error(405, "Only state files can be removed")
        try:
            root, relative = self.route()
            path = safe_path(root, relative)
            if path.is_dir():
                path.rmdir()  # Never recursively delete an entire profile tree.
            else:
                path.unlink(missing_ok=True)
            self.empty(204)
        except (ValueError, UnicodeError):
            self.error(400, "Invalid path")
        except OSError:
            self.error(500, "State removal failed")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, help="Directory containing openitg.html/js/wasm")
    parser.add_argument("--content", required=True, help="Existing OpenITG data directory")
    parser.add_argument("--state", required=True, help="Separate writable profile/settings directory")
    parser.add_argument("--port", default=8000, type=int)
    args = parser.parse_args()
    with Server(args.build, args.content, args.state, args.port) as server:
        print(f"Open http://127.0.0.1:{server.server_port}/ in Chrome", flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
