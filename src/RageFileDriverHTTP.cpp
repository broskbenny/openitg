/* Browser content and state backend for the original RageFileManager.
 * Read only the manifest at mount time. File reads request bounded ranges;
 * writes target the separate server-side state overlay, never original data.
 */
#include "global.h"
#include "RageFile.h"
#include "RageFileDriver.h"
#include "RageUtil.h"
#include "RageUtil_FileDB.h"
#include "RageThreads.h"
#include <emscripten.h>
#include <pthread.h>
#include <stdint.h>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <limits.h>

namespace {
const int RANGE_BYTES = 256 * 1024;
const int MAX_STATE_BYTES = 32 * 1024 * 1024;
bool g_pages = false;
char g_pagesVersion[64] = {0};
int g_pagesChunkSize = 0;
// Wasm's per-file RageFile offsets remain signed 32-bit. A static pack
// aggregates many files, so carry its absolute positions as exact 64-bit
// integers (double at the JS ABI, bounded by signed 32-bit chunk tags).
double g_pagesPackSize = 0;
// Private chunks are local Blob URLs, never service-worker virtual routes.
// A fixed-size URL table in shared native memory is readable in pthreads.
const int PRIVATE_URL_STRIDE = 128;
char *g_privateURLs = NULL;
int g_privateStart = 0, g_privateCount = 0;
char g_publicVersion[64] = {0};
double g_publicPackSize = 0;

// One bounded, immutable-chunk exchange shared by Window and pthreads.
// Keep the existing per-realm LRU for collision/contended-slot fallback.
// Slot locks are try-only: never wait on another realm or hold a lock
// during an HTTP request, allocation, decoder call or browser callback.
const int SHARED_PACK_SLOTS = 16;
const int SHARED_PACK_CHUNK = 1048576;
const int SHARED_PACK_STATS = 13;
alignas(4) int32_t sharedPackControl[SHARED_PACK_SLOTS*3 + SHARED_PACK_STATS];
// Allocate only for the Pages backend, before any native pack reader is
// started. A static 16 MiB array would exceed the linker's initial memory.
// The allocation is owned by the page/engine lifetime: never resize or
// free it while any JS realm can retain a view of its address.
unsigned char *sharedPackBytes = NULL;

// One selected-song reservation, separate from evictable caches. Allocate
// lazily on the main thread, never move/free while a pthread can see it.
// The only writer is Window, before gameplay; readers use a sequence check
// so concurrent reads never contend with one another or return torn data.
const int PIN_PACK_SLOTS = 32;
alignas(4) int32_t pinnedPackControl[PIN_PACK_SLOTS*2+2];
unsigned char *pinnedPackBytes = NULL;

// A separate rolling reservation for media exceeding the fixed song pins.
const int STREAM_PACK_SLOTS = 16;
const int STREAM_PACK_FILES = 128;
alignas(4) int32_t streamPackControl[STREAM_PACK_SLOTS*2+2+STREAM_PACK_FILES*6+4];
unsigned char *streamPackBytes = NULL;

EM_JS(void, BrowserInitPinnedPack, (int32_t *control, unsigned char *storage,
                                   int slots, int chunkSize, double packSize, int files), {
    const streaming=files>0;
    const name=streaming?"openitgStreamPack":"openitgPinnedPack";
    if (!storage || globalThis[name]) return;
    if (!(HEAPU8.buffer instanceof SharedArrayBuffer)) return;
    const words=new Int32Array(HEAPU8.buffer,control,slots*2+2+(streaming?files*6+4:0));
    const data=new Uint8Array(HEAPU8.buffer,storage,slots*chunkSize);
    const main=typeof Window!=="undefined";
    const length=index=>Number.isSafeInteger(index)&&index>=0?
        Math.max(0,Math.min(chunkSize,packSize-index*chunkSize)):0;
    function has(slot,index) {
        return slot>=0&&slot<slots&&Atomics.load(words,slot*2+1)===index+1&&
            !(Atomics.load(words,slot*2)&1);
    }
    function pin(slot,index,bytes) {
        const size=length(index);
        if(!main||!Number.isInteger(slot)||slot<0||slot>=slots||
           !size||bytes.length!==size+1||bytes[0]!==1)return false;
        if(has(slot,index))return true;
        const h=slot*2;
        Atomics.add(words,h,1);
        Atomics.store(words,h+1,0);
        data.set(bytes.subarray(1),slot*chunkSize);
        Atomics.store(words,h+1,index+1);
        Atomics.add(words,h,1);
        return true;
    }
    function read(index,offset,count,dest) {
        if(offset<0||count<=0||offset+count>length(index)||
           dest<0||dest+count>HEAPU8.length)return false;
        for(let slot=0;slot<slots;slot++){
            const h=slot*2,seq=Atomics.load(words,h);
            if((seq&1)||Atomics.load(words,h+1)!==index+1)continue;
            HEAPU8.set(data.subarray(slot*chunkSize+offset,slot*chunkSize+offset+count),dest);
            if(Atomics.load(words,h)!==seq)continue;
            Atomics.add(words,slots*2+(main?0:1),1);
            return true;
        }
        return false;
    }
    const base=slots*2+2,meta=base+files*6;
    function configure(ranges){
        if(!streaming||!main||ranges.length>files)return false;
        // The small descriptor lock never spans a copy or I/O operation.
        for(let i=0;i<files;i++)if(Atomics.compareExchange(words,base+i*6,0,1)!==0){
            for(let j=0;j<i;j++)Atomics.store(words,base+j*6,0);
            return false;
        }
        try{
            Atomics.store(words,meta,0);
            // Reserve a new identity even when a retry selects the same
            // file offsets. Old decoders must never advance its cursor
            // or signal a fault against the replacement song.
            const epoch=(Atomics.load(words,meta+3)+1)&0x7fffffff;
            Atomics.store(words,meta+3,epoch||1);
            Atomics.store(words,meta+1,0);
            Atomics.store(words,meta+2,ranges.length);
            for(let i=0;i<files;i++){
                const h=base+i*6,r=ranges[i];
                const start=r?Math.floor(r[0]/chunkSize)+1:0;
                Atomics.store(words,h+1,start);
                Atomics.store(words,h+2,r?r[0]%chunkSize:0);
                Atomics.store(words,h+3,r?Math.floor((r[0]+r[1]-1)/chunkSize)+1:0);
                Atomics.store(words,h+4,start);
                Atomics.store(words,h+5,0);
            }
        }finally{for(let i=0;i<files;i++)Atomics.store(words,base+i*6,0);}
        return true;
    }
    function note(fileStart,index,boundEpoch=0){
        if(!streaming||fileStart<0||!Atomics.load(words,meta))return 0;
        const epoch=Atomics.load(words,meta+3);
        if(!epoch||(boundEpoch&&boundEpoch!==epoch))return 0;
        const tag=Math.floor(fileStart/chunkSize)+1,offset=fileStart%chunkSize;
        for(let i=0;i<Atomics.load(words,meta+2);i++){
            const h=base+i*6;
            if(Atomics.load(words,h+1)!==tag||Atomics.load(words,h+2)!==offset)continue;
            if(Atomics.compareExchange(words,h,0,1)!==0)
                return Atomics.load(words,meta)&&Atomics.load(words,meta+3)===epoch?epoch:0;
            try{
                if(!Atomics.load(words,meta)||Atomics.load(words,meta+3)!==epoch)return 0;
                if(Atomics.load(words,h+1)!==tag||Atomics.load(words,h+2)!==offset)continue;
                const end=Atomics.load(words,h+3),old=Atomics.load(words,h+4);
                // Ignore isolated decoder end-of-file probes. A subsequent
                // sequential read advances the real playback cursor.
                if(index+1>=tag&&index+1<=end&&!(index+1===end&&old<end-2))
                    Atomics.store(words,h+4,index+1);
                Atomics.add(words,h+5,1);
                return epoch;
            }finally{Atomics.store(words,h,0);}
        }
        return 0;
    }
    function cursors(){
        return Array.from({length:Atomics.load(words,meta+2)},(_,i)=>({index:Atomics.load(words,base+i*6+4)-1,reads:Atomics.load(words,base+i*6+5)>>>0}));
    }
    // Never synchronously fetch a protected audio range: the sound decode
    // thread may own a mutex also needed by the Window. A depleted reserve
    // is an explicit failed attempt, not an EOF or a scoreable silent gap.
    const pinned=globalThis[name]={pin,has,read,configure,note,cursors,maxFiles:files,
        tags:()=>Array.from({length:slots},(_,i)=>Atomics.load(words,i*2+1)-1),
        activate(){if(streaming&&main)Atomics.store(words,meta,1);},
        cancel(){if(streaming&&main){Atomics.store(words,meta,0);Atomics.store(words,meta+1,0);}},
        active(){return streaming&&Atomics.load(words,meta)!==0;},
        fail(epoch){
            if(!streaming||!epoch)return;
            // Publish the fault identity, not an unqualified boolean.
            // A racing old decoder cannot overwrite a newer fault.
            while(Atomics.load(words,meta)&&Atomics.load(words,meta+3)===epoch){
                const prior=Atomics.load(words,meta+1);
                if(prior===epoch)return;
                if(!Atomics.load(words,meta)||Atomics.load(words,meta+3)!==epoch)return;
                if(Atomics.compareExchange(words,meta+1,prior,epoch)===prior)return;
            }
        },
        fault(){return streaming&&!!Atomics.load(words,meta)&&
            Atomics.load(words,meta+1)===Atomics.load(words,meta+3);},
        snapshot(){
        return {slots,capacityBytes:slots*chunkSize,
            mainHits:Atomics.load(words,slots*2)>>>0,
            workerHits:Atomics.load(words,slots*2+1)>>>0};
    }};
    if(main&&globalThis.openitgPages)globalThis.openitgPages[streaming?"streamPack":"pinnedPack"]=pinned;
});

EM_JS(void, BrowserInitSharedPack, (int32_t *control, unsigned char *storage,
                                    int slots, int chunkSize, double packSize, const char *version), {
    if (!storage || globalThis.openitgSharedPack) return;
    if (typeof SharedArrayBuffer === "undefined" || !(HEAPU8.buffer instanceof SharedArrayBuffer)) return;
    // Fixed addresses and fixed-length views into shared Wasm memory remain
    // valid across growth. Destination copies use the current heap view.
    const words = new Int32Array(HEAPU8.buffer, control, slots*3+13);
    const data = new Uint8Array(HEAPU8.buffer, storage, slots*chunkSize);
    const main = typeof Window !== "undefined";
    const stats = slots*3;
    const names = ["mainHits","workerHits","workerFromMain","workerFromPrefetch",
                   "mainFromWorker","mainPublished","workerPublished","contended",
                   "workerNetworkMisses","workerNetworkWaitMs",
                   "workerVideoNetworkMisses","workerVideoNetworkWaitMs","workerNonVideoNetworkMisses"];
    const bump = (i,n=1) => Atomics.add(words, stats+i, n);
    const expected = index => Number.isSafeInteger(index) && index>=0 ?
        Math.max(0,Math.min(chunkSize,packSize-index*chunkSize)) : 0;
    function publish(index,bytes,source) {
        const length=expected(index);
        if (!length || bytes.length!==length+1 || bytes[0]!==1 ||
            (source!==1 && source!==2 && source!==3)) return false;
        const slot=index%slots, h=slot*3;
        if (Atomics.compareExchange(words,h,0,1)!==0) {bump(7);return false;}
        try {
            if (Atomics.load(words,h+1)===index+1) return true;
            // Hide the old tag before replacing bytes; publish only once
            // the entire validated chunk has been copied.
            Atomics.store(words,h+1,0);
            data.set(bytes.subarray(1),slot*chunkSize);
            Atomics.store(words,h+2,source);
            Atomics.store(words,h+1,index+1);
            bump(main?5:6);
            return true;
        } finally {Atomics.store(words,h,0);}
    }
    function read(index,offset,length,dest) {
        if (offset<0 || length<=0 || offset+length>expected(index) ||
            dest<0 || dest+length>HEAPU8.length) return false;
        const slot=index%slots,h=slot*3;
        if (Atomics.compareExchange(words,h,0,1)!==0) {bump(7);return false;}
        let source;
        try {
            if (Atomics.load(words,h+1)!==index+1) return false;
            source=Atomics.load(words,h+2);
            const from=slot*chunkSize+offset;
            HEAPU8.set(data.subarray(from,from+length),dest);
        } finally {Atomics.store(words,h,0);}
        bump(main?0:1);
        if (!main && source!==3) {bump(2);if(source===2)bump(3);}
        if (main && source===3) bump(4);
        return true;
    }
    const shared = globalThis.openitgSharedPack = {
        publish,read,
        workerNetwork(ms,video) {
            const elapsed=Math.max(0,Math.round(ms));
            bump(8);bump(9,elapsed);
            if(video){bump(10);bump(11,elapsed);}
            else bump(12);
        },
        snapshot() {
            const result={slots,capacityBytes:slots*chunkSize};
            for(let i=0;i<names.length;i++)result[names[i]]=Atomics.load(words,stats+i)>>>0;
            return result;
        }
    };
    if (main && globalThis.openitgPages) {
        globalThis.openitgPages.sharedPack=shared;
        // Transfer the pre-runtime asynchronous warmup without refetching.
        const prefix="packs/"+UTF8ToString(version)+"/";
        for(const [key,bytes] of (globalThis.openitgStaticChunks||new Map())) {
            if(key.startsWith(prefix)&&key.endsWith(".bin"))
                publish(Number(key.slice(prefix.length,-4)),bytes,2);
        }
    }
});

// Synchronous XHR bypasses service workers. Pages reads actual immutable
// static pack files; only asynchronous persistence uses the service worker.
EM_JS(int, BrowserPagesInfo, (char *version, int length, double *packSize), {
    const p = globalThis.openitgPages;
    if (!p) return 0;
    if (!/^[a-f0-9]{24}$/.test(p.manifest.version) ||
        p.manifest.chunkSize !== 1048576 ||
        !Number.isSafeInteger(p.manifest.packSize) ||
        p.manifest.packSize < 0 || p.manifest.packSize > 2147483647 * p.manifest.chunkSize) return -1;
    HEAPF64[packSize>>3] = p.manifest.packSize;
    stringToUTF8(p.manifest.version, version, length);
    return p.manifest.chunkSize;
});

EM_JS(int, BrowserPrivateInfo, (char *version, int length, double *size, int *start), {
    const p = globalThis.openitgPages?.privatePack;
    if(!p)return 0;
    if(!/^[a-f0-9]{24}$/.test(p.publicVersion)||!Number.isSafeInteger(p.publicBytes)||
       !Number.isSafeInteger(p.start)||p.start!==Math.ceil(p.publicBytes/1048576)||
       !Array.isArray(p.urls)||!p.urls.length||p.urls.length>8192)return -1;
    stringToUTF8(p.publicVersion,version,length);
    HEAPF64[size>>3]=p.publicBytes;HEAP32[start>>2]=p.start;
    return p.urls.length;
});
EM_JS(int, BrowserPrivateURLs, (char *table, int count, int stride), {
    const urls=globalThis.openitgPages?.privatePack?.urls;
    if(!urls||urls.length!==count)return 0;
    for(let i=0;i<count;i++){
        const url=urls[i];
        if(typeof url!=="string"||!url.startsWith("blob:")||lengthBytesUTF8(url)>=stride)return 0;
        stringToUTF8(url,table+i*stride,stride);
    }
    return 1;
});

EM_JS(int, BrowserPagesStateRead, (const char *path, void *dest, int length), {
    const bytes = globalThis.openitgPages.stateFiles.get(UTF8ToString(path).slice(1));
    if (!bytes || bytes.length !== length) return 0;
    HEAPU8.set(bytes, dest);
    return 1;
});

EM_JS(void, BrowserPagesReleaseSnapshot, (), {
    globalThis.openitgPages.stateFiles.clear();
});

EM_JS(void, BrowserPagesPersist, (int type, const char *path, const char *target,
                                  const void *data, int count), {
    globalThis.openitgPages.enqueue(type, UTF8ToString(path),
        target ? UTF8ToString(target) : "", type === 0 ? HEAPU8.slice(data, data + count) : null);
});

EM_JS(int, BrowserReadPagesRangeJS, (const char *version, int chunkSize,
                                     double packSize, double start, int count, void *dest, int sharedOnly, double fileStart, int *protectedRead,
                                     int videoRead, const char *privateURLs, int privateStart, int privateCount, int stride,
                                     const char *publicVersion, double publicSize), {
    try {
        const cache = globalThis.openitgStaticChunks || (globalThis.openitgStaticChunks = new Map());
        const prefix = "packs/" + UTF8ToString(version) + "/";
        const main = typeof Window !== "undefined";
        const pages = main ? globalThis.openitgPages : null;
        const shared = globalThis.openitgSharedPack;
        const pinned = globalThis.openitgPinnedPack;
        const stream = globalThis.openitgStreamPack;
        if(!Number.isSafeInteger(start)||start<0||count<0||start+count>packSize)return -1;
        let done = 0;
        while (done < count) {
            const absolute = start + done, index = Math.floor(absolute / chunkSize);
            const key = prefix + index + ".bin";
            const expected = Math.min(chunkSize,packSize-index*chunkSize);
            const relative=absolute%chunkSize;
            const requested=Math.min(count-done,expected-relative);
            if(requested<=0)return -1;
            let bytes = sharedOnly ? null : cache.get(key);
            if(!sharedOnly)pages?.noteChunkRead?.(key,bytes);
            const boundEpoch=protectedRead?HEAP32[protectedRead>>2]:0;
            const epoch=sharedOnly?0:(stream?.note(fileStart,index,boundEpoch)??0);
            const protectedNow=epoch>0;
            if(protectedNow&&protectedRead)HEAP32[protectedRead>>2]=epoch;
            if(!sharedOnly&&(pinned?.read(index,relative,requested,dest+done)||
                stream?.read(index,relative,requested,dest+done))) {
                done+=requested;
                continue;
            }
            if (bytes) cache.delete(key);
            else {
                // A shared hit copies just the requested range, avoiding
                // both a network request and a second whole-chunk allocation.
                if(shared?.read(index,relative,requested,dest+done)) {
                    done+=requested;
                    continue;
                }
                if(sharedOnly)return -1;
                // Audio must always remain protected: a sync I/O call on a
                // sound decoder could hold a mutex that the render thread
                // needs. Video is different: its first frame is prepared
                // before gameplay, then its independent movie decoder may
                // read missing ranges off-thread. The fixed rolling reserve
                // cannot contain every header/body of a many-movie chart.
                // Do not fail a playable song for an optional video miss,
                // or let video fallbacks fetch on the gameplay render thread.
                if(protectedNow) {
                    if(!videoRead) {stream.fail(epoch);return -1;}
                    if(main&&Module.gameScreen==="ScreenGameplay")return -1;
                }
                // A retired decoder cannot request network data belonging
                // to an old reservation. This is still enforced for video.
                if(!protectedNow&&protectedRead&&HEAP32[protectedRead>>2])return -1;
                const started = performance.now();
                const xhr = new XMLHttpRequest();
                let url=key;
                if(privateURLs){
                    if(index<privateStart)url="packs/"+UTF8ToString(publicVersion)+"/"+index+".bin";
                    else{
                        const i=index-privateStart;
                        if(i<0||i>=privateCount)return -1;
                        url=UTF8ToString(privateURLs+i*stride);
                    }
                }
                xhr.open("GET", url, false);
                const worker = typeof Window === "undefined";
                if (worker) xhr.responseType = "arraybuffer";
                else xhr.overrideMimeType("text/plain; charset=x-user-defined");
                xhr.send(null);
                if (main) {
                    const io=globalThis.openitgPerformance?.io;
                    if(io) {
                        const elapsed=performance.now()-started;
                        io.mainMisses++;io.mainWaitMs+=elapsed;
                        io.maxMainWaitMs=Math.max(io.maxMainWaitMs,elapsed);
                        if(videoRead&&Module.gameScreen!=="ScreenGameplay"){
                            io.videoStageNetworkMisses=(io.videoStageNetworkMisses||0)+1;
                            io.videoStageNetworkWaitMs=(io.videoStageNetworkWaitMs||0)+elapsed;
                        }
                        pages?.noteScreenMiss?.(index,elapsed,fileStart,absolute,requested);
                        if(Module.gameScreen==="ScreenGameplay") {
                            io.mainGameplayMisses++;io.mainGameplayWaitMs+=elapsed;
                        }
                    }
                 }
                if (!main) shared?.workerNetwork(performance.now()-started,videoRead);
                if (xhr.status !== 200) return -1;
                if (worker) bytes = new Uint8Array(xhr.response);
                else {
                    const text = xhr.responseText;
                    bytes = new Uint8Array(text.length);
                    for (let i = 0; i < text.length; i++) bytes[i] = text.charCodeAt(i) & 255;
                }
                if(privateURLs&&index===privateStart-1&&bytes[0]===1&&
                   bytes.length===publicSize-index*chunkSize+1&&bytes.length<expected+1){
                    const padded=new Uint8Array(expected+1);padded.set(bytes);bytes=padded;
                }
                // The pack's first byte is an ASCII sentinel, not payload.
                // This prevents XHR's text decoder from interpreting a BOM.
                if (expected<=0 || bytes[0] !== 1 || bytes.length !== expected+1) return -1;
                shared?.publish(index,bytes,main?1:3);
            }
            cache.set(key, bytes);
            while (cache.size > 24) cache.delete(cache.keys().next().value);
            const offset = absolute % chunkSize + 1;
            const length = Math.min(count - done, bytes.length - offset);
            if (length <= 0) return -1;
            HEAPU8.set(bytes.subarray(offset, offset + length), dest + done);
            done += length;
        }
        return count;
    } catch (e) { console.error("OpenITG static pack read failed", e); return -1; }
});

int BrowserReadPagesRange(const char *version, int chunkSize, double packSize,
                          double start, int count, void *dest, int sharedOnly = 0, double fileStart = -1, int *protectedRead = NULL, int videoRead = 0)
{
    if (sharedPackBytes)
        BrowserInitSharedPack(sharedPackControl, sharedPackBytes, SHARED_PACK_SLOTS,
                              chunkSize, packSize, version);
    unsigned char *pinned = __atomic_load_n(&pinnedPackBytes, __ATOMIC_ACQUIRE);
    if(pinned)
        BrowserInitPinnedPack(pinnedPackControl,pinned,PIN_PACK_SLOTS,chunkSize,packSize,0);
    unsigned char *stream=__atomic_load_n(&streamPackBytes,__ATOMIC_ACQUIRE);
    if(stream)BrowserInitPinnedPack(streamPackControl,stream,STREAM_PACK_SLOTS,chunkSize,packSize,STREAM_PACK_FILES);
    return BrowserReadPagesRangeJS(version, chunkSize, packSize, start, count, dest, sharedOnly,fileStart,protectedRead,videoRead,
        g_privateURLs,g_privateStart,g_privateCount,PRIVATE_URL_STRIDE,g_publicVersion,g_publicPackSize);
}

// Diagnostics-only, bounded actual pthread read. The worker must use the
// production shared-hit path and is not allowed to fall back to HTTP or
// a private LRU. Poll asynchronously; never join a worker on the Window.
EM_JS(int, BrowserSharedProbeEnabled, (), {
    return typeof Window !== "undefined" && !!globalThis.openitgPages &&
        new URLSearchParams(location.search).has("diagnostics");
});
struct SharedPackProbe { double start; int count; uint32_t expected; };
int32_t sharedPackProbeStatus = 0;
void *RunSharedPackProbe(void *arg)
{
    const SharedPackProbe probe = *static_cast<SharedPackProbe *>(arg);
    delete static_cast<SharedPackProbe *>(arg);
    unsigned char bytes[4096];
    const int got = BrowserReadPagesRange(g_pagesVersion, g_pagesChunkSize, g_pagesPackSize,
                                         probe.start, probe.count, bytes, 1);
    uint32_t hash = 2166136261u;
    if (got == probe.count) {
        for (int i=0; i<got; ++i) hash = (hash ^ bytes[i])*16777619u;
    }
    __atomic_store_n(&sharedPackProbeStatus,
        got == probe.count && hash == probe.expected ? 1 : -2, __ATOMIC_RELEASE);
    return NULL;
}

// Transfer a length-checked NUL-delimited manifest into Wasm memory.
// No asset bytes are read here. JSON is parsed by the browser.
EM_JS(int, BrowserManifestSize, (), {
	try {
        const p = globalThis.openitgPages;
        let rows;
        if (p) rows = p.manifest.rows.concat(p.stateRows);
        else {
            const xhr = new XMLHttpRequest();
            xhr.open('GET', 'api/manifest', false);
            xhr.send(null);
            if (xhr.status !== 200) return -1;
            rows = JSON.parse(xhr.responseText);
        }
		const fields = [];
		for (const row of rows) {
			if (!Array.isArray(row) || (row[0] !== 'content' && row[0] !== 'state') ||
			    typeof row[1] !== 'string' || row[1].includes(String.fromCharCode(0))) continue;
			if (row[2] !== null && (!Number.isSafeInteger(row[2]) || row[2] < 0 || row[2] > 2147483647)) continue;
			const parts = row[1].split('/');
			if (parts.some(p => !p || p === '.' || p === '..' || p.includes(String.fromCharCode(92)))) continue;
            const offset = p && row[0] === 'content' && row[2] !== null ?
                p.manifest.files[row[1]]?.[0] : 0;
            if (!Number.isSafeInteger(offset) || offset < 0 ||
                (p && row[0] === 'content' && row[2] !== null &&
                 (p.manifest.files[row[1]]?.[1] !== row[2] || offset + row[2] > p.manifest.packSize))) return -1;
            fields.push(row[0], row[1], String(row[2] === null ? -1 : row[2]),
                        String(Math.trunc(Number(row[3]) || 0) % 2147483647), String(offset));
		}
		const bytes = new TextEncoder().encode(fields.length ? fields.join(String.fromCharCode(0)) + String.fromCharCode(0) : '');
		globalThis.openitgManifestBytes = bytes;
		return bytes.length;
	} catch (e) {
		console.error('OpenITG manifest request failed', e);
		return -1;
	}
});

EM_JS(int, BrowserManifestRead, (char *dest, int length), {
	const bytes = globalThis.openitgManifestBytes;
	if (!bytes || bytes.length !== length) return -1;
	HEAPU8.set(bytes, dest);
	delete globalThis.openitgManifestBytes;
	return length;
});

EM_JS(int, BrowserReadRange, (const char *path, int state, int offset, int count, int size, void *dest), {
	try {
		const url = (state ? 'state' : 'content') + UTF8ToString(path).split('/').map(encodeURIComponent).join('/');
		const xhr = new XMLHttpRequest();
		xhr.open('GET', url, false);
		xhr.setRequestHeader('Range', 'bytes=' + offset + '-' + (offset + count - 1));
		// Workers can use binary synchronous XHR. Main-thread XHR requires
		// the byte-preserving legacy text encoding for synchronous reads.
		const worker = typeof Window === 'undefined';
		if (worker) xhr.responseType = 'arraybuffer';
		else xhr.overrideMimeType('text/plain; charset=x-user-defined');
		xhr.send(null);
		if (xhr.status !== 206 ||
		    xhr.getResponseHeader('Content-Range') !== 'bytes ' + offset + '-' + (offset + count - 1) + '/' + size)
			return -1;
		if (worker) {
			const bytes = new Uint8Array(xhr.response);
			if (bytes.length !== count) return -1;
			HEAPU8.set(bytes, dest);
		} else {
			let data = xhr.responseText;
			// XHR's text decoder can override x-user-defined when the
			// bytes begin with a Unicode BOM, stripping or corrupting
			// binary data. Retry as ASCII base64 in that case.
			if (data.length !== count) {
				const retry = new XMLHttpRequest();
				retry.open('GET', url + '?encoding=base64', false);
				retry.setRequestHeader('Range', 'bytes=' + offset + '-' + (offset + count - 1));
				retry.send(null);
				if (retry.status !== 200 ||
				    retry.getResponseHeader('X-OpenITG-Content-Range') !== 'bytes ' + offset + '-' + (offset + count - 1) + '/' + size)
					return -1;
				data = atob(retry.responseText);
				if (data.length !== count) return -1;
			}
			for (let i = 0; i < count; ++i) HEAPU8[dest + i] = data.charCodeAt(i) & 255;
		}
		return count;
	} catch (e) {
		console.error('OpenITG range read failed', e);
		return -1;
	}
});

EM_JS(int, BrowserPutState, (const char *path, const void *data, int count), {
	try {
		const xhr = new XMLHttpRequest();
		xhr.open('PUT', 'state' + UTF8ToString(path).split('/').map(encodeURIComponent).join('/'), false);
		xhr.setRequestHeader('Content-Type', 'application/octet-stream');
		xhr.send(HEAPU8.slice(data, data + count));
		return xhr.status === 204 ? 1 : 0;
	} catch (e) { console.error('OpenITG state write failed', e); return 0; }
});

EM_JS(int, BrowserDeleteState, (const char *path), {
	try {
		const xhr = new XMLHttpRequest();
		xhr.open('DELETE', 'state' + UTF8ToString(path).split('/').map(encodeURIComponent).join('/'), false);
		xhr.send(null);
		return xhr.status === 204 ? 1 : 0;
	} catch (e) { return 0; }
});

EM_JS(int, BrowserMoveState, (const char *oldPath, const char *newPath), {
	try {
		const xhr = new XMLHttpRequest();
		xhr.open('POST', 'api/move', false);
		xhr.setRequestHeader('Content-Type', 'application/json');
		xhr.send(JSON.stringify({from: UTF8ToString(oldPath).slice(1), to: UTF8ToString(newPath).slice(1)}));
		return xhr.status === 204 ? 1 : 0;
	} catch (e) { return 0; }
});

CString Key(CString path)
{
	while (path.size() > 1 && path[path.size()-1] == '/') path.erase(path.size()-1);
	if (path.empty()) path = "/";
	path.MakeLower();
	return path;
}

struct Entry
{
	CString path;
	int size, hash;
    int64_t packOffset;
	bool state;
	Entry(): size(-1), hash(0), packOffset(0), state(false) {}
	Entry(const CString &p, int s, int h, bool st, int64_t offset = 0):
        path(p), size(s), hash(h), packOffset(offset), state(st) {}
};

typedef map<CString, Entry> Children;
typedef map<CString, Children> DirectoryIndex;

void AddEntry(DirectoryIndex &index, Entry entry)
{
	while (entry.path != "/" && !entry.path.empty()) {
		const CString parent = Dirname(entry.path);
		Children &children = index[Key(parent)];
		const CString name = Key(Basename(entry.path));
		if (children.find(name) == children.end() || entry.size >= 0)
			children[name] = entry;
		entry.path = parent;
		while (entry.path.size() > 1 && entry.path[entry.path.size()-1] == '/')
			entry.path.erase(entry.path.size()-1);
		entry.size = -1;
		entry.hash = 0;
	}
}

bool Lookup(const DirectoryIndex &index, const CString &path, Entry &out)
{
	DirectoryIndex::const_iterator dir = index.find(Key(Dirname(path)));
	if (dir == index.end()) return false;
	Children::const_iterator file = dir->second.find(Key(Basename(path)));
	if (file == dir->second.end()) return false;
	out = file->second;
	return true;
}

class BrowserFilenameDB : public FilenameDB
{
	DirectoryIndex m_content, m_state;
	RageMutex m_metadata, m_mutation;
    typedef map<CString, vector<unsigned char> > PageFiles;
    PageFiles m_pagesFiles;
    struct PageMutation {
        int type;
        CString path, target;
        vector<unsigned char> data;
        PageMutation(int t, const CString &p, const CString &to = ""):
            type(t), path(p), target(to) {}
    };
    vector<PageMutation> m_pending;

	void Merge(FileSet &fs, const DirectoryIndex &index, const CString &dir)
	{
		DirectoryIndex::const_iterator it = index.find(Key(dir));
		if (it == index.end()) return;
		for (Children::const_iterator c = it->second.begin(); c != it->second.end(); ++c) {
			const Entry &e = c->second;
			File f(Basename(e.path));
			f.dir = e.size < 0;
			f.size = e.size;
			f.hash = e.hash;
			fs.files.erase(f);
			fs.files.insert(f);
		}
	}

protected:
	void PopulateFileSet(FileSet &fs, const CString &dir)
	{
		LockMut(m_metadata);
		Merge(fs, m_content, dir);
		Merge(fs, m_state, dir);
	}

public:
	BrowserFilenameDB(): m_metadata("Browser metadata"), m_mutation("Browser state writes") {}

	bool Reload()
	{
		const int len = BrowserManifestSize();
		if (len < 0) return false;
		vector<char> buffer(size_t(len) + 1, '\0');
		if (BrowserManifestRead(&buffer[0], len) != len) return false;
		const char *p = &buffer[0], *end = p + len;
		DirectoryIndex content, state;
		while (p < end) {
			const char *fields[5];
			for (int i = 0; i < 5; ++i) {
				if (p >= end) return false;
				fields[i] = p;
				const char *zero = static_cast<const char *>(memchr(p, 0, end-p));
				if (!zero) return false;
				p = zero + 1;
			}
			const bool st = strcmp(fields[0], "state") == 0;
			Entry e(CString("/") + fields[1], atoi(fields[2]), atoi(fields[3]), st, strtoll(fields[4], NULL, 10));
            if (g_pages && st && e.size >= 0) {
                vector<unsigned char> &data = m_pagesFiles[e.path];
                data.resize(e.size);
                if (!BrowserPagesStateRead(e.path, data.empty() ? NULL : &data[0], e.size))
                    return false;
            }
			AddEntry(st ? state : content, e);
		}
		{
			LockMut(m_metadata);
			m_content.swap(content);
			m_state.swap(state);
		}
        if (g_pages) BrowserPagesReleaseSnapshot();
		FlushDirCache();
		return true;
	}

    int ReadPagesState(const CString &path, int start, int count, void *dest)
    {
        LockMut(m_mutation);
        PageFiles::const_iterator it = m_pagesFiles.find(path);
        if (it == m_pagesFiles.end() || start < 0 || count < 0 ||
            size_t(start) + count > it->second.size()) return -1;
        if (count) memcpy(dest, &it->second[start], count);
        return count;
    }

    void FlushPagesState()
    {
        if (!g_pages) return;
        // Move pending operations out under the native lock. The main
        // browser thread schedules persistence without waiting for JS I/O.
        vector<PageMutation> pending;
        {
            LockMut(m_mutation);
            pending.swap(m_pending);
        }
        for (size_t i = 0; i < pending.size(); ++i) {
            const PageMutation &p = pending[i];
            BrowserPagesPersist(p.type, p.path, p.target,
                p.data.empty() ? NULL : &p.data[0], p.data.size());
        }
    }

	bool Find(const CString &path, Entry &entry)
	{
		LockMut(m_metadata);
		return Lookup(m_state, path, entry) || Lookup(m_content, path, entry);
	}

	CString CanonicalPath(const CString &path)
	{
		vector<CString> parts;
		split(path, "/", parts, true);
		CString result;
		for (unsigned i = 0; i < parts.size(); ++i) {
			result += "/" + parts[i];
			Entry e;
			if (Find(result, e)) result = e.path;
		}
		return result.empty() ? CString("/") : result;
	}

	bool Save(const CString &path, const vector<unsigned char> &data)
	{
		LockMut(m_mutation);
        if (g_pages) {
            m_pagesFiles[path] = data;
            m_pending.push_back(PageMutation(0, path));
            m_pending.back().data = data;
        } else if (!BrowserPutState(path, data.empty() ? NULL : &data[0], data.size())) return false;
		{
			LockMut(m_metadata);
			AddEntry(m_state, Entry(path, data.size(), int(time(NULL)), true));
		}
		FlushDirCache();
		return true;
	}

	bool RemoveState(const CString &path)
	{
		LockMut(m_mutation);
		Entry e;
		{
			LockMut(m_metadata);
			if (!Lookup(m_state, path, e)) return false;
		}
        if (g_pages) {
            if (e.size < 0) {
                const CString prefix = e.path + "/";
                for (PageFiles::const_iterator it = m_pagesFiles.begin(); it != m_pagesFiles.end(); ++it)
                    if (it->first.compare(0, prefix.size(), prefix) == 0) return false;
            }
            m_pagesFiles.erase(e.path);
            m_pending.push_back(PageMutation(1, e.path));
        } else if (!BrowserDeleteState(e.path)) return false;
		{
			LockMut(m_metadata);
			m_state[Key(Dirname(e.path))].erase(Key(Basename(e.path)));
			if (e.size < 0) m_state.erase(Key(e.path));
		}
		FlushDirCache();
		return true;
	}

	bool MoveState(const CString &oldPath, const CString &newPath)
	{
		LockMut(m_mutation);
		Entry e;
		{
			LockMut(m_metadata);
			if (!Lookup(m_state, oldPath, e)) return false;
		}
        const CString target = CanonicalPath(newPath);
        if (e.path == target) return true;
        // Atomic state-file replacement is the common native INI/profile
        // save path. A successful rename preserves the file's metadata;
        // update only its two directory entries instead of transferring
        // and rebuilding the entire content manifest on the input thread.
        // Keep the existing directory-move handling for subtree moves.
        if (e.size >= 0) {
            if (g_pages) {
                PageFiles::iterator source = m_pagesFiles.find(e.path);
                if (source == m_pagesFiles.end()) return false;
                m_pagesFiles[target].swap(source->second);
                m_pagesFiles.erase(source);
                m_pending.push_back(PageMutation(2, e.path, target));
            } else if (!BrowserMoveState(e.path, target)) return false;
            {
                LockMut(m_metadata);
                m_state[Key(Dirname(e.path))].erase(Key(Basename(e.path)));
                e.path = target;
                AddEntry(m_state, e);
            }
            FlushDirCache();
            return true;
        }
        if (g_pages) {
            if (e.path == target) return true;
            const CString prefix = e.path + "/";
            if (target.compare(0, prefix.size(), prefix) == 0) return false;
            PageFiles moved;
            for (PageFiles::iterator it = m_pagesFiles.begin(); it != m_pagesFiles.end();) {
                if (it->first == e.path || it->first.compare(0, prefix.size(), prefix) == 0) {
                    const CString dest = target + it->first.substr(e.path.size());
                    moved[dest].swap(it->second);
                    m_pagesFiles.erase(it++);
                } else ++it;
            }
            if (moved.empty()) return false;
            for (PageFiles::iterator it = moved.begin(); it != moved.end(); ++it)
                m_pagesFiles[it->first].swap(it->second);
            {
                LockMut(m_metadata);
                m_state.clear();
                for (PageFiles::const_iterator it = m_pagesFiles.begin(); it != m_pagesFiles.end(); ++it)
                    AddEntry(m_state, Entry(it->first, it->second.size(), int(time(NULL)), true));
            }
            m_pending.push_back(PageMutation(2, e.path, target));
            FlushDirCache();
            return true;
        }
        if (!BrowserMoveState(e.path, target)) return false;
		if (!Reload()) {
			fprintf(stderr, "OpenITG: state moved but manifest reload failed\n");
			return false;
		}
		return true;
	}
};

BrowserFilenameDB *g_pagesDB = NULL;

// Publication records the actual file-relative ranges rather than pack
// offsets, so shared theme dependencies can be remapped to another library.
EM_JS(void, BrowserTraceNativeRange, (const char *path, int offset, int count), {
    if(typeof Window!=="undefined"&&globalThis.openitgPages?.traceNativeRange)
        globalThis.openitgPages.traceNativeRange(UTF8ToString(path),offset,count);
});

class HTTPReadFile : public RageFileObj
{
    BrowserFilenameDB *m_db;
	Entry m_entry;
	int m_pos, m_blockStart;
	int m_protectedRead;
	bool m_videoRead;
	vector<unsigned char> m_block;

public:
	HTTPReadFile(BrowserFilenameDB *db, const Entry &e): m_db(db), m_entry(e), m_pos(0), m_blockStart(-1), m_protectedRead(0), m_videoRead(false) {
        CString ext = GetExtension(e.path);
        ext.MakeLower();
        m_videoRead = ext=="avi" || ext=="mpg" || ext=="mpeg" ||
            ext=="mp4" || ext=="webm" || ext=="mov" || ext=="mkv" ||
            ext=="mpe" || ext=="mpv";
    }
	int GetFileSize() const { return m_entry.size; }
	CString GetDisplayPath() const { return m_entry.path; }
	RageFileBasic *Copy() const { return new HTTPReadFile(*this); }

protected:
	int SeekInternal(int pos) { m_pos = clamp(pos, 0, m_entry.size); return m_pos; }

	int ReadInternal(void *dest, size_t count)
	{
		// RageFileObj may return immediately after one ReadInternal call.
		// Fill the whole requested span unless we reach actual EOF.
		const size_t wanted = min(count, size_t(m_entry.size - m_pos));
		size_t done = 0;
		while (done < wanted) {
			const int start = (m_pos / RANGE_BYTES) * RANGE_BYTES;
			if (start != m_blockStart) {
				const int length = min(RANGE_BYTES, m_entry.size - start);
				m_block.resize(length);
                if(g_pages&&!m_entry.state)
                    BrowserTraceNativeRange(m_entry.path.c_str(),start,length);
                const int read = g_pages ?
                    (m_entry.state ? m_db->ReadPagesState(m_entry.path, start, length, &m_block[0]) :
                     BrowserReadPagesRange(g_pagesVersion, g_pagesChunkSize, g_pagesPackSize, m_entry.packOffset + start, length, &m_block[0], 0, m_entry.packOffset, &m_protectedRead, m_videoRead)) :
                    BrowserReadRange(m_entry.path, m_entry.state, start, length, m_entry.size, &m_block[0]);
                if (read != length) {
					m_blockStart = -1;
					SetError("HTTP range read failed or file changed");
					return -1;
				}
				m_blockStart = start;
			}
			const int offset = m_pos - m_blockStart;
			const size_t length = min(wanted - done, m_block.size() - size_t(offset));
			memcpy(static_cast<unsigned char *>(dest) + done, &m_block[offset], length);
			m_pos += length;
			done += length;
		}
		return done;
	}

	int WriteInternal(const void *, size_t) { SetError("Read-only file handle"); return -1; }
};

class HTTPWriteFile : public RageFileObj
{
	BrowserFilenameDB *m_db;
	CString m_path;
	vector<unsigned char> m_bytes;
	int m_pos;
	bool m_dirty, m_failed, m_log;

	int Commit()
	{
		if (m_failed) return -1;
		if (!m_dirty) return 0;
		if (!m_db->Save(m_path, m_bytes)) {
			SetError("Server state write failed");
			return -1;
		}
		m_dirty = false;
		return 0;
	}

public:
	HTTPWriteFile(BrowserFilenameDB *db, const CString &path, int mode):
		m_db(db), m_path(path), m_pos(0), m_dirty(true), m_failed(false),
		m_log((mode & RageFile::STREAMED) &&
		      (Key(path) == "/log.txt" || Key(path) == "/info.txt")) {}

	~HTTPWriteFile()
	{
		if (Commit() < 0) fprintf(stderr, "OpenITG: could not save %s\n", m_path.c_str());
	}

	int GetFileSize() const { return m_bytes.size(); }
	CString GetDisplayPath() const { return m_path; }

protected:
	int SeekInternal(int pos) { m_pos = clamp(pos, 0, GetFileSize()); return m_pos; }
	int ReadInternal(void *, size_t) { SetError("Write-only file handle"); return -1; }
	int WriteInternal(const void *src, size_t count)
	{
		if (count > size_t(MAX_STATE_BYTES - m_pos)) {
			m_failed = true;
			SetError("State file exceeds the 32 MiB server limit");
			return -1;
		}
		if (size_t(m_pos) + count > m_bytes.size()) m_bytes.resize(size_t(m_pos) + count);
		if (count) memcpy(&m_bytes[m_pos], src, count);
		m_pos += count;
		m_dirty = true;
		return count;
	}
	// Avoid synchronous network writes for every trace line. Save logs on close.
	int FlushInternal() { return m_log ? 0 : Commit(); }
};
} // namespace

extern "C" EMSCRIPTEN_KEEPALIVE int OpenITGPreparePinnedPack()
{
    if(!g_pages)return 0;
    unsigned char *pinned=__atomic_load_n(&pinnedPackBytes,__ATOMIC_ACQUIRE);
    if(!pinned) {
        pinned=static_cast<unsigned char *>(malloc(size_t(PIN_PACK_SLOTS)*SHARED_PACK_CHUNK));
        if(!pinned)return 0;
        __atomic_store_n(&pinnedPackBytes,pinned,__ATOMIC_RELEASE);
    }
    BrowserInitPinnedPack(pinnedPackControl,pinned,PIN_PACK_SLOTS,g_pagesChunkSize,g_pagesPackSize,0);
    return 1;
}

extern "C" EMSCRIPTEN_KEEPALIVE int OpenITGPrepareStreamPack()
{
    if(!g_pages)return 0;
    unsigned char *stream=__atomic_load_n(&streamPackBytes,__ATOMIC_ACQUIRE);
    if(!stream){
        stream=static_cast<unsigned char *>(malloc(size_t(STREAM_PACK_SLOTS)*SHARED_PACK_CHUNK));
        if(!stream)return 0;
        __atomic_store_n(&streamPackBytes,stream,__ATOMIC_RELEASE);
    }
    BrowserInitPinnedPack(streamPackControl,stream,STREAM_PACK_SLOTS,g_pagesChunkSize,g_pagesPackSize,STREAM_PACK_FILES);
    return 1;
}

extern "C" EMSCRIPTEN_KEEPALIVE int OpenITGSharedPackProbe(double start, int count, uint32_t hash)
{
    if (!count) return __atomic_load_n(&sharedPackProbeStatus, __ATOMIC_ACQUIRE);
    if (!g_pages || !sharedPackBytes || !BrowserSharedProbeEnabled() || start < 0 || count < 0 ||
        count > 4096 || !(start <= g_pagesPackSize-count)) return -2;
    int32_t previous = __atomic_load_n(&sharedPackProbeStatus, __ATOMIC_ACQUIRE);
    if (previous == -1 || !__atomic_compare_exchange_n(&sharedPackProbeStatus,
        &previous, -1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return -1;
    SharedPackProbe *probe = new SharedPackProbe{start,count,hash};
    pthread_t thread;
    if (pthread_create(&thread, NULL, RunSharedPackProbe, probe) != 0) {
        delete probe;
        __atomic_store_n(&sharedPackProbeStatus,-2,__ATOMIC_RELEASE);
        return -2;
    }
    pthread_detach(thread);
    return -1;
}

void FlushBrowserPagesState()
{
    if (g_pagesDB) g_pagesDB->FlushPagesState();
}

class RageFileDriverHTTP : public RageFileDriver
{
	BrowserFilenameDB *DB() { return static_cast<BrowserFilenameDB *>(FDB); }
public:
	explicit RageFileDriverHTTP(const CString &root): RageFileDriver(new BrowserFilenameDB)
	{
        g_pagesChunkSize = BrowserPagesInfo(g_pagesVersion, sizeof(g_pagesVersion), &g_pagesPackSize);
        g_pages = g_pagesChunkSize > 0;
        if (g_pages) {
            g_privateCount=BrowserPrivateInfo(g_publicVersion,sizeof(g_publicVersion),&g_publicPackSize,&g_privateStart);
            if(g_privateCount<0 || (g_privateCount>0 &&
                (g_privateStart<0 || (g_pagesPackSize-double(g_privateStart)*g_pagesChunkSize)<=0 ||
                 int((g_pagesPackSize-double(g_privateStart)*g_pagesChunkSize+g_pagesChunkSize-1)/g_pagesChunkSize)!=g_privateCount))) {
                fprintf(stderr,"OpenITG: invalid private asset pack.\n");exit(1);
            }
            if(g_privateCount>0&&!g_privateURLs) {
                g_privateURLs=static_cast<char *>(malloc(size_t(g_privateCount)*PRIVATE_URL_STRIDE));
                if(!g_privateURLs||!BrowserPrivateURLs(g_privateURLs,g_privateCount,PRIVATE_URL_STRIDE)) {
                    fprintf(stderr,"OpenITG: cannot mount private asset chunks.\n");exit(1);
                }
            }
            // ALLOW_MEMORY_GROWTH is enabled. Reserve the shared cache once
            // during mount, not in the real-time render or decode paths.
            if (!sharedPackBytes)
                sharedPackBytes = static_cast<unsigned char *>(
                    malloc(size_t(SHARED_PACK_SLOTS) * SHARED_PACK_CHUNK));
            if (sharedPackBytes)
                BrowserInitSharedPack(sharedPackControl, sharedPackBytes,
                    SHARED_PACK_SLOTS, g_pagesChunkSize, g_pagesPackSize, g_pagesVersion);
            else
                fprintf(stderr, "OpenITG: shared asset cache allocation failed; using private range caches.\n");
        }
		if (g_pagesChunkSize < 0 || !DB()->Reload()) {
			fprintf(stderr, "OpenITG: cannot load content manifest; open the game through its launcher.\n");
			exit(1);
		}
        if (g_pages) g_pagesDB = DB();
	}

    ~RageFileDriverHTTP()
    {
        if (g_pagesDB == DB()) {
            DB()->FlushPagesState();
            g_pagesDB = NULL;
        }
    }

	RageFileBasic *Open(const CString &path, int mode, int &err)
	{
		Entry e;
		const bool exists = DB()->Find(path, e);
		if (exists && e.size < 0) { err = EISDIR; return NULL; }
		if (mode & RageFile::WRITE) {
			err = 0;
			return new HTTPWriteFile(DB(), DB()->CanonicalPath(path), mode);
		}
		if (!exists) { err = ENOENT; return NULL; }
		err = 0;
		return new HTTPReadFile(DB(), e);
	}

	bool Remove(const CString &path) { return DB()->RemoveState(path); }
	bool Move(const CString &oldPath, const CString &newPath) { return DB()->MoveState(oldPath, newPath); }
};
REGISTER_FILE_DRIVER(HTTP, "http");
