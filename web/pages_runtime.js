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
    let total = 0, wireTotal=0;
    for (const part of index.parts) {
        if (!Number.isSafeInteger(part.size) || part.size <= 0 ||
            part.size > 1048576 || !/^[a-f0-9]{64}$/.test(part.sha256))
            throw Error("Invalid engine chunk");
        // Previous raw manifests remain readable. New releases verify
        // both wire bytes and the original decoded executable.
        part.encoding=part.encoding??"raw";
        part.wireSize=part.wireSize??part.size;
        part.wireSha256=part.wireSha256??part.sha256;
        if(!["raw","gzip"].includes(part.encoding)||!Number.isSafeInteger(part.wireSize)||
           part.wireSize<=0||part.wireSize>part.size||!/^[a-f0-9]{64}$/.test(part.wireSha256)||
           (part.encoding==="raw"&&(part.wireSize!==part.size||part.wireSha256!==part.sha256)))
            throw Error("Invalid engine wire chunk");
        total += part.size;wireTotal+=part.wireSize;
    }
    if (total !== index.size || (index.transferSize!==undefined&&wireTotal!==index.transferSize))
        throw Error("Invalid engine size");
    if(index.parts.some(p=>p.encoding==="gzip")&&typeof DecompressionStream==="undefined")
        throw Error("This browser does not support verified compressed WebAssembly downloads");
    const bytes = new Uint8Array(index.size);
    let downloaded = 0, next = 0;
    const offsets = [];
    let offset = 0;
    for (const part of index.parts) { offsets.push(offset); offset += part.size; }
    const started = performance.now();
    const mib = n => (n / 1048576).toFixed(1);
    const digest = async buffer => Array.from(new Uint8Array(
        await crypto.subtle.digest("SHA-256", buffer)),
        b => b.toString(16).padStart(2, "0")).join("");
    async function download(i) {
        const part = index.parts[i];
        let lastError;
        for (let attempt = 0; attempt < 4; attempt++) {
            Module.setStatus("Loading engine: " + mib(downloaded) + " / " + mib(wireTotal) +
                " MiB" + (attempt ? " (retry " + attempt + "/3)" : ""));
            const controller = new AbortController();
            const timer = setTimeout(() => controller.abort(), 45000);
            try {
                const suffix=part.encoding==="gzip"?".gz.bin":".bin";
                const r = await fetch("./engine/" + index.version + "/" + i + suffix, {
                    signal:controller.signal, cache:attempt ? "reload" : "default"
                });
                if (!r.ok) throw Error("HTTP " + r.status);
                const wire = await r.arrayBuffer();
                if(wire.byteLength!==part.wireSize||await digest(wire)!==part.wireSha256)
                    throw Error("Incomplete or corrupt wire chunk");
                const data=part.encoding==="gzip"?await new Response(
                    new Blob([wire]).stream().pipeThrough(new DecompressionStream("gzip"))).arrayBuffer():wire;
                if (data.byteLength !== part.size ||
                    (part.encoding==="gzip"&&await digest(data) !== part.sha256))
                    throw Error("Incomplete or corrupt decoded chunk");
                bytes.set(new Uint8Array(data), offsets[i]);
                downloaded += part.wireSize;
                Module.setBootProgress(downloaded/wireTotal);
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
    // Overlap request latency without unbounded concurrent downloads.
    let failure = null;
    await Promise.all(Array.from({length:Math.min(3,index.parts.length)},async ()=>{
        while (!failure && next<index.parts.length) {
            const i=next++;
            try { await download(i); } catch(e) { failure=e; }
        }
    }));
    if (failure) throw failure;
    globalThis.openitgPerformance.startup.engineDownloadMs=performance.now()-started;
    if (await digest(bytes) !== index.version) throw Error("Engine checksum mismatch");
    if (bytes[0] !== 0 || bytes[1] !== 97 || bytes[2] !== 115 || bytes[3] !== 109)
        throw Error("Invalid WebAssembly executable");
    // Emscripten accepts an ArrayBuffer and skips its fragile streaming-fetch
    // path. The pthreads receive the compiled module, not another download.
    Module.wasmBinary = bytes.buffer;
    globalThis.openitgEngineDownload = {version:index.version,size:index.size, transferSize:wireTotal,
        parts:index.parts.length, compressedParts:index.parts.filter(p=>p.encoding==="gzip").length, verified:true};
    return index.version;
}

// First visit needs a service-worker-controlled navigation to obtain
// COOP/COEP. Reload the SAME application, never a separate launcher.
async function isolate() {
    if (!navigator.serviceWorker) throw Error("HTTPS and service workers are required");
    await navigator.serviceWorker.register("./pages-sw.js",{scope:"./"});
    await navigator.serviceWorker.ready;
    if (!navigator.serviceWorker.controller) await new Promise((resolve,reject)=>{
        const timeout=setTimeout(()=>{cleanup();reject(Error("Filesystem activation timed out"));},15000);
        const cleanup=()=>{clearTimeout(timeout);navigator.serviceWorker.removeEventListener("controllerchange",done);};
        const done=()=>{if(navigator.serviceWorker.controller){cleanup();resolve();}};
        navigator.serviceWorker.addEventListener("controllerchange",done);done();
    });
    const key="openitg-isolation:"+new URL("./",location.href).pathname;
    if (!crossOriginIsolated) {
        if (sessionStorage.getItem(key)) {
            sessionStorage.removeItem(key);
            throw Error("Threaded engine isolation unavailable. Reload in a supported browser.");
        }
        sessionStorage.setItem(key,"1");
        location.reload();
        return false;
    }
    sessionStorage.removeItem(key);
    return true;
}

// Bounded low-priority asset fetches warm the Window LRU and the native
// shared chunk exchange. No speculative requests during gameplay.
// Count complete media coverage without enumerating arbitrarily large ranges.
function mediaChunkCoverage(manifest,paths){
    const spans=[];
    for(const path of paths){
        const file=manifest.files[path];
        if(!file||!file[1])continue;
        spans.push([Math.floor(file[0]/manifest.chunkSize),
            Math.floor((file[0]+file[1]-1)/manifest.chunkSize)]);
    }
    spans.sort((a,b)=>a[0]-b[0]||a[1]-b[1]);
    const ranges=[];
    let count=0;
    for(const span of spans){
        const previous=ranges[ranges.length-1];
        if(previous&&span[0]<=previous[1]+1){
            if(span[1]>previous[1]){count+=span[1]-previous[1];previous[1]=span[1];}
        }else{ranges.push(span);count+=span[1]-span[0]+1;}
    }
    return {ranges,count,contains:index=>{
        let lo=0,hi=ranges.length;
        while(lo<hi){
            const mid=(lo+hi)>>>1;
            if(ranges[mid][1]<index)lo=mid+1;else hi=mid;
        }
        return lo<ranges.length&&ranges[lo][0]<=index;
    }};
}
function installPrefetch(pages) {
    const m=pages.manifest,prefix="packs/"+m.version+"/";
    const cache=globalThis.openitgStaticChunks || (globalThis.openitgStaticChunks=new Map());
    const io=globalThis.openitgPerformance.io;
    const planKey="openitg-progressive-startup:"+m.version;
    const packSize=m.packSize;
    // Match the existing per-realm LRU bound. Only actual native startup
    // reads are eligible for the published plan; never scan song payloads.
    const startupLimit=24;
    // No fixed pre-start delay: wait only for measured core dependencies.
    const prefetched=new WeakSet();
    let active=null,timer=null,running=false,startup=true;
    const startupReads=new Set();
    const libraryTraces=Object.create(null), libraryPlan=m.libraryTasks||{};
    // Decisions originate in the native cache-generation run for this exact
    // immutable public pack. Private overlays can supply missing music, so
    // never inherit a negative decision into a private library.
    const normalizeFolder=path=>path.replace(/^\/+|\/+$/g,"").replace(/\/+/g,"/");
    const rejectedFolders=new Set(pages.privatePack?[]:(m.catalogRejectedSongFolders||[]));
    const folderResults=pages.catalogFolderResults=Object.create(null);
    pages.catalogExportRecords=[];
    const candidate=m.catalogIndex;
    // The metadata must belong to this immutable public pack. Private
    // overlays may supply additional tracks or replace cache semantics.
    pages.catalogIndex=!pages.privatePack && candidate?.format==="native-sm-metadata-v1" &&
        candidate.packVersion===m.version && Number.isSafeInteger(candidate.folderCount) &&
        Array.isArray(candidate.records) && candidate.records.every(r=>Array.isArray(r)&&r.length===6&&
            typeof r[0]==="string"&&typeof r[1]==="string"&&typeof r[2]==="string"&&
            typeof r[3]==="boolean"&&typeof r[4]==="string"&&typeof r[5]==="string")
        ? candidate : null;
    const indexStats=globalThis.openitgPerformance.catalogIndex={
        available:!!pages.catalogIndex,used:false,fallback:false,startupAssetReads:0,startupAssetBytes:0,files:[]};
    pages.beginIndexedCatalog=()=>{
        indexStats.used=true;
        for(const folder of rejectedFolders)folderResults[folder]=false;
        return rejectedFolders.size;
    };
    pages.disableIndexedCatalog=()=>{
        pages.catalogIndex=null;indexStats.fallback=true;
        for(const key of Object.keys(folderResults))delete folderResults[key];
        pages.catalogExportRecords.length=0;
    };

    pages.catalogKnownRejected=folder=>rejectedFolders.has(normalizeFolder(folder));
    pages.catalogFolderResult=(folder,accepted)=>{folderResults[normalizeFolder(folder)]=accepted;};

    let taskKey=null,taskReads=null,taskRequest=null,taskStarted=0;
    const taskTimings=pages.catalogTaskTimings={count:0,totalMs:0,maxMs:0,slowest:[]};
    const inFlight=new Map();
    const screenStack=[], screenRanges=Object.create(null), screenRangeSets=new Map();
    // Keep detailed file tracing publication-only. Normal users receive
    // version-specific chunk plans, not unbounded per-frame trace data.
    const traceEnabled=new URLSearchParams(location.search).has("assettrace");
    // Keep actual constructor/update attribution even outside publication.
    const timingEnabled=new URLSearchParams(location.search).has("diagnostics");
    const screenTimings=[];
    pages.traceScreenBegin=(name,phase)=>{
        screenStack.push(name);
        if(timingEnabled)screenTimings.push([phase,performance.now()]);
    };
    pages.traceScreenEnd=()=>{
        const name=screenStack.pop();
        if(timingEnabled){
            const entry=screenTimings.pop();
            if(entry){
                const ms=performance.now()-entry[1];
                if(ms>=5){
                    const rows=globalThis.openitgFramePhases||(globalThis.openitgFramePhases=[]);
                    if(rows.length<32)rows.push({screen:name,phase:entry[0],ms});
                }
            }
        }
    };
    if(traceEnabled){
        pages.screenRanges=screenRanges;
        const textureTraces=pages.screenTextures=Object.create(null),textureSeen=new Map();
        pages.traceTexture=row=>{
            if(startup||taskKey!==null)return;
            const name=screenStack.at(-1)||Module.gameScreen;
            const file=row[0].replace(/^\/+|\/+$/g,"").replace(/\/+/g,"/");
            if(!name||!/^(Themes|NoteSkins|Characters|BGAnimations)\//i.test(file)||
               !/\.(png|jpe?g|bmp|gif)$/i.test(file))return;
            const rows=textureTraces[name]||(textureTraces[name]=[]);
            const seen=textureSeen.get(name)||new Set();textureSeen.set(name,seen);
            const key=JSON.stringify(row);
            if(rows.length<128&&!seen.has(key)){seen.add(key);rows.push(row);}
        };
        pages.traceNativeRange=(path,offset,length)=>{
            if(taskKey!==null||startup)return;
            const name=screenStack.at(-1)||Module.gameScreen;
            const file=path.replace(/^\/+|\/+$/g,"").replace(/\/+/g,"/");
            if(!name||!/^(Themes|NoteSkins|Characters|Announcers|Data|BGAnimations|RandomMovies)\//i.test(file))return;
            const rows=screenRanges[name]||(screenRanges[name]=[]);
            const seen=screenRangeSets.get(name)||new Set();
            screenRangeSets.set(name,seen);
            const key=file+":"+offset+":"+length;
            if(rows.length<4096&&!seen.has(key)){seen.add(key);rows.push([file,offset,length]);}
        };
    }
    // Actual native read calls, including a cache hit, before the compact
    // index is ready. This is stronger than counting network cache misses.
    const traceRange=pages.traceNativeRange;
    pages.traceNativeRange=(path,offset,length)=>{
        const file=normalizeFolder(path);
        if(timingEnabled && screenStack.includes("ScreenSelectStyle2") &&
            screenStack.some(name=>name==="ScreenSelectMusic"||name==="ScreenSelectMusicCourse") &&
            /^(?:Songs\/|Cache\/(?:Songs|Banners)\/)/i.test(file)){
            const row=globalThis.openitgPerformance?.styleTransitions?.at(-1);
            if(row && row.requestedAt===undefined && !row.cancelled)row.earlySongReads++;
        }
        if(pages.catalogIndex && !Module.songLibraryReady &&
            /^(?:Songs\/|Cache\/(?:Songs|Banners)\/)/i.test(file)){
            indexStats.startupAssetReads++;indexStats.startupAssetBytes+=length;
            if(indexStats.files.length<12&&!indexStats.files.includes(file))indexStats.files.push(file);
        }
        traceRange?.(path,offset,length);
    };
    pages.noteScreenMiss=(index,ms,fileStart,absolute,count)=>{
        const name=screenStack.at(-1)||Module.gameScreen||"core";
        const table=io.screenMisses||(io.screenMisses=Object.create(null));
        const row=table[name]||(table[name]={count:0,waitMs:0,chunks:[]});
        row.count++;row.waitMs+=ms;
        if(row.chunks.length<32&&!row.chunks.includes(index))row.chunks.push(index);
        const files=row.files||(row.files=[]);
        if(files.length<32){
            const entry=Object.entries(m.files).find(([,range])=>range[0]===fileStart&&range[1]>0);
            files.push({path:entry?.[0]??null,offset:absolute-fileStart,count,index,ms});
        }
    };
    pages.libraryTraces=libraryTraces;
    pages.beginLibraryTask=key=>{taskKey=key;taskReads=new Set();taskStarted=performance.now();};
    pages.endLibraryTask=()=>{
        if(taskKey!==null){
            libraryTraces[taskKey]=[...new Set([...(libraryTraces[taskKey]||[]),
                ...[...taskReads].map(key=>Number(key.slice(prefix.length,-4)))])].slice(0,24);
            const ms=performance.now()-taskStarted;
            taskTimings.count++;taskTimings.totalMs+=ms;taskTimings.maxMs=Math.max(taskTimings.maxMs,ms);
            const slow=taskTimings.slowest;
            if(slow.length<12 || ms>slow[slow.length-1].ms){
                slow.push({key:taskKey,ms});slow.sort((a,b)=>b.ms-a.ms);
                if(slow.length>12)slow.pop();
            }
        }
        taskKey=null;taskReads=null;taskRequest=null;
    };
    // Share outstanding requests across startup, catalog and selection.
    // Failed or aborted requests are never treated as completed assets.
    function loadChunk(key,signal,priority,timeoutMs=45000){
        if(cache.has(key))return Promise.resolve(true);
        const existing=inFlight.get(key);
        // A selected banner or confirmed song may need a chunk already
        // requested by a low-priority warmup. Start a high-priority request
        // rather than waiting behind the warmup.
        if(existing && !existing.signal?.aborted &&
            (priority!=="high" || existing.priority==="high"))return existing.promise;
        const request=(async()=>{
            const timeout=new AbortController();
            const abort=()=>timeout.abort();
            signal?.addEventListener("abort",abort,{once:true});
            const timer=setTimeout(abort,timeoutMs);
            try{
                if(signal?.aborted)return false;
                const index=Number(key.slice(prefix.length,-4));
                const r=await fetch(pages.privatePack?.url(index)||key,{signal:timeout.signal,priority});
                if(!r.ok)return false;
                let bytes=new Uint8Array(await r.arrayBuffer());
                if(timeout.signal.aborted)return false;
                const expected=Math.min(m.chunkSize,packSize-index*m.chunkSize);
                if(pages.privatePack)bytes=pages.privatePack.pad(index,bytes,expected);
                if(!Number.isSafeInteger(index)||index<0||expected<=0||bytes[0]!==1||bytes.length!==expected+1)return false;
                if(!cache.has(key)){
                    cache.set(key,bytes);prefetched.add(bytes);
                    while(cache.size>24){
                        const evict=[...cache.keys()].find(k=>!taskRequest?.keys?.has(k));
                        if(evict===undefined)break;
                        cache.delete(evict);
                    }
                    io.prefetchedChunks++;io.prefetchedBytes+=bytes.length;
                }
                pages.sharedPack?.publish(index,cache.get(key),2);
                return true;
            }catch(_){return false;}
            finally{clearTimeout(timer);signal?.removeEventListener("abort",abort);}
        })();
        const flight={promise:request,priority,signal};
        inFlight.set(key,flight);
        request.finally(()=>{if(inFlight.get(key)===flight)inFlight.delete(key);});
        return request;
    }
    pages.prepareLibraryTask=key=>{
        const plan=Object.hasOwn(libraryPlan,key)?libraryPlan[key]:null;
        if(!Array.isArray(plan)||!plan.length)return true;
        const keys=plan.filter(i=>Number.isSafeInteger(i)&&i>=0&&i*m.chunkSize<packSize)
            .slice(0,24).map(i=>prefix+i+".bin");
        if(keys.every(k=>cache.has(k))){
            Module.libraryFetchProblem?.(null);
            return true;
        }
        if(taskRequest?.key===key&&(taskRequest.running||performance.now()<taskRequest.retry))return false;
        const attempt=taskRequest?.key===key?taskRequest.attempt+1:1;
        if(attempt>3){
            Module.libraryFetchProblem?.("Unable to download part of the song library. Reload to retry.");
            return false;
        }
        const request=taskRequest={key,keys:new Set(keys),attempt,running:true,retry:0};
        let next=0;
        const run=async()=>{while(next<keys.length)await loadChunk(keys[next++],undefined,Module.songLibraryReady?"low":"high",15000);};
        Promise.all(Array.from({length:Math.min(3,keys.length)},run)).finally(()=>{
            request.running=false;request.retry=performance.now()+500;
            if(keys.some(k=>!cache.has(k)))Module.libraryFetchProblem?.("Connection interrupted. Retrying ("+attempt+"/3)…");
        });
        return false;
    };
    // Record actual native reads (including cache hits), not merely misses.
    // Weak references avoid retaining an evicted chunk just for telemetry.
    pages.noteChunkRead=(key,bytes)=>{
        if(startup&&startupReads.size<startupLimit)startupReads.add(key);
        if(taskReads&&taskReads.size<24)taskReads.add(key);
        if(bytes&&prefetched.has(bytes)){
            prefetched.delete(bytes);io.prefetchHits++;
            if(startup)io.startupPrefetchHits++;
        }
    };
    function cancel(){
        clearTimeout(timer);
        if(active)active.abort();
        active=null;
    }
    function indices(paths,limit){
        const keys=new Set();
        for(const name of paths){
            const file=m.files[name];if(!file||!file[1])continue;
            const first=Math.floor(file[0]/m.chunkSize),last=Math.floor((file[0]+file[1]-1)/m.chunkSize);
            for(let i=first;i<=last&&keys.size<limit;i++)keys.add(prefix+i+".bin");
            if(keys.size>=limit)break;
        }
        return [...keys];
    }
    // Keep the selected banner separate from other visible artwork so a
    // CD title cannot delay or cancel it. Only one banner is requested.
    const manifestNames=new Map(Object.keys(m.files).map(name=>[name.toLowerCase(),name]));
    let visibleRequest=null,bannerRequest=null;
    function prepareVisible(path,banner){
        const name=path?manifestNames.get(normalizeFolder(path).toLowerCase()):null;
        if(banner && bannerRequest?.path!==name){
            bannerRequest?.controller.abort();
            bannerRequest=null;
        }
        if(!name)return true;
        if(m.files[name][1]>m.chunkSize*23)return -1;
        const keys=indices([name],24);
        if(keys.every(key=>cache.has(key)))return true;
        let request=banner?bannerRequest:visibleRequest;
        if(!request || request.path!==name){
            request={path:name,running:false,retry:0,attempts:0,
                controller:banner?new AbortController():null};
            if(banner)bannerRequest=request;
            else visibleRequest=request;
        }
        if(request.running||performance.now()<request.retry)return false;
        if(request.attempts>=3)return -1;
        request.running=true;request.attempts++;
        let next=0;
        const fetchNext=async()=>{while(next<keys.length && (banner?bannerRequest:visibleRequest)===request)
            await loadChunk(keys[next++],request.controller?.signal,banner?"high":"low",15000);};
        Promise.all(Array.from({length:Math.min(3,keys.length)},fetchNext)).finally(()=>{
            request.running=false;request.retry=performance.now()+400;
        });
        return false;
    }
    pages.prepareVisibleAsset=path=>prepareVisible(path,false);
    pages.prepareVisibleBanner=path=>prepareVisible(path,true);
    async function warm(keys,controller,parallel=1){
        if(running)return;
        running=true;
        let next=0;
        async function fetchNext(){
            while(next<keys.length){
                const key=keys[next++];
                if(controller.signal.aborted||Module.gameScreen==="ScreenGameplay")break;
                if(cache.has(key)){
                    pages.sharedPack?.publish(Number(key.slice(prefix.length,-4)),cache.get(key),2);
                    continue;
                }
                await loadChunk(key,controller.signal,startup?"auto":"low");
            }
        }
        try{await Promise.all(Array.from({length:Math.min(parallel,keys.length)},fetchNext));}
        finally{running=false;}
    }
    let learned=[];
    try{learned=JSON.parse(localStorage.getItem(planKey)||"[]");}catch(_){}
    learned=Array.isArray(learned)?learned.filter(k=>typeof k==="string"&&k.startsWith(prefix)&&
        /^\d+\.bin$/.test(k.slice(prefix.length))&&
        Number(k.slice(prefix.length,-4))*m.chunkSize<packSize).slice(0,startupLimit):[];
    const critical=Object.keys(m.files).filter(p=>/^(Data\/[^/]+\.ini|Themes\/(home|default)\/metrics\.ini)$/i.test(p));
    const nativeIndexes=["Cache/index.cache","Cache/banners.cache"].filter(p=>Object.hasOwn(m.files,p));
    const validIndex=i=>Number.isSafeInteger(i)&&i>=0&&i*m.chunkSize<packSize;
    const published=Array.isArray(m.startupChunks)?m.startupChunks.filter(validIndex)
        .slice(0,startupLimit).map(i=>prefix+i+".bin"):[];
    const bootKeys=[...new Set(published.length?published:
        [...learned,...indices(nativeIndexes,2),...indices(critical,4)])].slice(0,startupLimit);
    pages.startupPlan=bootKeys.map(key=>Number(key.slice(prefix.length,-4)));
    // Begin warmup as soon as the content index is available, concurrently
    // with saved-state loading and the verified engine download.
    active=new AbortController();
    const bootWarm=warm(bootKeys,active,3);
    pages.beforeNativeStartup=async()=>{
        const began=performance.now();
        if(published.length){
            await bootWarm;
            // A failed request is retried once before the legacy demand
            // fallback. No arbitrary grace timer can force a sync miss.
            const missing=bootKeys.filter(key=>!cache.has(key));
            if(missing.length)await warm(missing,active,3);
        }
        const metrics=globalThis.openitgPerformance.startup;
        metrics.coreDependencyWaitMs=performance.now()-began;
        metrics.plannedChunks=bootKeys.length;
        metrics.readyChunks=bootKeys.filter(key=>cache.has(key)).length;
        metrics.readyPublishedChunks=published.filter(key=>cache.has(key)).length;
    };
    pages.finishStartup=()=>{
        startup=false;cancel();
        pages.startupChunks=[...startupReads].map(key=>Number(key.slice(prefix.length,-4)));
        try{localStorage.setItem(planKey,JSON.stringify([...new Set([...startupReads,...learned])].slice(0,startupLimit)));}catch(_){}
    };
    // Reserve only a confirmed song, never a library sweep. Song assets
    // use an independently bounded non-evictable shared Wasm reservation.
    // Requests share the same in-flight table as the ordinary cache.
    let pinRequest=null, screenRequest=null, courseWarmup=null;
    const residentSlots=Array(32).fill(null);
    const screenPlan=m.screenChunks||{};
    const screenKeys=name=>Array.isArray(screenPlan[name])?
        [...new Set(screenPlan[name].filter(validIndex).slice(0,24).map(i=>prefix+i+".bin"))]:[];
    const pinnedHas=key=>{
        const slot=residentSlots.indexOf(key);
        return slot>=0&&pages.pinnedPack?.has(slot,Number(key.slice(prefix.length,-4)));
    };
    // A canceled style choice may leave a few bounded in-flight
    // requests shared by the catalog. Stop scheduling any more chunks
    // for the discarded static UI, without aborting shared transfers.
    pages.cancelScreenPreparation=name=>{
        if(screenRequest?.name===name)screenRequest=null;
    };
    pages.prepareScreen=name=>{
        if(screenRequest&&screenRequest.name!==name)screenRequest=null;
        const keys=screenKeys(name),resident=key=>cache.has(key)||pinnedHas(key);
        if(!keys.length||keys.every(resident)){
            // Reuse idle fixed slots after gameplay. The new menu's
            // exact chunks must be readable by both Window and pthreads.
            // Never overwrite active song/course reservations; copy at
            // most one chunk per update, with no additional allocation.
            if(!pinRequest&&pages.pinnedPack){
                const key=keys.find(k=>!pinnedHas(k));
                if(key){
                    let slot=residentSlots.indexOf(null);
                    if(slot<0)slot=residentSlots.findIndex(k=>!keys.includes(k));
                    const bytes=cache.get(key),index=Number(key.slice(prefix.length,-4));
                    if(slot>=0&&bytes&&pages.pinnedPack.pin(slot,index,bytes))residentSlots[slot]=key;
                    return false;
                }
            }
            if(screenRequest?.name===name){
                const row=io.screenPreparation?.[name];
                if(row){row.ready=true;row.elapsedMs=performance.now()-screenRequest.started;}
                screenRequest=null;
            }
            return true;
        }
        if(screenRequest?.name===name&&(screenRequest.running||performance.now()<screenRequest.retry))return false;
        const previous=screenRequest?.name===name?screenRequest:null;
        const q=screenRequest={name,running:true,retry:0,started:previous?.started||performance.now()};
        cancel();
        const table=io.screenPreparation||(io.screenPreparation=Object.create(null));
        table[name]={ready:false,chunks:keys.length,initialMissing:keys.filter(k=>!resident(k)).length};
        let next=0;
        const run=async()=>{while(screenRequest===q&&next<keys.length){
            const key=keys[next++];if(!resident(key))await loadChunk(key,undefined,"high");
        }};
        Promise.all(Array.from({length:Math.min(3,keys.length)},run)).finally(()=>{
            q.running=false;q.retry=performance.now()+500;
        });
        return false;
    };
    // Normalize repeated slashes produced by native root mounts.
    const normalize=path=>{
        const parts=[];
        for(const part of path.replace(/\\/g,"/").split("/")){
            if(!part||part===".")continue;
            if(part===".."){if(!parts.length)return "";parts.pop();}
            else parts.push(part.toLowerCase());
        }
        return parts.join("/");
    };
    let fileIndex=null;
    const findFiles=path=>{
        if(!fileIndex)fileIndex=new Map(Object.keys(m.files).map(p=>[normalize(p),p]));
        const name=normalize(path);
        if(!name)return [];
        const exact=fileIndex.get(name);
        if(exact)return [exact];
        const files=[];
        for(const [key,value] of fileIndex)if(key.startsWith(name+"/"))files.push(value);
        return files;
    };
    // Worker music reads are queued by the native main thread. Record
    // resolved small static sound files at that queue boundary; a worker
    // can otherwise open a file never present in the main-thread trace.
    if(traceEnabled)pages.traceQueuedSound=path=>{
        if(!/^(Themes|Announcers|BGAnimations)\//i.test(path.replace(/^\/+/,'')))return;
        for(const file of findFiles(path)){
            const size=m.files[file]?.[1];
            if(size>0&&size<=2*m.chunkSize&&/\.(ogg|mp3|wav|sm)$/i.test(file))
                pages.traceNativeRange(file,0,size);
        }
    };
    // Plans are exact native texture IDs, not browser-decoded replacements.
    // Only prewarm files entirely covered by the already-resident screen
    // chunks. An untraced/large dependency keeps its original native path.
    pages.screenTextureAt=(name,index)=>{
        const rows=m.screenTextures?.[name];
        if(!Array.isArray(rows)||index>=rows.length)return undefined;
        const row=rows[index];
        const path=findFiles(row[0])[0];
        if(!path||normalize(path)!==normalize(row[0]))return false;
        const keys=indices([path],4),planned=new Set(screenKeys(name));
        if(!keys.length||keys.some(k=>!planned.has(k)&&!pinnedHas(k)))return false;
        if(keys.some(k=>!cache.has(k)&&!pinnedHas(k)))return null;
        return row;
    };
    pages.hasSongPlan=song=>pinRequest?.dir===normalize(song);
    pages.cancelCourseWarmup=()=>{
        if(courseWarmup)courseWarmup.controller.abort();
        courseWarmup=null;
    };
    pages.cancelSong=()=>{
        pages.cancelCourseWarmup();
        if(pinRequest){
            pinRequest.controller.abort();
            clearTimeout(pinRequest.streamTimer);
        }
        pinRequest=null;
        pages.streamPack?.cancel();
    };
    pages.reservationSnapshot=()=>({active:!!pinRequest,dir:pinRequest?.dir??null,
        fixedSlots:pinRequest?.slots.length??0,warmup:!!courseWarmup});
    // Course look-ahead borrows only unused fixed slots. Do not fetch
    // speculatively while active music/video depends on the rolling reserve.
    // The following native prepareSong call still validates all dependencies.
    pages.warmCourseNext=(song,music,chart)=>{
        const current=pinRequest,dir=normalize(song),pack=pages.pinnedPack;
        if(!current?.ready||!current.full||current.media||!pack||!dir||
           dir===current.dir||Module.gameScreen!=="ScreenGameplay")return;
        if(courseWarmup?.dir===dir)return;
        pages.cancelCourseWarmup();
        const occupied=new Set(current.slots),currentKeys=new Set(current.keys);
        const spare=residentSlots.map((key,slot)=>({key,slot})).filter(s=>!occupied.has(s.slot));
        const graphics=findFiles(song).filter(p=>/\.(png|jpe?g|gif|bmp)$/i.test(p));
        const keys=[...new Set([...indices(findFiles(chart),2),
            ...indices(findFiles(music),8),...indices(graphics,2)])]
            .filter(key=>!currentKeys.has(key)).slice(0,Math.min(8,spare.length));
        if(!keys.length)return;
        // Assign existing matching slots first, then unused slots. Never
        // overwrite a slot assigned to another chunk of this warm-up.
        const jobs=keys.map(key=>({key,slot:spare.find(s=>s.key===key)?.slot??-1}));
        const assigned=new Set(jobs.filter(j=>j.slot>=0).map(j=>j.slot));
        for(const job of jobs)if(job.slot<0){
            job.slot=spare.find(s=>!assigned.has(s.slot)).slot;
            assigned.add(job.slot);
        }
        const q=courseWarmup={dir,controller:new AbortController()};
        const signal=q.controller.signal,started=performance.now();
        const row=io.courseWarmup={dir,requiredChunks:jobs.length,loadedChunks:0,
            reusedChunks:0,failures:0,ready:false,elapsedMs:0};
        const valid=()=>!signal.aborted&&courseWarmup===q&&pinRequest===current&&
            Module.gameScreen==="ScreenGameplay";
        (async()=>{
            for(const job of jobs){
                const index=Number(job.key.slice(prefix.length,-4));
                if(!valid())return;
                if(pack.has(job.slot,index)){row.reusedChunks++;continue;}
                while(valid()){
                    const loaded=await loadChunk(job.key,signal,"low",6000);
                    if(!valid())return;
                    const bytes=cache.get(job.key);
                    if(loaded&&bytes&&pack.pin(job.slot,index,bytes)){
                        residentSlots[job.slot]=job.key;
                        row.loadedChunks++;
                        break;
                    }
                    row.failures++;
                    await new Promise(resolve=>setTimeout(resolve,500));
                }
                if(!valid())return;
            }
            row.ready=true;row.elapsedMs=performance.now()-started;
        })().catch(error=>console.warn("Course warm-up failed",error));
    };
    // Shared rolling slots follow actual read cursors. Reserve audio first;
    // inactive video gets a small startup allowance, not a fixed partition.
    async function refillStream(q){
        if(pinRequest!==q||q.controller.signal.aborted)return false;
        const pack=pages.streamPack,signal=q.controller.signal,stats=io.streamPreparation;
        if(!q.streamConfigured){
            if(!pack.configure(q.media.map(r=>[r.start,r.size])))return false;
            q.streamConfigured=true;
        }
        const now=performance.now(),cursors=pack.cursors(),candidates=new Map();
        const playing=Module.gameScreen==="ScreenGameplay";
        for(let i=0;i<q.media.length;i++){
            const r=q.media[i],state=cursors[i];
            if(!state)continue;
            const cursor=Math.max(r.first,Math.min(r.last,state.index));
            const row=stats.media[i];
            row.reads=state.reads;
            if(playing&&state.reads>0){
                row.peakIndex=Math.max(row.peakIndex,cursor);
                if(cursor<r.cursor)row.rewinds++;
            }
            if(!playing)r.rate=0;
            if(cursor!==r.cursor){
                // Decoder probes and preview seeks are not sustained
                // consumption. A seek updates location but must not
                // inflate the next read-ahead window.
                const interval=(now-r.observed)/1000;
                if(playing&&cursor===r.cursor+1&&interval>=.1){
                    const rate=1/interval;
                    r.rate=r.rate?0.7*r.rate+0.3*rate:rate;
                }else if(cursor!==r.cursor+1)r.rate=0;
                r.cursor=cursor;r.observed=now;
            }
            // Prioritize eight chunks of main audio, then adapt to actual
            // consumption, bounded by the shared 16 MiB reserve. Never prefetch an
            // entire oversized file merely because it was selected.
            const active=state.reads!==r.reads;
            if(active)r.lastRead=now;
            r.reads=state.reads;
            const recent=now-r.lastRead<2000;
            const target=r.primary?Math.min(16,Math.max(8,Math.ceil(r.rate*6))):
                r.audio?Math.min(4,Math.max(1,Math.ceil(r.rate*4))):recent?4:1;
            let added=0;
            for(let index=cursor;index<=r.last&&added<target;index++){
                const key=prefix+index+".bin";
                if(q.reserved.has(key))continue;
                // Main music owns its minimum reserve; other audio gets
                // priority over video. Remaining chunks compete by urgency.
                const urgency=(r.primary&&added<8?-2000:r.audio&&added<1?-500:!r.audio&&recent?-100:0)+
                    (index-cursor)/Math.max(.1,r.rate);
                const old=candidates.get(index);
                if(!old||urgency<old.urgency)candidates.set(index,{index,key,urgency});
                added++;
            }
        }
        const wanted=[...candidates.values()].sort((a,b)=>a.urgency-b.urgency).slice(0,16);
        const wantedIndices=new Set(wanted.map(j=>j.index)),tags=pack.tags(),jobs=[];
        const free=tags.map((tag,slot)=>({tag,slot})).filter(x=>!wantedIndices.has(x.tag));
        for(const job of wanted){
            if(tags.includes(job.index))continue;
            const slot=free.shift();
            if(!slot)break;
            jobs.push({...job,slot:slot.slot});
        }
        let next=0,ok=true;
        const run=async()=>{
            while(!signal.aborted&&pinRequest===q&&next<jobs.length){
                const job=jobs[next++];
                // A hung request must not stall the rolling scheduler for 45s.
                // Allow a 1 MiB chunk up to 6s on the supported link.
                const loaded=await loadChunk(job.key,signal,"high",6000);
                if(signal.aborted||pinRequest!==q)return;
                const bytes=cache.get(job.key);
                if(!loaded||!bytes||!pack.pin(job.slot,job.index,bytes)){
                    stats.failures++;ok=false;continue;
                }
                stats.loadedChunks++;
                const active=Module.gameScreen==="ScreenGameplay";
                if(active)stats.gameplayChunks++;
                for(const row of stats.media)if(job.index>=row.first&&job.index<=row.last){
                    row.loadedChunks++;
                    if(active)row.gameplayChunks++;
                }
            }
        };
        await Promise.all(Array.from({length:Math.min(3,jobs.length)},run));
        return ok&&!signal.aborted&&pinRequest===q;
    }
    function keepStreaming(q){
        if(pinRequest!==q||q.controller.signal.aborted)return;
        q.streamTimer=setTimeout(async()=>{
            try{await refillStream(q);}finally{keepStreaming(q);}
        },250);
    }
    pages.prepareSong=(song,music,chart,refs=[])=>{
        const dir=normalize(song);
        if(!dir)return 1;
        if(pinRequest?.dir!==dir){
            pages.cancelSong();cancel();
            const unique=keys=>[...new Set(keys)];
            const songFiles=findFiles(song);
            const audio=findFiles(music)[0],cachedChart=findFiles(chart)[0];
            if(!audio||!Module._OpenITGPreparePinnedPack?.()||!pages.pinnedPack)return -1;
            const referenceFiles=unique(refs.flatMap(findFiles));
            const externalFiles=referenceFiles.filter(p=>!normalize(p).startsWith(dir+"/"));
            const chartFiles=[cachedChart,...songFiles.filter(p=>/\.(sm|dwi|ssc|ksf|bms)$/i.test(p))].filter(Boolean);
            const chartKeys=indices(chartFiles,33);
            const allFiles=unique([audio,...chartFiles,...referenceFiles,...songFiles]);
            const coverage=mediaChunkCoverage(m,allFiles);
            const externalCoverage=mediaChunkCoverage(m,externalFiles);
            const allKeys=coverage.count<=32?indices(allFiles,32):[];
            const routeKeys=unique([...screenKeys("ScreenBranchStage"),
                ...screenKeys("ScreenStage"),...screenKeys("ScreenGameplay")]);
            const union=coverage.count<=32?unique([...allKeys,...routeKeys]):null;
            const headTail=(path,n)=>{
                const file=m.files[path];
                if(!file||!file[1])return [];
                const first=Math.floor(file[0]/m.chunkSize),last=Math.floor((file[0]+file[1]-1)/m.chunkSize);
                const count=last-first+1;
                const keys=Array.from({length:Math.min(count,n)},(_,i)=>prefix+(first+i)+".bin");
                if(count>n)keys[n-1]=prefix+last+".bin";
                return keys;
            };
            const streamed=p=>/\.(ogg|mp3|wav|flac|avi|mpg|mpeg|mp4|webm|mov|mkv)$/i.test(p);
            // Complete reservations protect every selected dependency when
            // possible. Larger songs must not evict their own stage assets.
            // Reserve route, chart, decoder headers/tails and non-streamed
            // explicit references before filling remaining slots with media.
            // Do not fill spare fixed slots with an oversized file's
            // body. The rolling reservation owns that data. Keep every
            // non-media dependency and decoder-critical head/tail chunks.
            const mediaFiles=unique([audio,...referenceFiles.filter(streamed),...songFiles.filter(streamed)]);
            const staticFiles=unique([...referenceFiles,...songFiles]).filter(p=>!streamed(p)&&p!==audio);
            const mandatory=unique([...routeKeys,...chartKeys,...indices(staticFiles,33),
                ...headTail(audio,2)]);
            if(mandatory.length>32){
                console.error("Selected static dependencies exceed fixed reservation");
                return -1;
            }
            // Optional decoder head/tail pins must not impose a new fixed
            // media-count restriction. Remaining ranges stay in the shared
            // rolling scheduler, whose capacity is independent of file count.
            const fixed=unique([...mandatory,...headTail(audio,8),
                ...mediaFiles.filter(p=>p!==audio).flatMap(p=>headTail(p,3))]).slice(0,32);
            const keys=union&&union.length<=32?union:fixed;
            const reserved=new Set(keys);
            const reservedIndexes=keys.map(key=>Number(key.slice(prefix.length,-4)));
            const full=coverage.count<=32&&allKeys.every(key=>reserved.has(key));
            // Retain shared dependencies and prefer unused slots. A normal
            // course can keep both songs resident when their union fits.
            const slots=keys.map(key=>residentSlots.indexOf(key));
            const taken=new Set(slots.filter(slot=>slot>=0));
            for(let i=0;i<slots.length;i++)if(slots[i]<0){
                let slot=residentSlots.findIndex((key,j)=>key===null&&!taken.has(j));
                if(slot<0)slot=residentSlots.findIndex((key,j)=>!taken.has(j));
                slots[i]=slot;taken.add(slot);
            }
            const request=pinRequest={dir,keys,slots,full,ready:false,running:false,retry:0,
                controller:new AbortController(),started:performance.now(),
                fetched:0,reused:0,failures:0,streamTimer:null};
            const media=mediaFiles.filter(p=>{
                const file=m.files[p];
                if(!file||!file[1])return false;
                const first=Math.floor(file[0]/m.chunkSize),last=Math.floor((file[0]+file[1]-1)/m.chunkSize);
                return reservedIndexes.filter(i=>i>=first&&i<=last).length!==last-first+1;
            });
            if(media.length){
                if(!Module._OpenITGPrepareStreamPack?.()||!pages.streamPack){
                    pages.cancelSong();return -1;
                }
                if(media.length>pages.streamPack.maxFiles){
                    console.error("Selected media exceeds bounded stream descriptor capacity");
                    pages.cancelSong();return -1;
                }
                request.media=media.map(p=>{
                    const [start,size]=m.files[p];
                    const first=Math.floor(start/m.chunkSize),last=Math.floor((start+size-1)/m.chunkSize);
                    return {path:p,start,size,first,last,primary:p===audio,audio:p===audio||/\.(ogg|mp3|wav|flac)$/i.test(p),
                        cursor:first,observed:performance.now(),rate:0,reads:0,lastRead:-Infinity};
                });
                request.reserved=reserved;
                request.streamConfigured=false;
                io.streamPreparation={capacityBytes:16*m.chunkSize,files:request.media.length,
                    omittedFiles:media.length-request.media.length,loadedChunks:0,
                    gameplayChunks:0,failures:0,ready:false,
                    media:request.media.map(r=>({path:r.path,first:r.first,last:r.last,reads:0,
                        peakIndex:r.first,rewinds:0,loadedChunks:0,gameplayChunks:0}))};
            }
            if(!media.length)delete io.streamPreparation;
            io.songPreparation={dir,coverage:full?"complete-directory":"partial",requiredChunks:coverage.count,
                reservedChunks:keys.length,routeChunks:routeKeys.length,
                reservedRouteChunks:routeKeys.filter(k=>reserved.has(k)).length,
                externalFiles:externalFiles.slice(0,256),externalChunks:externalCoverage.count,
                reservedExternalChunks:reservedIndexes.filter(i=>externalCoverage.contains(i)).length,
                ready:false,bytes:0,reusedChunks:0,failures:0};
        }
        const q=pinRequest;
        if(q.ready)return 1;
        if(q.running||performance.now()<q.retry)return 0;
        q.running=true;
        const signal=q.controller.signal,pack=pages.pinnedPack;
        let next=0;
        const run=async()=>{
            while(!signal.aborted&&next<q.keys.length){
                const i=next++,slot=q.slots[i],key=q.keys[i],index=Number(key.slice(prefix.length,-4));
                if(pack.has(slot,index))continue;
                const wasCached=cache.has(key);
                const loaded=await loadChunk(key,signal,"high");
                if(signal.aborted||pinRequest!==q)return;
                const bytes=cache.get(key);
                if(!loaded||!bytes||!pack.pin(slot,index,bytes)){q.failures++;continue;}
                residentSlots[slot]=key;
                if(wasCached)q.reused++;else q.fetched+=bytes.length;
            }
        };
        Promise.all(Array.from({length:Math.min(3,q.keys.length)},run)).then(async()=>{
            if(signal.aborted||pinRequest!==q)return;
            const fixedReady=q.keys.every((key,i)=>pack.has(q.slots[i],Number(key.slice(prefix.length,-4))));
            q.ready=fixedReady&&(!q.media||await refillStream(q));
            if(signal.aborted||pinRequest!==q)return;
            if(q.media){io.streamPreparation.ready=q.ready;if(q.ready){pages.streamPack.activate();keepStreaming(q);}}
            q.running=false;
            q.retry=performance.now()+500;
            Object.assign(io.songPreparation,{ready:q.ready,bytes:q.fetched,reusedChunks:q.reused,
                failures:q.failures,elapsedMs:performance.now()-q.started});
        });
        return 0;
    };
    pages.prioritize=(screen,song)=>{
        cancel();
        if(screen!=="ScreenGameplay")pages.cancelCourseWarmup();
        // Keep bounded resident bytes available for reuse, but release the
        // completed stage's logical ownership even for a fully pinned song.
        if(pinRequest&&screen.startsWith("ScreenEvaluation"))pages.cancelSong();
        if(pinRequest&&(pinRequest.media||!pinRequest.ready)&&screen!=="ScreenStage"&&screen!=="ScreenGameplay"&&screen!=="ScreenBranchStage"&&
            (screen!=="ScreenSelectMusic"||normalize(song||"")!==pinRequest.dir))
            pages.cancelSong();
        if(screen!=="ScreenSelectMusic"||!song||pinRequest?.dir===normalize(song))return;
        const dir=song.replace(/^\/+|\/+$/g,"")+"/";
        timer=setTimeout(()=>{
            if(Module.gameScreen!=="ScreenSelectMusic")return;
            const files=Object.keys(m.files).filter(p=>p.startsWith(dir)&&!p.slice(dir.length).includes("/"));
            const charts=files.filter(p=>/\.(sm|dwi|ssc)$/i.test(p));
            const graphics=files.filter(p=>/\.(png|jpe?g|gif|bmp)$/i.test(p));
            const audio=files.filter(p=>/\.(ogg|mp3|wav)$/i.test(p));
            const keys=[...new Set([...indices(charts,2),...indices(audio,5),...indices(graphics,3)])].slice(0,8);
            active=new AbortController();
            const controller=active;
            const start=()=>{if(controller.signal.aborted)return;if(running){timer=setTimeout(start,50);return;}warm(keys,controller);};
            start();
        },180);
    };
}
(async () => {
    try {
        Module.setStatus("Initializing filesystem");
        if (!(await isolate())) return;
        const engineReady=loadPagesEngine();
        engineReady.catch(()=>{});
        const response = await fetch("./demo-manifest.json", {cache:"no-cache"});
        if (!response.ok) throw Error("Cannot load static content index");
        let manifest = await response.json();
        if (!/^[a-f0-9]{24}$/.test(manifest.version) || manifest.chunkSize !== 1048576)
            throw Error("Unsupported static content index");
        // Older published manifests omit packSize; retain compatibility.
        const actualSize=Object.values(manifest.files).reduce((end,[offset,size])=>{
            if(!Number.isSafeInteger(offset)||offset<0||!Number.isSafeInteger(size)||size<0||size>2147483647||
               offset+size>2147483647*manifest.chunkSize)throw Error("Invalid static file range");
            return Math.max(end,offset+size);
        },0);
        if(!Number.isSafeInteger(actualSize)||actualSize<0||
           (manifest.packSize!==undefined&&manifest.packSize!==actualSize))
            throw Error("Invalid static pack size");
        manifest.packSize=actualSize;
        let privatePack=null,savePrivateState=null;
        if(new URLSearchParams(location.search).has("private")){
            const local=await import("./private-pack.js");
            privatePack=await local.choosePrivatePack(manifest);
            manifest=privatePack.manifest;
            savePrivateState=local.savePrivateState;
        }
        const themeNames=Object.keys(manifest.files).filter(p=>/^Themes\/[^/]+\/metrics\.ini$/i.test(p))
            .map(p=>p.split("/")[1]);
        const themeParam=new URLSearchParams(location.search).get("theme");
        const requestedTheme=themeNames.find(t=>t.toLowerCase()===themeParam?.toLowerCase())||
            (themeParam!==null?themeNames.find(t=>t.toLowerCase()==="home")||"":"");
        const pages = globalThis.openitgPages = {manifest, privatePack, pending:0, error:null, themeNames, requestedTheme};
        installPrefetch(pages);
        const scope = new URL("./", location.href).pathname;
        const dbName="openitg-pages:"+scope+(privatePack?":private:"+manifest.privateVersion:"");
        const db = await new Promise((resolve, reject) => {
            const open = indexedDB.open(dbName, 1);
            open.onupgradeneeded = () => open.result.createObjectStore("files", {keyPath:"path"});
            open.onsuccess = () => resolve(open.result);
            open.onerror = () => reject(open.error);
        });
        // Published native caches are derived from this exact manifest.
        // Old local cache entries must not shadow them; never discard
        // preferences, profiles, edited charts or unrelated state.
        const hasPublishedCache = !!privatePack || Object.hasOwn(manifest.files, "Cache/index.cache");
        const generatedCache = path => /^Cache\/(?:index\.cache|banners\.cache|(?:Songs|Banners|Courses)\/[0-9]+)$/i.test(path);
        const saved = await new Promise((resolve, reject) => {
            const tx = db.transaction("files", hasPublishedCache ? "readwrite" : "readonly");
            const store = tx.objectStore("files"), req = store.getAll();
            let files = [];
            req.onsuccess = () => {
                for (const f of req.result) {
                    if (hasPublishedCache && generatedCache(f.path) && f.cacheVersion !== manifest.version)
                        store.delete(f.path);
                    else files.push(f);
                }
            };
            tx.oncomplete = () => resolve(files);
            tx.onabort = tx.onerror = () => reject(tx.error || Error("State snapshot failed"));
        });
        db.close();
        const stateFiles = new Map(), stateRows = [];
        for (const f of saved) {
            const bytes = new Uint8Array(await f.data.arrayBuffer());
            stateFiles.set(f.path, bytes);
            stateRows.push(["state", f.path, bytes.length, f.modified]);
        }
        let chain = Promise.resolve();
        Object.assign(pages,{
            stateFiles, stateRows,
            enqueue(type, path, target, bytes) {
                pages.pending++;
                chain = chain.then(async () => {
                    if(privatePack){
                        await savePrivateState(dbName,type,path,target,bytes,
                            generatedCache(path.slice(1))?manifest.version:undefined);
                        return;
                    }
                    let result;
                    const url = "./state" + path.split("/").map(encodeURIComponent).join("/");
                    if (type === 0) result = await fetch(url, {method:"PUT", body:bytes,
                        headers:generatedCache(path.slice(1)) ? {"X-OpenITG-Cache-Version":manifest.version} : {}});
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
        });
        globalThis.openitgPerformance.startup.contentReadyMs=performance.now();
        const engineVersion = await engineReady;
        await pages.beforeNativeStartup();
        Module.setStatus("Compiling game engine…");
        const engine = document.createElement("script");
        engine.src = "./openitg.js?v=" + engineVersion;
        engine.onerror = () => {
            globalThis.openitgPagesError = "Engine script failed to load";
            Module.launchError(globalThis.openitgPagesError);
        };
        document.body.appendChild(engine);
    } catch (e) {
        globalThis.openitgPagesError = String(e);
        Module.printErr(globalThis.openitgPagesError);
        Module.launchError("Cannot launch: " + e.message);
    }
})();
