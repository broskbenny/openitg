/* A user-selected private pack remains on this device. No upload, server
 * path, raw music asset or credential is needed. The public game stays the
 * default; ?private=1 creates a separate local profile and content overlay. */
const CHUNK=1048576,MAX=8*1024**3,STRIDE=128;
const ROOTS=new Set(["songs","themes","randommovies","courses","noteskins","backgroundeffects","backgroundtransitions","cdtitles","characters","announcers","bganimations"]);
const EXT=/\.(sm|dwi|ssc|crs|ogg|mp3|wav|flac|mpg|mpeg|avi|mp4|webm|png|jpe?g|gif|bmp|xml|ini|redir|txt|lua|ms3d|xsl)$/i;
const validName=name=>typeof name==="string"&&name.length<=1024&&
    name.split("/").every(p=>p&&p!=="."&&p!==".."&&!/[\\:\0]/.test(p)&&!p.startsWith("."))&&
    ROOTS.has(name.split("/")[0].toLowerCase());
const hex=bytes=>Array.from(new Uint8Array(bytes),b=>b.toString(16).padStart(2,"0")).join("");

export async function inspectPack(file){
    const header=new Uint8Array(await file.slice(0,12).arrayBuffer());
    if(header.length!==12||new TextDecoder().decode(header.subarray(0,8))!=="OITGPK1\n")
        throw Error("Select an OpenITG .itgpack file, not the original RAR archive.");
    const size=new DataView(header.buffer).getUint32(8,true);
    if(!size||size>8*CHUNK||12+size>file.size)throw Error("Invalid private asset index size");
    const m=JSON.parse(await file.slice(12,12+size).text());
    if(!/^[a-f0-9]{24}$/.test(m.version)||m.chunkSize!==CHUNK||
        !Number.isSafeInteger(m.packSize)||m.packSize<1||m.packSize>MAX||
        m.packSize+12+size!==file.size||!Array.isArray(m.rows)||m.rows.length>100000||
        !m.files||typeof m.files!=="object")throw Error("Invalid private asset pack");
    const seen=new Set(),fileNames=new Set();
    for(const row of m.rows){
        if(!Array.isArray(row)||row[0]!=="content"||!validName(row[1]))throw Error("Invalid private asset path");
        const name=row[1],key=name.toLowerCase();
        if(seen.has(key))throw Error("Duplicate private asset path");
        seen.add(key);
        if(row[2]===null)continue;
        if(!EXT.test(name)||!Number.isSafeInteger(row[2])||row[2]<0||row[2]>2147483647||
            !Object.hasOwn(m.files,name))throw Error("Unsupported private asset type");
        const range=m.files[name];
        if(!Array.isArray(range)||range.length!==2||!Number.isSafeInteger(range[0])||range[0]<0||
            range[1]!==row[2]||range[0]+range[1]>m.packSize)throw Error("Invalid private asset range");
        fileNames.add(name);
    }
    if(fileNames.size!==Object.keys(m.files).length)throw Error("Private asset index mismatch");
    return {m,payload:12+size};
}

export async function mountPrivatePack(file,base){
    const {m,payload}=await inspectPack(file);
    const publicBytes=base.packSize, start=Math.ceil(publicBytes/CHUNK), offset=start*CHUNK;
    const seen=new Map(), directories=new Map(), rows=[],files=Object.create(null);
    const cachePath=p=>/^Cache(?:\/|$)/i.test(p);
    for(const row of base.rows){
        if(cachePath(row[1]))continue; // native caches must be built for the combined catalog
        rows.push(row);
        seen.set(row[1].toLowerCase(),row[1]);
        if(row[2]===null)directories.set(row[1].toLowerCase(),row[1]);
        else if(Object.hasOwn(base.files,row[1]))files[row[1]]=base.files[row[1]];
    }
    // Resolve parent directory capitalization to the existing native namespace.
    // Keep all existing public files if a private path collides; imported
    // themes use unique names and never replace the working default.
    const normalize=name=>{
        let dir="";
        const parts=name.split("/");
        for(const part of parts.slice(0,-1)){
            const next=(dir?dir+"/":"")+part, key=next.toLowerCase();
            if(seen.has(key)&&!directories.has(key))throw Error("Private file/directory collision");
            if(!directories.has(key)){
                directories.set(key,next);seen.set(key,next);
                rows.push(["content",next,null,0]);
            }
            dir=directories.get(key);
        }
        return (dir?dir+"/":"")+parts.at(-1);
    };
    let imported=0,skipped=0;
    for(const row of m.rows){
        if(row[2]===null)continue;
        const name=normalize(row[1]), key=name.toLowerCase();
        if(seen.has(key)){skipped++;continue;}
        seen.set(key,name);
        rows.push(["content",name,row[2],row[3]]);
        files[name]=[offset+m.files[row[1]][0],row[2]];
        imported++;
    }
    if(!imported)throw Error("No additional private files to import");
    const version=(hex(await crypto.subtle.digest("SHA-256",new TextEncoder().encode(base.version+":"+m.version)))).slice(0,24);
    const manifest={...base,version,rows,files,packSize:offset+m.packSize,
        startupChunks:base.startupChunks||[],libraryTasks:{},privateVersion:m.version};
    // Each URL points to a single bounded slice of the selected local File.
    // The sentinel prefix is identical to the existing immutable pack format.
    const urls=[];
    const sentinel=new Uint8Array([1]);
    try{
        for(let i=0;i<Math.ceil(m.packSize/CHUNK);i++){
            const startByte=payload+i*CHUNK;
            const url=URL.createObjectURL(new Blob([sentinel,file.slice(startByte,Math.min(file.size,startByte+CHUNK))]));
            if(new TextEncoder().encode(url).length>=STRIDE)throw Error("Private chunk URL too long");
            urls.push(url);
        }
    }catch(error){urls.forEach(u=>URL.revokeObjectURL(u));throw error;}
    return {manifest, urls, publicBytes, publicVersion:base.version,start,imported,skipped,
        url(index){
            return index<start?"packs/"+base.version+"/"+index+".bin":urls[index-start];
        },
        pad(index,bytes,expected){
            if(index===start-1&&bytes[0]===1&&bytes.length===publicBytes-index*CHUNK+1&&bytes.length<expected+1){
                const padded=new Uint8Array(expected+1);padded.set(bytes);return padded;
            }
            return bytes;
        },
        close(){urls.forEach(url=>URL.revokeObjectURL(url));}
    };
}

export async function choosePrivatePack(base){
    const panel=document.createElement("section");
    Object.assign(panel.style,{position:"fixed",inset:"0",zIndex:"20",display:"grid",placeItems:"center",
        background:"#10151e",color:"#eef4ff",font:"16px system-ui",padding:"16px"});
    panel.innerHTML='<div style="width:min(100%,480px)"><h1>Private OpenITG library</h1><p>Select your prepared .itgpack file. Your assets are read directly from this device and never uploaded. The public game and your private scores/settings remain separate.</p><input id="private-pack-input" type="file" accept=".itgpack,application/octet-stream" style="max-width:100%;padding:12px 0"><p id="private-pack-status" role="status">Waiting for your file…</p><p><a style="color:#9edbff" href="./">Return to public game</a></p></div>';
    document.body.appendChild(panel);
    const input=panel.querySelector("input"),status=panel.querySelector("#private-pack-status");
    return new Promise(resolve=>{
        input.addEventListener("change",async()=>{
            if(!input.files.length)return;
            input.disabled=true;status.textContent="Checking private assets…";
            try{
                const mount=await mountPrivatePack(input.files[0],base);
                panel.remove();
                window.addEventListener("pagehide",e=>{if(!e.persisted)mount.close();},{once:true});
                resolve(mount);
            }catch(e){status.textContent=e.message;input.disabled=false;input.value="";}
        });
    });
}

export function savePrivateState(dbName,type,path,target,bytes,cacheVersion){
    return new Promise((resolve,reject)=>{
        const request=indexedDB.open(dbName,1);
        request.onupgradeneeded=()=>request.result.createObjectStore("files",{keyPath:"path"});
        request.onerror=()=>reject(request.error);
        request.onsuccess=()=>{
            const db=request.result,tx=db.transaction("files","readwrite"),store=tx.objectStore("files");
            tx.oncomplete=()=>{db.close();resolve();};
            tx.onabort=tx.onerror=()=>{db.close();reject(tx.error||Error("Private save failed"));};
            const name=path.replace(/^\//,"");
            if(type===0)store.put({path:name,data:new Blob([bytes]),modified:Date.now(),cacheVersion});
            else if(type===1)store.delete(name);
            else if(type===2){
                const to=target.replace(/^\//,""),req=store.getAll();
                req.onsuccess=()=>{
                    for(const f of req.result.filter(f=>f.path===name||f.path.startsWith(name+"/"))){
                        store.delete(f.path);store.put({...f,path:to+f.path.slice(name.length)});
                    }
                };
            }else tx.abort();
        };
    });
}
