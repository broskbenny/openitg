/* Static-host browser filesystem for the public OpenITG demo.
 * The original engine uses the same range API as the loopback server.
 * Public assets are immutable packed chunks; writable files live in IndexedDB.
 */
"use strict";
const base = new URL(self.registration.scope);
const MAX_RANGE = 256 * 1024, MAX_STATE = 32 * 1024 * 1024;
const chunks = new Map(), MAX_CHUNKS = 24;
let manifestPromise, dbPromise;
self.addEventListener("install", e => e.waitUntil(self.skipWaiting()));
self.addEventListener("activate", e => e.waitUntil(self.clients.claim()));

function response(body, status = 200, headers = {}) {
    const h = new Headers(headers);
    h.set("Cross-Origin-Opener-Policy", "same-origin");
    h.set("Cross-Origin-Embedder-Policy", "require-corp");
    h.set("Cross-Origin-Resource-Policy", "same-origin");
    h.set("X-Content-Type-Options", "nosniff");
    h.set("Cache-Control", "no-store");
    return new Response(body, {status, headers: h});
}
function safePath(path) {
    if (!path || path.split("/").some(p => !p || p === "." || p === ".." ||
        p.includes("\\") || p.includes(":") || p.includes("\0")))
        throw new TypeError("Invalid path");
    return path;
}
function database() {
    if (!dbPromise) dbPromise = new Promise((resolve, reject) => {
        const open = indexedDB.open("openitg-pages:" + base.pathname, 1);
        open.onupgradeneeded = () => open.result.createObjectStore("files", {keyPath:"path"});
        open.onsuccess = () => resolve(open.result);
        open.onerror = () => { dbPromise = undefined; reject(open.error); };
    });
    return dbPromise;
}
async function requestDB(method, ...args) {
    const db = await database();
    return new Promise((resolve, reject) => {
        const tx = db.transaction("files", "readonly"), req = tx.objectStore("files")[method](...args);
        req.onsuccess = () => resolve(req.result);
        req.onerror = () => reject(req.error);
    });
}
async function mutate(fn) {
    const db = await database();
    return new Promise((resolve, reject) => {
        const tx = db.transaction("files", "readwrite");
        let code = 204;
        tx.oncomplete = () => resolve(code);
        tx.onabort = tx.onerror = () => reject(tx.error || Error("State transaction failed"));
        fn(tx.objectStore("files"), status => { code = status; });
    });
}
function manifest(refresh = false) {
    if (refresh) manifestPromise = undefined;
    if (!manifestPromise) manifestPromise = fetch(new URL("demo-manifest.json", base), {cache:"no-cache"})
        .then(r => { if (!r.ok) throw Error("Demo manifest unavailable"); return r.json(); })
        .then(m=>{
            if(m.chunkSize!==1048576||!/^[a-f0-9]{24}$/.test(m.version))throw Error("Unsupported static content index");
            const size=Object.values(m.files).reduce((end,[offset,size])=>{
                if(!Number.isSafeInteger(offset)||offset<0||!Number.isSafeInteger(size)||size<0||size>2147483647||
                   offset+size>2147483647*m.chunkSize)throw Error("Invalid static file range");
                return Math.max(end,offset+size);
            },0);
            if(!Number.isSafeInteger(size)||size<0||
               (m.packSize!==undefined&&m.packSize!==size))throw Error("Invalid static pack size");
            m.packSize=size;
            return m;
        })
        .catch(e => { manifestPromise = undefined; throw e; });
    return manifestPromise;
}
function chunk(m, i) {
    const key = m.version + "/" + i;
    if (chunks.has(key)) {
        const existing = chunks.get(key); chunks.delete(key); chunks.set(key, existing); return existing;
    }
    const pending = fetch(new URL("packs/" + m.version + "/" + i + ".bin", base))
        .then(r => { if (!r.ok) throw Error("Content chunk unavailable: " + i); return r.arrayBuffer(); })
        .then(b => {
            const bytes = new Uint8Array(b);
            const expected=Math.min(m.chunkSize,m.packSize-i*m.chunkSize);
            if (expected<=0||bytes[0]!==1||bytes.length!==expected+1)
                throw Error("Invalid or truncated static pack chunk");
            return bytes.subarray(1);
        })
        .catch(e => { chunks.delete(key); throw e; });
    chunks.set(key, pending);
    while (chunks.size > MAX_CHUNKS) chunks.delete(chunks.keys().next().value);
    return pending;
}
async function readPacked(m, offset, length) {
    const bytes = new Uint8Array(length);
    let pos = 0;
    while (pos < length) {
        const absolute = offset + pos, i = Math.floor(absolute / m.chunkSize);
        const data = await chunk(m, i), start = absolute % m.chunkSize;
        const count = Math.min(length - pos, data.length - start);
        if (count <= 0) throw Error("Truncated content pack");
        bytes.set(data.subarray(start, start + count), pos); pos += count;
    }
    return bytes;
}
function range(header, size) {
    if (!header) return [0, size - 1, false];
    const m = /^bytes=(\d*)-(\d*)$/.exec(header);
    if (!m || size === 0 || (!m[1] && !m[2])) return null;
    const start = m[1] ? Number(m[1]) : Math.max(0, size - Number(m[2]));
    const end = m[1] && m[2] ? Math.min(Number(m[2]), size - 1) : size - 1;
    return Number.isSafeInteger(start) && Number.isSafeInteger(end) &&
        start >= 0 && start <= end && end < size ? [start, end, true] : null;
}
async function listFiles(refresh = false) {
    const m = await manifest(refresh), state = await requestDB("getAll");
    return m.rows.concat(state.map(f => ["state", f.path, f.data.size, f.modified]));
}
async function readFile(req, url, path, state) {
    let m, file, size;
    if (state) {
        file = await requestDB("get", path);
        if (!file) return response(null, 404);
        size = file.data.size;
    } else {
        m = await manifest();
        if (!Object.hasOwn(m.files, path)) return response(null, 404);
        file = m.files[path]; size = file[1];
    }
    const r = range(req.headers.get("Range"), size);
    if (!r) return response(null, 416, {"Content-Range":"bytes */" + size});
    const [start, end, partial] = r, length = end - start + 1;
    const encoded = url.searchParams.get("encoding") === "base64";
    if (encoded && (!partial || length > MAX_RANGE)) return response(null, 400);
    // The engine always uses bounded ranges. Do not fetch an entire large
    // asset for an accidental unbounded content request.
    if (!state && length > MAX_RANGE) return response(null, 413);
    const cr = "bytes " + start + "-" + end + "/" + size;
    const headers = {"Accept-Ranges":"bytes", "Content-Type":"application/octet-stream"};
    if (partial) headers["Content-Range"] = cr;
    if (req.method === "HEAD") {
        if (encoded) {
            delete headers["Content-Range"];
            headers["X-OpenITG-Content-Range"] = cr;
            headers["Content-Type"] = "text/plain; charset=US-ASCII";
            headers["Content-Length"] = String(4 * Math.ceil(length / 3));
        } else headers["Content-Length"] = String(length);
        return response(null, partial && !encoded ? 206 : 200, headers);
    }
    const bytes = state ? new Uint8Array(await file.data.slice(start, end + 1).arrayBuffer())
                        : await readPacked(m, file[0] + start, length);
    if (encoded) {
        let binary = "";
        for (let i = 0; i < bytes.length; i += 8192)
            binary += String.fromCharCode(...bytes.subarray(i, i + 8192));
        return response(btoa(binary), 200, {"Content-Type":"text/plain; charset=US-ASCII",
            "X-OpenITG-Content-Range":cr});
    }
    headers["Content-Length"] = String(length);
    return response(bytes, partial ? 206 : 200, headers);
}
async function move(req) {
    const data = await req.json(), from = safePath(data.from), to = safePath(data.to);
    if (from === to) return response(null, 204);
    if (to.startsWith(from + "/")) return response(null, 409);
    const code = await mutate((store, setCode) => {
        const all = store.getAll();
        all.onsuccess = () => {
            const files = all.result.filter(f => f.path === from || f.path.startsWith(from + "/"));
            if (!files.length) { setCode(404); return; }
            for (const f of files) store.delete(f.path);
            for (const f of files) store.put({...f, path:to + f.path.slice(from.length)});
        };
    });
    return response(null, code);
}
async function handle(req, url) {
    const path = decodeURIComponent(url.pathname.slice(base.pathname.length));
    if (path === "demo-manifest.json" && req.method === "GET")
        return response(JSON.stringify(await manifest(true)),200,{"Content-Type":"application/json; charset=utf-8"});
    if (path === "api/manifest" && (req.method === "GET" || req.method === "HEAD")) {
        // A fresh launch checks the currently deployed library. During
        // engine state moves, retain the mounted manifest snapshot.
        const rows = await listFiles(url.searchParams.get("refresh") === "1");
        return response(req.method === "HEAD" ? null : JSON.stringify(rows), 200,
                        {"Content-Type":"application/json; charset=utf-8"});
    }
    if (path === "api/move" && req.method === "POST") return move(req);
    if (path.startsWith("content/") || path.startsWith("state/")) {
        const state = path.startsWith("state/"), name = safePath(path.slice(state ? 6 : 8));
        if (req.method === "GET" || req.method === "HEAD") return readFile(req, url, name, state);
        if (!state) return response(null, 405);
        if (req.method === "PUT") {
            const data = await req.blob();
            if (data.size > MAX_STATE) return response(null, 413);
            const version = req.headers.get("X-OpenITG-Cache-Version");
            const derived = /^Cache\/(?:index\.cache|banners\.cache|(?:Songs|Banners|Courses)\/[0-9]+)$/i.test(name);
            const cacheVersion = derived && /^[a-f0-9]{24}$/.test(version || "") ? version : undefined;
            const code = await mutate(store => store.put({path:name, data, modified:Date.now(), cacheVersion}));
            return response(null, code);
        }
        if (req.method === "DELETE") {
            const code = await mutate((store, setCode) => {
                const keys = store.getAllKeys();
                keys.onsuccess = () => {
                    if (keys.result.some(k => k.startsWith(name + "/"))) { setCode(409); return; }
                    store.delete(name);
                };
            });
            return response(null, code);
        }
        return response(null, 405);
    }
    if (req.method !== "GET" && req.method !== "HEAD") return response(null, 405);
    // Add isolation headers to document, scripts and pthread workers.
    // Fetches made by this worker itself bypass interception.
    const original = await fetch(req);
    const headers = new Headers(original.headers);
    headers.set("Cross-Origin-Opener-Policy", "same-origin");
    headers.set("Cross-Origin-Embedder-Policy", "require-corp");
    headers.set("Cross-Origin-Resource-Policy", "same-origin");
    return new Response(original.body, {status:original.status, statusText:original.statusText, headers});
}
self.addEventListener("fetch", event => {
    const url = new URL(event.request.url);
    if (url.origin !== base.origin || !url.pathname.startsWith(base.pathname)) return;
    // Immutable binary resources are same-origin. They need no injected
    // document isolation headers and should not be rewrapped as SW streams.
    const relative = url.pathname.slice(base.pathname.length);
    if (event.request.method === "GET" &&
        (relative.startsWith("engine/") || relative.startsWith("packs/") ||
         relative === "openitg.wasm")) return;
    event.respondWith(handle(event.request, url).catch(error => {
        console.error("OpenITG demo filesystem:", error);
        return response(String(error.message || error), error instanceof TypeError ? 400 : 500);
    }));
});
