/* Pages bootstrap. Synchronous engine I/O cannot use a service worker.
 * Load saved state before native startup; persist ordered native mutations
 * asynchronously while the original engine runs.
 */
async function loadPagesEngine() {
    const response = await fetch("./engine-manifest.json", {cache:"no-cache"});
    if (!response.ok) throw Error("Engine index HTTP " + response.status);
    const index = await response.json();
    if (!/^[a-f0-9]{64}$/.test(index.version) || !Number.isSafeInteger(index.size) ||
        index.size <= 8 || index.size > 256 * 1024 * 1024 ||
        !Array.isArray(index.parts) || index.parts.length === 0)
        throw Error("Invalid engine index");
    let total = 0;
    for (const part of index.parts) {
        if (!Number.isSafeInteger(part.size) || part.size <= 0 ||
            part.size > 1048576 || !/^[a-f0-9]{64}$/.test(part.sha256))
            throw Error("Invalid engine chunk");
        total += part.size;
    }
    if (total !== index.size) throw Error("Invalid engine size");
    const bytes = new Uint8Array(index.size);
    let offset = 0;
    const mib = n => (n / 1048576).toFixed(1);
    const digest = async buffer => Array.from(new Uint8Array(
        await crypto.subtle.digest("SHA-256", buffer)),
        b => b.toString(16).padStart(2, "0")).join("");
    for (let i = 0; i < index.parts.length; i++) {
        const part = index.parts[i];
        let lastError;
        for (let attempt = 0; attempt < 4; attempt++) {
            Module.setStatus("Downloading engine: " + mib(offset) + " / " + mib(index.size) +
                " MiB" + (attempt ? " (retry " + attempt + "/3)" : ""));
            const controller = new AbortController();
            const timer = setTimeout(() => controller.abort(), 45000);
            try {
                const r = await fetch("./engine/" + index.version + "/" + i + ".bin", {
                    signal:controller.signal, cache:attempt ? "reload" : "default"
                });
                if (!r.ok) throw Error("HTTP " + r.status);
                const data = await r.arrayBuffer();
                if (data.byteLength !== part.size || await digest(data) !== part.sha256)
                    throw Error("Incomplete or corrupt chunk");
                bytes.set(new Uint8Array(data), offset);
                offset += part.size;
                lastError = null;
                break;
            } catch (e) {
                lastError = e;
                Module.printErr("Engine chunk " + (i + 1) + "/" + index.parts.length +
                    ", attempt " + (attempt + 1) + ": " + e);
            } finally { clearTimeout(timer); }
            if (attempt < 3) await new Promise(resolve => setTimeout(resolve, 500 * (attempt + 1)));
        }
        if (lastError) throw Error("Engine download failed at chunk " + (i + 1) +
            "/" + index.parts.length + ": " + lastError.message + ". Reload to retry.");
    }
    if (await digest(bytes) !== index.version) throw Error("Engine checksum mismatch");
    if (bytes[0] !== 0 || bytes[1] !== 97 || bytes[2] !== 115 || bytes[3] !== 109)
        throw Error("Invalid WebAssembly executable");
    // Emscripten accepts an ArrayBuffer and skips its fragile streaming-fetch
    // path. The pthreads receive the compiled module, not another download.
    Module.wasmBinary = bytes.buffer;
    globalThis.openitgEngineDownload = {size:index.size, parts:index.parts.length, verified:true};
    return index.version;
}

(async () => {
    try {
        Module.setStatus("Loading song index and saved state…");
        if (!crossOriginIsolated || !navigator.serviceWorker.controller)
            throw Error("Open the Pages root address to activate the isolated runtime.");
        const response = await fetch("./demo-manifest.json", {cache:"no-cache"});
        if (!response.ok) throw Error("Cannot load static content index");
        const manifest = await response.json();
        if (!/^[a-f0-9]{24}$/.test(manifest.version) || manifest.chunkSize !== 1048576)
            throw Error("Unsupported static content index");
        const scope = new URL("./", location.href).pathname;
        const db = await new Promise((resolve, reject) => {
            const open = indexedDB.open("openitg-pages:" + scope, 1);
            open.onupgradeneeded = () => open.result.createObjectStore("files", {keyPath:"path"});
            open.onsuccess = () => resolve(open.result);
            open.onerror = () => reject(open.error);
        });
        const saved = await new Promise((resolve, reject) => {
            const req = db.transaction("files", "readonly").objectStore("files").getAll();
            req.onsuccess = () => resolve(req.result);
            req.onerror = () => reject(req.error);
        });
        db.close();
        const stateFiles = new Map(), stateRows = [];
        for (const f of saved) {
            const bytes = new Uint8Array(await f.data.arrayBuffer());
            stateFiles.set(f.path, bytes);
            stateRows.push(["state", f.path, bytes.length, f.modified]);
        }
        let chain = Promise.resolve();
        const pages = globalThis.openitgPages = {
            manifest, stateFiles, stateRows, pending:0, error:null,
            enqueue(type, path, target, bytes) {
                pages.pending++;
                chain = chain.then(async () => {
                    let result;
                    const url = "./state" + path.split("/").map(encodeURIComponent).join("/");
                    if (type === 0) result = await fetch(url, {method:"PUT", body:bytes});
                    else if (type === 1) result = await fetch(url, {method:"DELETE"});
                    else if (type === 2) result = await fetch("./api/move", {
                        method:"POST", headers:{"Content-Type":"application/json"},
                        body:JSON.stringify({from:path.slice(1), to:target.slice(1)})
                    });
                    else throw Error("Unknown state mutation");
                    if (!result.ok) throw Error("State " + path + ": HTTP " + result.status);
                }).catch(e => {
                    pages.error = String(e);
                    Module.printErr("OpenITG Pages save failed: " + e);
                    Module.setStatus("Save failed; see Diagnostics.");
                }).finally(() => { pages.pending--; });
            }
        };
        const engineVersion = await loadPagesEngine();
        Module.setStatus("Compiling game engine…");
        const engine = document.createElement("script");
        engine.src = "./openitg.js?v=" + engineVersion;
        engine.onerror = () => {
            globalThis.openitgPagesError = "Engine script failed to load";
            Module.setStatus(globalThis.openitgPagesError);
        };
        document.body.appendChild(engine);
    } catch (e) {
        globalThis.openitgPagesError = String(e);
        Module.printErr(globalThis.openitgPagesError);
        Module.setStatus("Cannot launch: " + e.message);
    }
})();
