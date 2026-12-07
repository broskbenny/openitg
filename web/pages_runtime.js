/* Pages bootstrap. Synchronous engine I/O cannot use a service worker.
 * Load saved state before native startup; persist ordered native mutations
 * asynchronously while the original engine runs.
 */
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
        Module.setStatus("Loading game…");
        const engine = document.createElement("script");
        engine.src = "./openitg.js";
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
