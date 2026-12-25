#include "global.h"

/* ours may be more up-to-date */
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#define GL_GLEXT_PROTOTYPES 1
#else
#define __glext_h_
#endif

#if defined(WIN32)
#include <windows.h>
#endif

#if !defined(DARWIN)
# include <GL/gl.h>
# include <GL/glu.h>
#else
/* XXX: Instead, try creating a directory "archutils/Darwin/include/GL", containing "gl.h" and
 * "glu.h", which each contain a single line "#include <OpenGL/gl.h>".  Then, add
 * "archutils/Darwin/include" to your -I paths, so the above <GL/gl.h> includes will work
 * without changes. */
# include <OpenGL/gl.h>
# include <OpenGL/glu.h>
#endif

#ifdef __EMSCRIPTEN__
// Use the SDK declarations, which match its GL implementation.
#include <GL/glext.h>
#else
#undef __glext_h_
#include "glext.h"
#endif

#include "RageSurface.h"
#include "RageSurfaceUtils.h"
#include "RageSurface_Load.h"
#include "RageSurfaceUtils_Zoom.h"
#include <map>
#include <cmath>
#include <cstring>
#include "ScreenDimensions.h" // XXX

/* Windows's broken gl.h defines GL_EXT_paletted_texture incompletely: */
#ifndef GL_TEXTURE_INDEX_SIZE_EXT
#define GL_TEXTURE_INDEX_SIZE_EXT         0x80ED
#endif
#include <set>
#include <sstream>

#if defined(DARWIN)
#include "archutils/Darwin/Vsync.h"
#endif

#include "RageDisplay.h"
#include "RageDisplay_OGL.h"
#include "RageDisplay_OGL_Extensions.h"
#include "RageLog.h"
#include "RageTextureManager.h"
#include "RageMath.h"

#include "arch/LowLevelWindow/LowLevelWindow.h"

#if defined(_MSC_VER)
#pragma comment(lib, "opengl32.lib")
#pragma comment(lib, "glu32.lib")
#endif

//
// Globals
//

static bool g_bReversePackedPixelsWorks = true;
static bool g_bColorIndexTableWorks = true;

#ifdef __EMSCRIPTEN__
static bool g_bBrowserSphereMap = false;
static bool g_bBrowserLighting = false;
static RageMatrix g_BrowserModelView;
static RageMatrix g_BrowserProjection;
static PolygonMode g_BrowserPolygonMode=POLYGON_FILL;
static CullMode g_BrowserCullMode=CULL_NONE;
static float g_BrowserLineWidth=1;
static RageMatrix g_BrowserTextureMatrix;
// Geometry buffers are owned by their compiled native meshes. A context
// generation invalidates names without deleting objects in a new context.
static unsigned g_browserGeometryGeneration=1;
static size_t g_browserGeometryBytes=0;
static const size_t BROWSER_GEOMETRY_BUDGET=16*1024*1024;
static unsigned g_browserModelIndexUploads=0,g_browserModelVertexUploads=0;
static unsigned g_browserModelDraws=0,g_browserCachedModelDraws=0;
static unsigned g_browserCollapsedModelDraws=0;
// Remember each texture's requested minification mode even when an actor
// temporarily selects point sampling. Update mipmaps on dynamic uploads.
static std::map<unsigned,GLint> g_BrowserTextureMinFilter;

// The browser renderer owns texture unit zero and all fixed-function
// state in this translation unit. Avoid synchronous WebGL getParameter
// round trips and redundant JS dispatches. Unknown states are issued,
// never guessed. All writes (including pixel checks and movie uploads)
// pass through these helpers, and new contexts invalidate the shadow.
struct BrowserGLState
{
    struct Sampler {
        std::map<GLenum,GLint> parameters;
    };
    struct Matrix {
        bool valid=false;
        GLfloat values[16];
    };
    std::map<GLuint,Sampler> samplers;
    std::map<GLenum,bool> enabled,clientEnabled;
    std::map<GLenum,GLint> texEnv;
    std::map<GLenum,Matrix> matrices;
    GLuint texture=0;
    bool textureKnown=false, matrixModeKnown=false, depthMaskKnown=false;
    bool depthMask=false, depthFuncKnown=false, blendKnown=false, alphaKnown=false;
    GLenum matrixMode=GL_MODELVIEW,depthFunc=GL_ALWAYS,blendSrc=GL_ONE,blendDst=GL_ZERO,alphaFunc=GL_ALWAYS;
    GLfloat alphaRef=0;
    unsigned submitted=0,skipped=0;
    void reset() { *this=BrowserGLState(); }
    void count(bool skip) { if(skip)++skipped;else ++submitted; }
};
static BrowserGLState browserGL;

static void BrowserBindTexture(GLenum target,GLuint texture)
{
    if(target!=GL_TEXTURE_2D){glBindTexture(target,texture);return;}
    const bool same=browserGL.textureKnown&&browserGL.texture==texture;
    browserGL.count(same);
    if(same)return;
    glBindTexture(target,texture);
    browserGL.texture=texture;browserGL.textureKnown=true;
}
static void BrowserTexParameteri(GLenum target,GLenum name,GLint value)
{
    if(target!=GL_TEXTURE_2D||!browserGL.textureKnown||!browserGL.texture){
        glTexParameteri(target,name,value);return;
    }
    auto &params=browserGL.samplers[browserGL.texture].parameters;
    const auto it=params.find(name);
    const bool same=it!=params.end()&&it->second==value;
    browserGL.count(same);
    if(same)return;
    glTexParameteri(target,name,value);params[name]=value;
}
static void BrowserSetCapability(GLenum cap,bool enable,bool client)
{
    auto &states=client?browserGL.clientEnabled:browserGL.enabled;
    const auto it=states.find(cap);
    const bool same=it!=states.end()&&it->second==enable;
    browserGL.count(same);
    if(same)return;
    if(client){if(enable)glEnableClientState(cap);else glDisableClientState(cap);}
    else {if(enable)glEnable(cap);else glDisable(cap);}
    states[cap]=enable;
}
static void BrowserTexEnvi(GLenum target,GLenum name,GLint value)
{
    if(target!=GL_TEXTURE_ENV){glTexEnvi(target,name,value);return;}
    const auto it=browserGL.texEnv.find(name);
    const bool same=it!=browserGL.texEnv.end()&&it->second==value;
    browserGL.count(same);
    if(same)return;
    glTexEnvi(target,name,value);browserGL.texEnv[name]=value;
}
static void BrowserMatrixMode(GLenum mode)
{
    const bool same=browserGL.matrixModeKnown&&browserGL.matrixMode==mode;
    browserGL.count(same);
    if(same)return;
    glMatrixMode(mode);browserGL.matrixMode=mode;browserGL.matrixModeKnown=true;
}
static void BrowserLoadMatrix(const GLfloat *values)
{
    if(!browserGL.matrixModeKnown){glLoadMatrixf(values);return;}
    auto &m=browserGL.matrices[browserGL.matrixMode];
    const bool same=m.valid&&!memcmp(m.values,values,sizeof(m.values));
    browserGL.count(same);
    if(same)return;
    glLoadMatrixf(values);memcpy(m.values,values,sizeof(m.values));m.valid=true;
}
static void BrowserInvalidateMatrix()
{
    if(browserGL.matrixModeKnown)browserGL.matrices[browserGL.matrixMode].valid=false;
    else browserGL.matrices.clear();
}
static void BrowserDepthMask(GLboolean value)
{
    const bool same=browserGL.depthMaskKnown&&browserGL.depthMask==bool(value);
    browserGL.count(same);
    if(same)return;
    glDepthMask(value);browserGL.depthMask=value;browserGL.depthMaskKnown=true;
}
static void BrowserDepthFunc(GLenum value)
{
    const bool same=browserGL.depthFuncKnown&&browserGL.depthFunc==value;
    browserGL.count(same);
    if(same)return;
    glDepthFunc(value);browserGL.depthFunc=value;browserGL.depthFuncKnown=true;
}
static void BrowserBlendFunc(GLenum src,GLenum dst)
{
    const bool same=browserGL.blendKnown&&browserGL.blendSrc==src&&browserGL.blendDst==dst;
    browserGL.count(same);
    if(same)return;
    glBlendFunc(src,dst);browserGL.blendSrc=src;browserGL.blendDst=dst;browserGL.blendKnown=true;
}
static void BrowserAlphaFunc(GLenum func,GLclampf ref)
{
    const bool same=browserGL.alphaKnown&&browserGL.alphaFunc==func&&browserGL.alphaRef==ref;
    browserGL.count(same);
    if(same)return;
    glAlphaFunc(func,ref);browserGL.alphaFunc=func;browserGL.alphaRef=ref;browserGL.alphaKnown=true;
}
// The SDK's legacy renderer cleans up after every primitive, then immediately
// re-enables the same attributes and rebinds the same shader. Keep its logical
// cleanup and ALL attribute-pointer/uniform preparation intact. Only coalesce
// the redundant physical WebGL transitions between adjacent draws. This is
// deliberately not GL_UNSAFE_OPTS, which may skip shader preparation.
EM_JS(void, BrowserInstallGLCommandCoalescing, (), {
    if(typeof GLImmediate==="undefined" || typeof GLctx==="undefined" ||
       !GLctx || typeof GLImmediate.createRenderer!=="function")return;
    const gl=GLctx;
    if(gl.__openitgCleanupCoalescing)return;
    const use=gl.useProgram.bind(gl),enable=gl.enableVertexAttribArray.bind(gl),
        disable=gl.disableVertexAttribArray.bind(gl);
    const state={preparing:false,cleaning:false,program:null,programKnown:false,
        nullPending:false,enabled:0,pending:0,programSkips:0,attribSkips:0,draws:0,
        uploadSkips:0,uploadBytes:0,uploadCalls:0,pointerSkips:0,uniformSkips:0,
        textureUnitSkips:0,arrayBindSkips:0};
    gl.__openitgCleanupCoalescing=state;
    // The pinned SDK already rotates 64 temporary vertex buffers per
    // size class across two frames. Reuse identical bytes in those
    // existing buffers rather than allocate a transform-keyed VBO or
    // upload into a buffer still referenced by earlier draws. Snapshot
    // only small client arrays, bounded to 2 MiB of CPU memory.
    let arrayBuffer=gl.getParameter(gl.ARRAY_BUFFER_BINDING),arrayKnown=true;
    let activeUnit=gl.getParameter(gl.ACTIVE_TEXTURE);
    const textureUnits=gl.getParameter(gl.MAX_COMBINED_TEXTURE_IMAGE_UNITS);
    let bufferKinds=new WeakMap();
    let snapshots=new Map(),snapshotBytes=0;
    let pointers=new Map(),uniformValues=new WeakMap(),constants=new Map();
    const forget=buffer=>{
        const old=snapshots.get(buffer);
        if(old){snapshotBytes-=old.words.byteLength;snapshots.delete(buffer);}
    };
    const clearSnapshots=()=>{snapshots.clear();snapshotBytes=0;};
    const resetCaches=()=>{
        clearSnapshots();pointers.clear();uniformValues=new WeakMap();constants.clear();
        activeUnit=undefined;arrayBuffer=undefined;arrayKnown=false;
        bufferKinds=new WeakMap();
    };
    // The pinned legacy renderer re-selects the current texture unit on
    // almost every shader/attribute operation. This is context-global
    // state, so identical valid selections cannot affect drawing.
    const selectUnit=gl.activeTexture.bind(gl);
    gl.activeTexture=unit=>{
        if(typeof activeUnit==='number'&&unit===activeUnit){++state.textureUnitSkips;return;}
        selectUnit(unit);
        activeUnit=Number.isInteger(unit)&&unit>=gl.TEXTURE0&&unit<gl.TEXTURE0+textureUnits?unit:undefined;
    };
    // ARRAY_BUFFER is context-global, unlike ELEMENT_ARRAY_BUFFER which
    // belongs to the current VAO. Only coalesce a known live binding or
    // null. Track creation/first target/deletion; unknown or potentially
    // invalid bindings still reach WebGL and keep normal error behavior.
    const createBuffer=gl.createBuffer.bind(gl);
    gl.createBuffer=function(){
        const buffer=createBuffer();
        if(buffer)bufferKinds.set(buffer,'new');
        return buffer;
    };
    const bind=gl.bindBuffer.bind(gl);
    gl.bindBuffer=(target,buffer)=>{
        if(target===gl.ARRAY_BUFFER&&arrayKnown&&buffer===arrayBuffer){
            ++state.arrayBindSkips;return;
        }
        bind(target,buffer);
        const kind=buffer?bufferKinds.get(buffer):undefined;
        if(kind==='new')bufferKinds.set(buffer,target===gl.ARRAY_BUFFER?'array':'other');
        if(target===gl.ARRAY_BUFFER){
            arrayBuffer=buffer;
            arrayKnown=buffer===null||kind==='new'||kind==='array';
        }
    };
    const bufferData=gl.bufferData.bind(gl),bufferSubData=gl.bufferSubData.bind(gl);
    gl.bufferData=function(target,...args){
        if(target===gl.ARRAY_BUFFER)forget(arrayBuffer);
        else clearSnapshots(); // a buffer may be written through another binding
        return bufferData(target,...args);
    };
    gl.bufferSubData=function(target,offset,data,...args){
        if(target!==gl.ARRAY_BUFFER){
            clearSnapshots();return bufferSubData(target,offset,data,...args);
        }
        if(!state.preparing||gl.currentArrayBufferBinding||!arrayBuffer||args.length||
            !(data instanceof Float32Array)||!data.byteLength||data.byteLength>8192||
            !Number.isInteger(offset)||offset<0){
            forget(arrayBuffer);return bufferSubData(target,offset,data,...args);
        }
        state.uploadCalls++;
        const words=new Uint32Array(data.buffer,data.byteOffset,data.length);
        const old=snapshots.get(arrayBuffer);
        if(old&&old.offset===offset&&old.words.length===words.length){
            let i=0;
            while(i<words.length&&old.words[i]===words[i])i++;
            if(i===words.length){
                state.uploadSkips++;state.uploadBytes+=data.byteLength;return;
            }
            const result=bufferSubData(target,offset,data);
            old.words.set(words);
            return result;
        }
        forget(arrayBuffer);
        const result=bufferSubData(target,offset,data);
        if(snapshotBytes+data.byteLength<=2*1024*1024){
            snapshots.set(arrayBuffer,{offset,words:new Uint32Array(words)});
            snapshotBytes+=data.byteLength;
        }
        return result;
    };
    if(typeof gl.copyBufferSubData==="function"){
        const copy=gl.copyBufferSubData.bind(gl);
        gl.copyBufferSubData=function(...args){clearSnapshots();return copy(...args);};
    }
    const pointer=gl.vertexAttribPointer.bind(gl);
    gl.vertexAttribPointer=(index,size,type,normalized,stride,offset)=>{
        const old=pointers.get(index);
        if(state.preparing&&arrayBuffer&&old&&old.buffer===arrayBuffer&&old.size===size&&
            old.type===type&&old.normalized===normalized&&old.stride===stride&&old.offset===offset){
            state.pointerSkips++;return;
        }
        pointer(index,size,type,normalized,stride,offset);
        if(state.preparing&&arrayBuffer)pointers.set(index,{buffer:arrayBuffer,size,type,normalized,stride,offset});
        else pointers.delete(index);
    };
    if(typeof gl.vertexAttribIPointer==="function"){
        const ipointer=gl.vertexAttribIPointer.bind(gl);
        gl.vertexAttribIPointer=function(index,...args){pointers.delete(index);return ipointer(index,...args);};
    }
    // Constant vertex attributes are context state, not shader state.
    // The SDK repeats the current color on every unlit mesh.
    const color4=gl.vertexAttrib4fv.bind(gl);
    gl.vertexAttrib4fv=(index,values,...args)=>{
        const old=constants.get(index);
        if(state.preparing&&values?.length===4&&!args.length&&old&&
            Object.is(old[0],values[0])&&Object.is(old[1],values[1])&&
            Object.is(old[2],values[2])&&Object.is(old[3],values[3])){
            state.uniformSkips++;return;
        }
        color4(index,values,...args);
        if(state.preparing&&values?.length===4&&!args.length)constants.set(index,Array.from(values));
        else constants.delete(index);
    };
    for(const name of ["vertexAttrib1f","vertexAttrib2f","vertexAttrib3f","vertexAttrib4f",
                       "vertexAttrib1fv","vertexAttrib2fv","vertexAttrib3fv","vertexAttribI4i",
                       "vertexAttribI4ui","vertexAttribI4iv","vertexAttribI4uiv"]){
        if(typeof gl[name]!=="function")continue;
        const original=gl[name].bind(gl);
        gl[name]=function(index,...args){constants.delete(index);return original(index,...args);};
    }
    gl.canvas?.addEventListener("webglcontextlost",resetCaches);
    gl.canvas?.addEventListener("webglcontextrestored",resetCaches);
    const validIndex=i=>Number.isInteger(i)&&i>=0&&i<32;
    const flushProgram=()=>{
        if(state.nullPending){
            use(null);state.program=null;state.programKnown=true;state.nullPending=false;
        }
    };
    state.flush=()=>{
        flushProgram();
        let mask=state.pending;
        while(mask){
            const bit=mask&-mask,i=31-Math.clz32(bit);
            disable(i);state.enabled&=~bit;mask&=~bit;
        }
        state.pending=0;
    };
    gl.useProgram=program=>{
        if(state.cleaning&&program===null&&state.programKnown&&state.program!==null){
            state.nullPending=true;return;
        }
        if(state.preparing&&state.nullPending&&program!==null){
            state.nullPending=false;
            state.programSkips++;
            if(program===state.program)return;
        }else flushProgram();
        use(program);state.program=program;state.programKnown=true;
    };
    gl.enableVertexAttribArray=i=>{
        if(!validIndex(i)){enable(i);return;}
        const bit=1<<i;
        if(state.preparing&&(state.pending&bit)){
            state.pending&=~bit;state.attribSkips++;return;
        }
        enable(i);state.enabled|=bit;state.pending&=~bit;
    };
    gl.disableVertexAttribArray=i=>{
        if(!validIndex(i)){disable(i);return;}
        const bit=1<<i;
        if(state.cleaning&&(state.enabled&bit)){state.pending|=bit;return;}
        disable(i);state.enabled&=~bit;state.pending&=~bit;
    };
    // A changed shader may not use all of the previous attributes. Apply
    // any unmatched disables before the draw, not after it.
    for(const name of ["drawArrays","drawElements","drawRangeElements",
                       "drawArraysInstanced","drawElementsInstanced"]){
        if(typeof gl[name]!=="function")continue;
        const original=gl[name].bind(gl);
        gl[name]=function(...args){state.flush();state.draws++;return original(...args);};
    }
    // Preserve observable state and object lifetime. In particular a
    // screenshot or diagnostic query must see the SDK's logical cleanup.
    for(const name of ["getParameter","getVertexAttrib","getVertexAttribOffset",
                       "getError","readPixels","deleteProgram","linkProgram","deleteBuffer",
                       "finish","flush"]){
        if(typeof gl[name]!=="function")continue;
        const original=gl[name].bind(gl);
        gl[name]=function(...args){
            state.flush();
            if(name==="deleteBuffer"){
                forget(args[0]);pointers.clear();
                if(args[0])bufferKinds.delete(args[0]);
                if(arrayBuffer===args[0]){arrayBuffer=undefined;arrayKnown=false;}
            }else if(name==="linkProgram"||name==="deleteProgram")uniformValues=new WeakMap();
            return original(...args);
        };
    }
    // A uniform update outside legacy preparation must also observe null
    // current program when cleanup has requested it.
    for(const name of ["uniform1f","uniform2f","uniform3f","uniform4f",
                       "uniform1i","uniform2i","uniform3i","uniform4i",
                       "uniform1fv","uniform2fv","uniform3fv","uniform4fv",
                       "uniform1iv","uniform2iv","uniform3iv","uniform4iv",
                       "uniformMatrix2fv","uniformMatrix3fv","uniformMatrix4fv"]){
        if(typeof gl[name]!=="function")continue;
        const original=gl[name].bind(gl);
        gl[name]=function(...args){
            flushProgram();
            // The generated fixed-function shaders use stable locations
            // and scalar/vec4 uniforms. Do not cache external writes or
            // array writes, whose locations may alias those uniforms.
            const location=args[0],value=args[1];
            if(!state.preparing||!state.program||!location||
                (name!=="uniform1f"&&name!=="uniform4fv")){
                if(!state.preparing)uniformValues=new WeakMap();
                return original(...args);
            }
            if(args.length!==2||(name==="uniform4fv"&&value?.length!==4)){
                uniformValues=new WeakMap();return original(...args);
            }
            const old=uniformValues.get(location);
            if(name==="uniform1f"){
                if(old&&old.name===name&&Object.is(old.value,value)){
                    state.uniformSkips++;return;
                }
                const result=original(...args);
                uniformValues.set(location,{name,value});
                return result;
            }
            if(old&&old.name===name&&Object.is(old.value[0],value[0])&&
                Object.is(old.value[1],value[1])&&Object.is(old.value[2],value[2])&&
                Object.is(old.value[3],value[3])){
                state.uniformSkips++;return;
            }
            const result=original(...args);
            uniformValues.set(location,{name,value:Array.from(value)});
            return result;
        };
    }
    if(typeof gl.bindVertexArray==="function"){
        const original=gl.bindVertexArray.bind(gl);
        gl.bindVertexArray=function(...args){
            state.flush();state.enabled=0;pointers.clear();return original(...args);
        };
    }
    if(!GLImmediate.__openitgCleanupHook){
        GLImmediate.__openitgCleanupHook=true;
        const create=GLImmediate.createRenderer;
        GLImmediate.createRenderer=function(...args){
            const renderer=create.apply(this,args);
            const prepare=renderer.prepare,cleanup=renderer.cleanup;
            renderer.prepare=function(...values){
                const current=GLctx.__openitgCleanupCoalescing;
                if(!current)return prepare.apply(this,values);
                current.preparing=true;
                try{return prepare.apply(this,values);}
                finally{current.preparing=false;}
            };
            renderer.cleanup=function(...values){
                const current=GLctx.__openitgCleanupCoalescing;
                if(!current)return cleanup.apply(this,values);
                current.cleaning=true;
                try{return cleanup.apply(this,values);}
                finally{current.cleaning=false;}
            };
            return renderer;
        };
    }
});
EM_JS(void, BrowserFlushDeferredGL, (), {
    if(typeof GLctx==="undefined"||!GLctx)return;
    const state=GLctx.__openitgCleanupCoalescing;
    if(!state)return;
    state.flush();
    state.lastFrame={programSkips:state.programSkips,attribSkips:state.attribSkips,draws:state.draws,
        uploadSkips:state.uploadSkips,uploadBytes:state.uploadBytes,uploadCalls:state.uploadCalls,
        pointerSkips:state.pointerSkips,uniformSkips:state.uniformSkips,
        textureUnitSkips:state.textureUnitSkips,arrayBindSkips:state.arrayBindSkips};
    state.programSkips=state.attribSkips=state.draws=0;
    state.uploadSkips=state.uploadBytes=state.uploadCalls=state.pointerSkips=state.uniformSkips=0;
    state.textureUnitSkips=state.arrayBindSkips=0;
});
EM_JS(void, BrowserGLFrameStats, (unsigned submitted,unsigned skipped,double flushMs,double swapMs,
    unsigned indexUploads,unsigned vertexUploads,unsigned modelDraws,unsigned cachedDraws,unsigned geometryBytes,
    unsigned collapsedDraws), {
    if(Module.libraryReady===false && globalThis.openitgPerformance){
        const c=globalThis.openitgPerformance.catalogRendering||
            (globalThis.openitgPerformance.catalogRendering={frames:0,modelDraws:0,collapsedModelDraws:0});
        c.frames++;c.modelDraws+=modelDraws;c.collapsedModelDraws+=collapsedDraws;
        const sdk=GLctx.__openitgCleanupCoalescing?.lastFrame;
        if(sdk)for(const key of ["uploadSkips","uploadBytes","uploadCalls","pointerSkips","uniformSkips","textureUnitSkips","arrayBindSkips"])
            c[key]=(c[key]||0)+sdk[key];
    }
    if(Module.gameScreen!=="ScreenGameplay"||
       !new URLSearchParams(location.search).has("diagnostics"))return;
    const g=globalThis.openitgPerformance.gameplay;
    const stats=g.glState||(g.glState={samples:0,submitted:0,skipped:0,flushMs:0,swapMs:0,maxSwapMs:0});
    stats.samples++;stats.submitted+=submitted;stats.skipped+=skipped;
    stats.flushMs+=flushMs;stats.swapMs+=swapMs;stats.maxSwapMs=Math.max(stats.maxSwapMs,swapMs);
    stats.modelIndexUploads=(stats.modelIndexUploads||0)+indexUploads;
    stats.modelVertexUploads=(stats.modelVertexUploads||0)+vertexUploads;
    stats.modelDraws=(stats.modelDraws||0)+modelDraws;
    stats.cachedModelDraws=(stats.cachedModelDraws||0)+cachedDraws;
    stats.geometryBytes=geometryBytes;
    const sdk=GLctx.__openitgCleanupCoalescing?.lastFrame;
    if(sdk){
        stats.sdkProgramCoalesced=(stats.sdkProgramCoalesced||0)+sdk.programSkips;
        stats.sdkAttribCoalesced=(stats.sdkAttribCoalesced||0)+sdk.attribSkips;
        stats.sdkDraws=(stats.sdkDraws||0)+sdk.draws;
        for(const key of ["uploadSkips","uploadBytes","uploadCalls","pointerSkips","uniformSkips","textureUnitSkips","arrayBindSkips"])
            stats[key]=(stats[key]||0)+sdk[key];
    }
});

// Keep the desktop GL path and the existing call sites unchanged.
#define glBindTexture(target,tex) BrowserBindTexture(target,tex)
#define glTexParameteri(target,name,value) BrowserTexParameteri(target,name,value)
#define glEnable(cap) BrowserSetCapability(cap,true,false)
#define glDisable(cap) BrowserSetCapability(cap,false,false)
#define glEnableClientState(cap) BrowserSetCapability(cap,true,true)
#define glDisableClientState(cap) BrowserSetCapability(cap,false,true)
#define glTexEnvi(target,name,value) BrowserTexEnvi(target,name,value)
#define glMatrixMode(mode) BrowserMatrixMode(mode)
#define glLoadMatrixf(values) BrowserLoadMatrix(values)
#define glPushMatrix() do { glPushMatrix(); BrowserInvalidateMatrix(); } while(0)
#define glPopMatrix() do { glPopMatrix(); BrowserInvalidateMatrix(); } while(0)
#define glLoadIdentity() do { glLoadIdentity(); BrowserInvalidateMatrix(); } while(0)
#define glDepthMask(value) BrowserDepthMask(value)
#define glDepthFunc(value) BrowserDepthFunc(value)
#define glBlendFunc(src,dst) BrowserBlendFunc(src,dst)
#define glAlphaFunc(func,ref) BrowserAlphaFunc(func,ref)

EM_JS(unsigned, BrowserSkippedVertexUploads, (), {
    return GLctx.__openitgCleanupCoalescing?.uploadSkips||0;
});
EM_JS(int, BrowserRenderChecksRequested, (), {
    return typeof location !== "undefined" &&
        new URLSearchParams(location.search).has("diagnostics") ? 1 : 0;
});

// Emscripten 3.1.74's legacy vertex shader already implements the
// emission uniform, but its glMaterialfv dispatcher omits GL_EMISSION.
// Use that existing uniform, not the incorrect ambient approximation.
// Guard the private SDK interface and retain a fallback for other SDKs.
EM_JS(int, BrowserSetMaterialEmission, (float r, float g, float b, float a), {
    if (typeof GLEmulation === "undefined" || !GLEmulation.materialEmission ||
        GLEmulation.materialEmission.length !== 4)
        return 0;
    GLEmulation.materialEmission.set([r, g, b, a]);
    return 1;
});

// Equivalent to the desktop TextureMatrixScale shader. A zero scale
// protects that coordinate from the material's animated texture transform.
static RageVector2 BrowserScaledUV(const RageVector2 &uv, const RageVector2 &scale,
                                  const RageMatrix &matrix)
{
    const RageVector4 source(uv.x, uv.y, 0, 1);
    RageVector4 transformed;
    RageVec4TransformCoord(&transformed, &source, &matrix);
    return RageVector2(uv.x + (transformed.x - uv.x) * scale.x,
                       uv.y + (transformed.y - uv.y) * scale.y);
}

static bool BrowserSurfacePixel(const RageSurface *img,int x,int y,int r,int g,int b,int a,int tolerance=0)
{
    if (!img || x<0 || y<0 || x>=img->w || y>=img->h)
        return false;
    uint8_t rgba[4];
    RageSurfaceUtils::GetRGBAV(img->pixels+y*img->pitch+x*img->fmt.BytesPerPixel,img,rgba);
    return abs(int(rgba[0])-r)<=tolerance && abs(int(rgba[1])-g)<=tolerance &&
        abs(int(rgba[2])-b)<=tolerance && abs(int(rgba[3])-a)<=tolerance;
}

// These fixture files are generated by the integration test/Pages packer,
// not user songs. Missing fixtures mean an ordinary local installation.
static void CheckBrowserSurfaceFixtures()
{
    const CString root = "Data/BrowserRenderFixtures/";
    CString error;
    RageSurface *img = RageSurfaceUtils::LoadFile(root+"gray1.png",error);
    if (!img)
    {
        LOG->Trace("Browser surface fixtures unavailable: %s",error.c_str());
        return;
    }
    bool gray1 = BrowserSurfacePixel(img,0,0,0,0,0,255) &&
        BrowserSurfacePixel(img,1,0,255,255,255,0);
    delete img;
    img = RageSurfaceUtils::LoadFile(root+"gray16.png",error);
    bool gray16 = BrowserSurfacePixel(img,0,0,18,18,18,0) &&
        BrowserSurfacePixel(img,1,0,18,18,18,255);
    delete img;
    img = RageSurfaceUtils::LoadFile(root+"indexed.png",error);
    bool palette = BrowserSurfacePixel(img,0,0,255,0,0,128) &&
        BrowserSurfacePixel(img,1,0,0,255,0,0);
    bool copy = false;
    if (img)
    {
        RageSurface dup(*img);
        copy = dup.format == &dup.fmt && &dup.fmt.Rmask == &dup.fmt.Mask[0] &&
            dup.fmt == img->fmt && dup.fmt.palette != img->fmt.palette &&
            BrowserSurfacePixel(&dup,0,0,255,0,0,128);
        dup.fmt.palette->colors[1].a = 99;
        copy = copy && !(dup.fmt == img->fmt) && BrowserSurfacePixel(img,1,0,0,255,0,0);
    }
    delete img;
    img = RageSurfaceUtils::LoadFile(root+"indexed4.bmp",error);
    bool bmp4 = BrowserSurfacePixel(img,0,0,255,0,0,255) &&
        BrowserSurfacePixel(img,1,0,0,255,0,255);
    delete img;
    img = RageSurfaceUtils::LoadFile(root+"topdown.bmp",error);
    bool bmpRows = BrowserSurfacePixel(img,0,0,255,0,0,255) &&
        BrowserSurfacePixel(img,0,1,0,0,255,255);
    delete img;
    img = RageSurfaceUtils::LoadFile(root+"short-interlace.gif",error);
    bool gifRows = BrowserSurfacePixel(img,0,0,255,0,0,255) &&
        BrowserSurfacePixel(img,0,1,0,255,0,255) &&
        BrowserSurfacePixel(img,0,2,0,0,255,255) &&
        BrowserSurfacePixel(img,1,2,255,255,255,0);
    delete img;
    img = RageSurfaceUtils::LoadFile(root+"truncated.gif",error);
    const bool truncated = img == NULL;
    delete img;

    RageSurface *src = CreateSurface(2,2,32,0xff,0xff00,0xff0000,0xff000000);
    for (int y=0; y<2; ++y)
        for (int x=0; x<2; ++x)
        {
            uint8_t *p = src->pixels+y*src->pitch+x*4;
            p[0]=x*80+20; p[1]=y*70+30; p[2]=40; p[3]=255;
        }
    RageSurface *dst = CreateSurface(8,8,32,0xff,0xff00,0xff0000,0xff000000);
    memset(dst->pixels,0xCC,dst->pitch*dst->h);
    RageSurfaceUtils::Blit(src,dst);
    bool padding = true;
    for (int y=0; y<8; ++y)
        for (int x=0; x<8; ++x)
            padding = padding && BrowserSurfacePixel(dst,x,y,min(x,1)*80+20,min(y,1)*70+30,40,255);
    // Exercise explicit blit bounds, not only destination-size clipping.
    RageSurfaceUtils::Blit(src,dst,1,1);
    padding = padding && BrowserSurfacePixel(dst,7,7,20,30,40,255);
    // Edge UVs outside the source must clamp, never read the next row.
    const float uv[] = {-0.25f,-0.25f,-0.25f,1.25f,1.25f,1.25f,1.25f,-0.25f};
    RageSurfaceUtils::BlitTransform(src,dst,uv);
    bool edge = BrowserSurfacePixel(dst,0,0,20,30,40,255) &&
        BrowserSurfacePixel(dst,7,7,100,100,40,255);
    delete src;
    delete dst;
    LOG->Trace("Browser surface fixtures: gray1=%i gray16=%i palette=%i copy=%i bmp4=%i bmp-rows=%i gif=%i truncated=%i padding=%i edge=%i",
        gray1,gray16,palette,copy,bmp4,bmpRows,gifRows,truncated,padding,edge);

    img=RageSurfaceUtils::LoadFile(root+"rgb.jpg",error);
    const bool rgbJPEG=BrowserSurfacePixel(img,4,4,39,120,199,255,1);
    delete img;
    img=RageSurfaceUtils::LoadFile(root+"gray.jpg",error);
    const bool grayJPEG=BrowserSurfacePixel(img,4,4,91,91,91,255,1);
    delete img;

    img=CreateSurface(2,1,16,0x7c00,0x03e0,0x001f,0x8000);
    RageSurfaceUtils::encodepixel(img->pixels,2,0xffff);
    RageSurfaceUtils::encodepixel(img->pixels+2,2,0x7c00);
    const bool expanded=BrowserSurfacePixel(img,0,0,255,255,255,255) &&
        BrowserSurfacePixel(img,1,0,255,0,0,0);
    delete img;

    // Straight-alpha interpolation previously darkened the edge: the
    // middle pixel must be fully red at half coverage, not half-red.
    img=CreateSurface(2,1,32,0xff,0xff00,0xff0000,0xff000000);
    const uint8_t alphaPair[]={255,0,0,255,0,0,0,0};
    memcpy(img->pixels,alphaPair,sizeof(alphaPair));
    RageSurfaceUtils::Zoom(img,3,1);
    const bool alphaResize=BrowserSurfacePixel(img,1,0,255,0,0,128);
    delete img;
    int across=0,down=0;
    RageTexture::GetFrameDimensionsFromFileName("Songs/Group 2x2 Test/banner.png",&across,&down);
    bool names=across==1 && down==1;
    RageTexture::GetFrameDimensionsFromFileName("Graphics/arrows 4x2.png",&across,&down);
    names=names && across==4 && down==2;
    RageTexture::GetFrameDimensionsFromFileName("Graphics/bad 0x4.png",&across,&down);
    names=names && across==1 && down==1;
    img=RageSurfaceUtils::LoadSurface(root+"bad-cache.bin");
    const bool badCache=img==NULL;
    delete img;
    LOG->Trace("Browser sampling fixtures: jpeg=%i gray-jpeg=%i packed=%i alpha-resize=%i names=%i cache=%i",
        rgbJPEG,grayJPEG,expanded,alphaResize,names,badCache);
}

static void CheckBrowserScaledUV()
{
    RageMatrix matrix;
    RageMatrixTranslateAndScale(&matrix, 0.25f, -0.5f, 0, 2, 0.5f, 1);
    const RageVector2 uv(0.125f, 0.75f);
    const RageVector2 fixed = BrowserScaledUV(uv, RageVector2(0, 0), matrix);
    const RageVector2 scroll = BrowserScaledUV(uv, RageVector2(1, 1), matrix);
    const RageVector2 mixed = BrowserScaledUV(uv, RageVector2(0, 1), matrix);
    ASSERT(fabsf(fixed.x - 0.125f) < 1e-6f && fabsf(fixed.y - 0.75f) < 1e-6f);
    ASSERT(fabsf(scroll.x - 0.5f) < 1e-6f && fabsf(scroll.y + 0.125f) < 1e-6f);
    ASSERT(fabsf(mixed.x - 0.125f) < 1e-6f && fabsf(mixed.y + 0.125f) < 1e-6f);
    LOG->Trace("Browser UV transform self-test passed");
}

/* OpenGL sphere-map texgen, evaluated per vertex rather than calling
 * Emscripten's unimplemented glTexGeni. Transform normals with the
 * inverse transpose of the linear model-view transform. */
static RageVector2 BrowserSphereUV(const RageVector3 &position, const RageVector3 &normal)
{
    const float *m = (const float*)&g_BrowserModelView;
    const RageVector3 a(m[0],m[1],m[2]), b(m[4],m[5],m[6]), c(m[8],m[9],m[10]);
    const RageVector3 bc(b.y*c.z-b.z*c.y,b.z*c.x-b.x*c.z,b.x*c.y-b.y*c.x);
    const RageVector3 ca(c.y*a.z-c.z*a.y,c.z*a.x-c.x*a.z,c.x*a.y-c.y*a.x);
    const RageVector3 ab(a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x);
    const float det = a.x*bc.x + a.y*bc.y + a.z*bc.z;
    RageVector3 u, n;
    RageVec3TransformCoord(&u, &position, &g_BrowserModelView);
    if (fabsf(det) < 1e-12f) return RageVector2(0.5f,0.5f);
    n.x = (bc.x*normal.x+ca.x*normal.y+ab.x*normal.z)/det;
    n.y = (bc.y*normal.x+ca.y*normal.y+ab.y*normal.z)/det;
    n.z = (bc.z*normal.x+ca.z*normal.y+ab.z*normal.z)/det;
    const float un = sqrtf(u.x*u.x+u.y*u.y+u.z*u.z);
    const float nn = sqrtf(n.x*n.x+n.y*n.y+n.z*n.z);
    if (un < 1e-12f || nn < 1e-12f) return RageVector2(0.5f,0.5f);
    u.x/=un; u.y/=un; u.z/=un;
    n.x/=nn; n.y/=nn; n.z/=nn;
    const float d = 2*(u.x*n.x+u.y*n.y+u.z*n.z);
    const float x=u.x-d*n.x, y=u.y-d*n.y, z=u.z-d*n.z+1;
    const float scale=2*sqrtf(x*x+y*y+z*z);
    if (scale < 1e-12f) return RageVector2(0.5f,0.5f);
    return RageVector2(x/scale+0.5f,y/scale+0.5f);
}
#endif

/* OpenGL system information that generally doesn't change at runtime. */

/* Range and granularity of points and lines: */
float g_line_range[2];
float g_point_range[2];

/* OpenGL version * 10: */
int g_glVersion;

/* GLU version * 10: */
int g_gluVersion;

static int g_iMaxTextureUnits = 0;

/* We don't actually use normals (we don't turn on lighting), there's just
 * no GL_T2F_C4F_V3F. */
const GLenum RageSpriteVertexFormat = GL_T2F_C4F_N3F_V3F;

/* If we support texture matrix scaling, a handle to the vertex program: */
static GLhandleARB g_bTextureMatrixShader = 0;

LowLevelWindow *wind;

static void InvalidateAllGeometry();

static RageDisplay::PixelFormatDesc PIXEL_FORMAT_DESC[RageDisplay::NUM_PIX_FORMATS] = {
	{
		/* R8G8B8A8 */
		32,
		{ 0xFF000000,
		  0x00FF0000,
		  0x0000FF00,
		  0x000000FF }
	}, {
		/* R4G4B4A4 */
		16,
		{ 0xF000,
		  0x0F00,
		  0x00F0,
		  0x000F },
	}, {
		/* R5G5B5A1 */
		16,
		{ 0xF800,
		  0x07C0,
		  0x003E,
		  0x0001 },
	}, {
		/* R5G5B5 */
		16,
		{ 0xF800,
		  0x07C0,
		  0x003E,
		  0x0000 },
	}, {
		/* R8G8B8 */
		24,
		{ 0xFF0000,
		  0x00FF00,
		  0x0000FF,
		  0x000000 }
	}, {
		/* Paletted */
		8,
		{ 0,0,0,0 } /* N/A */
	}, {
		/* B8G8R8A8 */
		24,
		{ 0x0000FF,
		  0x00FF00,
		  0xFF0000,
		  0x000000 }
	}, {
		/* A1B5G5R5 */
		16,
		{ 0x7C00,
		  0x03E0,
		  0x001F,
		  0x8000 },
	}
};

static map<GLenum, CString> g_Strings;
static void InitStringMap()
{
	static bool Initialized = false;
	if(Initialized) return;
	Initialized = true;
	#define X(a) g_Strings[a] = #a;
	X(GL_RGBA8);	X(GL_RGBA4);	X(GL_RGB5_A1);	X(GL_RGB5);	X(GL_RGBA);	X(GL_RGB);
	X(GL_BGR);	X(GL_BGRA);
	X(GL_COLOR_INDEX8_EXT);	X(GL_COLOR_INDEX4_EXT);	X(GL_COLOR_INDEX);
	X(GL_UNSIGNED_BYTE);	X(GL_UNSIGNED_SHORT_4_4_4_4); X(GL_UNSIGNED_SHORT_5_5_5_1);
	X(GL_UNSIGNED_SHORT_1_5_5_5_REV);
	X(GL_INVALID_ENUM); X(GL_INVALID_VALUE); X(GL_INVALID_OPERATION);
	X(GL_STACK_OVERFLOW); X(GL_STACK_UNDERFLOW); X(GL_OUT_OF_MEMORY);
}

static CString GLToString( GLenum e )
{
	if( g_Strings.find(e) != g_Strings.end() )
		return g_Strings[e];

	return ssprintf( "%i", int(e) );
}

/* GL_PIXFMT_INFO is used for both texture formats and surface formats.  For example,
 * it's fine to ask for a FMT_RGB5 texture, but to supply a surface matching
 * FMT_RGB8.  OpenGL will simply discard the extra bits.
 *
 * It's possible for a format to be supported as a texture format but not as a
 * surface format.  For example, if packed pixels aren't supported, we can still
 * use GL_RGB5_A1, but we'll have to convert to a supported surface pixel format
 * first.  It's not ideal, since we'll convert to RGBA8 and OGL will convert back,
 * but it works fine.
 */
struct GLPixFmtInfo_t {
	GLenum internalfmt; /* target format */
	GLenum format; /* target format */
	GLenum type; /* data format */
} GL_PIXFMT_INFO[RageDisplay::NUM_PIX_FORMATS] = {
	{
		/* R8G8B8A8 */
		GL_RGBA8,
		GL_RGBA,
		GL_UNSIGNED_BYTE,
	}, {
		/* B4G4R4A4 */
		GL_RGBA4,
		GL_RGBA,
		GL_UNSIGNED_SHORT_4_4_4_4,
	}, {
		/* B5G5R5A1 */
		GL_RGB5_A1,
		GL_RGBA,
		GL_UNSIGNED_SHORT_5_5_5_1,
	}, {
		/* B5G5R5 */
		GL_RGB5,
		GL_RGBA,
		GL_UNSIGNED_SHORT_5_5_5_1,
	}, {
		/* B8G8R8 */
		GL_RGB8,
		GL_RGB,
		GL_UNSIGNED_BYTE,
	}, {
		/* Paletted */
		GL_COLOR_INDEX8_EXT,
		GL_COLOR_INDEX,
		GL_UNSIGNED_BYTE,
	}, {
		/* B8G8R8 */
		GL_RGB8,
		GL_BGR,
		GL_UNSIGNED_BYTE,
	}, {
		/* A1R5G5B5 (matches D3DFMT_A1R5G5B5) */
		GL_RGB5_A1,
		GL_BGRA,
		GL_UNSIGNED_SHORT_1_5_5_5_REV,
	}
};


static void FixLittleEndian()
{
#if defined(ENDIAN_LITTLE)
	static bool Initialized = false;
	if( Initialized )
		return;
	Initialized = true;

	for( int i = 0; i < RageDisplay::NUM_PIX_FORMATS; ++i )
	{
		RageDisplay::PixelFormatDesc &pf = PIXEL_FORMAT_DESC[i];

		/* OpenGL and RageSurface handle byte formats differently; we need
		 * to flip non-paletted masks to make them line up. */
		if( GL_PIXFMT_INFO[i].type != GL_UNSIGNED_BYTE || pf.bpp == 8 )
			continue;

		for( int mask = 0; mask < 4; ++mask)
		{
			int m = pf.masks[mask];
			switch( pf.bpp )
			{
			case 24: m = Swap24(m); break;
			case 32: m = Swap32(m); break;
			default: ASSERT(0);
			}
			pf.masks[mask] = m;
		}
	}
#endif
}


static void FlushGLErrors()
{
	/* Making an OpenGL call doesn't also flush the error state; if we happen
	 * to have an error from a previous call, then the assert below will fail. 
	 * Flush it. */
	while( glGetError() != GL_NO_ERROR )
		;
}

#define AssertNoGLError() \
{ \
	GLenum error = glGetError(); \
	ASSERT_M( error == GL_NO_ERROR, GLToString(error) ) \
}

static void TurnOffHardwareVBO()
{
	if( GLExt.glBindBufferARB )
	{
		GLExt.glBindBufferARB( GL_ARRAY_BUFFER_ARB, 0 );
		GLExt.glBindBufferARB( GL_ELEMENT_ARRAY_BUFFER_ARB, 0 );
	}
}

#if defined(UNIX) && !defined(__EMSCRIPTEN__)
#define Font X11___Font
#define Screen X11___Screen
#include "GL/glx.h"
#undef Font
#undef Screen

Display *g_X11Display = NULL;
#endif

static void LogGLXDebugInformation()
{
#if defined(UNIX) && !defined(__EMSCRIPTEN__)
	ASSERT( g_X11Display );
#endif
}

RageDisplay_OGL::RageDisplay_OGL()
{
	LOG->Trace( "RageDisplay_OGL::RageDisplay_OGL()" );
	LOG->MapLog("renderer", "Current renderer: OpenGL");

	FixLittleEndian();
	InitStringMap();
#ifdef __EMSCRIPTEN__
    CheckBrowserScaledUV();
#endif

	wind = NULL;
	g_bTextureMatrixShader = 0;
}

CString GetInfoLog( GLhandleARB h )
{
	GLint iLength;
	GLExt.glGetObjectParameterivARB( h, GL_OBJECT_INFO_LOG_LENGTH_ARB, &iLength );
	if( !iLength )
		return "";

	GLcharARB *pInfoLog = new GLcharARB[iLength];
	GLExt.glGetInfoLogARB( h, iLength, &iLength, pInfoLog );
	CString sRet = pInfoLog;
	delete [] pInfoLog;
	return sRet;
}

GLhandleARB CompileShader( GLenum ShaderType, CString sBuffer )
{
	LOG->Info( "Attempting Shader Compilation: %s", sBuffer.c_str() );
	GLhandleARB VertexShader = GLExt.glCreateShaderObjectARB( GL_VERTEX_SHADER_ARB );
	const GLcharARB *pData = sBuffer.data();
	int iLength = sBuffer.size();
	GLExt.glShaderSourceARB( VertexShader, 1, &pData, (GLint*)&iLength );

	GLExt.glCompileShaderARB( VertexShader );

	GLint bCompileStatus  = GL_FALSE;
	GLExt.glGetObjectParameterivARB( VertexShader, GL_OBJECT_COMPILE_STATUS_ARB, &bCompileStatus );

	if( !bCompileStatus )
	{
		LOG->Warn( "Compile failure (if you're using the ITG noteskins, prepare for doom): %s", GetInfoLog( VertexShader ).c_str() );
		return 0;
	}

	return VertexShader;
}

enum
{
	ATTRIB_TEXTURE_MATRIX_SCALE = 1
};

/* XXX: How should we include these?  Doing them like this is ugly.  Linking them in
 * from another file as a text symbol would be ideal, but that's completely different
 * on each platform, so it'd be a maintenance nightmare.  Reading them from a file would
 * be annoying, too. */

/*
const GLcharARB *g_TextureMatrixScaleShader = 
" \
attribute vec4 TextureMatrixScale; \
void main( void ) \
{ \
	gl_Position = gl_ModelViewProjectionMatrix * gl_Vertex; \
	vec4 multiplied_tex_coord = gl_TextureMatrix[0] * gl_MultiTexCoord0; \
	gl_TexCoord[0] = (multiplied_tex_coord * TextureMatrixScale) + \
					(gl_MultiTexCoord0 * (vec4(1)-TextureMatrixScale)); \
	gl_FrontColor = gl_Color; \
} \
";
*/

const GLcharARB *g_TextureMatrixScaleShader = 
" \
attribute vec4 TextureMatrixScale; \
void main() { \
	gl_Position = (gl_ModelViewProjectionMatrix * gl_Vertex); \
	gl_TexCoord[0] = (gl_TextureMatrix[0] * gl_MultiTexCoord0 * TextureMatrixScale) + (gl_MultiTexCoord0 * (vec4(1)-TextureMatrixScale)); \
	gl_FrontColor = gl_Color; \
} \
";

void InitScalingScript()
{
	g_bTextureMatrixShader = 0;

	if( !GLExt.m_bGL_ARB_shader_objects ||
		!GLExt.m_bGL_ARB_vertex_shader ||
		!GLExt.m_bGL_ARB_shading_language_100 )
		return;

	GLhandleARB VertexShader = CompileShader( GL_VERTEX_SHADER_ARB, g_TextureMatrixScaleShader );
	if( VertexShader == 0 )
		return;

	g_bTextureMatrixShader = GLExt.glCreateProgramObjectARB();
	GLExt.glAttachObjectARB( g_bTextureMatrixShader, VertexShader );
	GLExt.glDeleteObjectARB( VertexShader );

	// Bind attributes.
	GLExt.glBindAttribLocationARB( g_bTextureMatrixShader, ATTRIB_TEXTURE_MATRIX_SCALE, "TextureMatrixScale" );

	// Link the program.
	GLExt.glLinkProgramARB( g_bTextureMatrixShader );
	GLint bLinkStatus = false;
	GLExt.glGetObjectParameterivARB( g_bTextureMatrixShader, GL_OBJECT_LINK_STATUS_ARB, &bLinkStatus );

	if( !bLinkStatus )
	{
		LOG->Trace( "Scaling shader link failed: %s", GetInfoLog(g_bTextureMatrixShader).c_str() );
		GLExt.glDeleteObjectARB( g_bTextureMatrixShader );
		return;
	}

	GLExt.glVertexAttrib2fARB( ATTRIB_TEXTURE_MATRIX_SCALE, 1, 1 );
}

CString RageDisplay_OGL::Init( VideoModeParams p, bool bAllowUnacceleratedRenderer )
{
	wind = LowLevelWindow::Create();

	bool bIgnore = false;
	CString sError = SetVideoMode( p, bIgnore );
	if( sError != "" )
		return sError;

#ifdef __EMSCRIPTEN__
    // Run before the first game screen, only in diagnostics sessions.
    // Read actual framebuffer pixels from the same native draw path used
    // by notes and holds; screenshots alone cannot detect these regressions.
    if (BrowserRenderChecksRequested())
    {
        CheckBrowserSurfaceFixtures();
        const VideoModeParams video = GetVideoModeParams();
        const int y = video.height / 2;
        RageSpriteVertex verts[6];
        for (int i = 0; i < 6; ++i)
        {
            verts[i].p = RageVector3(SCREEN_WIDTH * (0.125f + (i / 2) * 0.375f),
                SCREEN_HEIGHT * ((i % 2) ? 0.75f : 0.25f), 0);
            verts[i].n = RageVector3(0, 0, 1);
            verts[i].t = RageVector2(0, 0);
        }
        auto color = [&](int r, int g, int b, int a) {
            for (int i = 0; i < 6; ++i)
            {
                verts[i].c.r = r;
                verts[i].c.g = g;
                verts[i].c.b = b;
                verts[i].c.a = a;
            }
        };
        auto pixel = [&](int x, int r, int g, int b) {
            GLubyte p[4] = {0, 0, 0, 0};
            glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
            return abs(int(p[0])-r) <= 3 && abs(int(p[1])-g) <= 3 &&
                abs(int(p[2])-b) <= 3;
        };
        const int left = video.width / 4, right = video.width * 3 / 4;
        FlushGLErrors();
        BeginFrame();
        SetDefaultRenderStates();
        ClearAllTextures();
        SetTextureModeModulate();
        SetZBias(0);
        color(64, 96, 128, 255);
        DrawQuadStripInternal(verts, 6);
        const bool stripOK = pixel(left, 64, 96, 128) && pixel(right, 64, 96, 128);
        color(192, 64, 32, 128);
        DrawQuadStripInternal(verts, 6);
        const bool normalOK = pixel(left, 128, 80, 80);
        SetBlendMode(BLEND_ADD);
        color(32, 64, 96, 128);
        DrawQuadStripInternal(verts, 6);
        const bool addOK = pixel(right, 144, 112, 128);

        // A depth-only mask must not change the color buffer, and must
        // reject subsequent geometry with a farther depth in that region.
        ClearZBuffer();
        SetZWrite(true);
        SetZBias(1);
        SetBlendMode(BLEND_NO_EFFECT);
        color(255, 255, 255, 255);
        DrawQuadStripInternal(verts, 4);
        const bool noColorOK = pixel(left, 144, 112, 128);
        SetBlendMode(BLEND_NORMAL);
        SetZWrite(false);
        SetZBias(0);
        SetZTestMode(ZTEST_WRITE_ON_PASS);
        color(24, 48, 72, 255);
        DrawQuadStripInternal(verts, 6);
        const bool maskOK = pixel(left, 144, 112, 128) && pixel(right, 24, 48, 72);

        // Recreate a previous rotated model-view transform while the
        // texture matrix is selected. Directional lighting must not use it.
        SetZTestMode(ZTEST_OFF);
        RageMatrix rotated;
        RageMatrixIdentity(&rotated);
        rotated.m[0][0] = -1;
        rotated.m[2][2] = -1;
        glMatrixMode(GL_MODELVIEW);
        glLoadMatrixf((const float*)&rotated);
        glMatrixMode(GL_TEXTURE);
        SetLighting(true);
        SetLightDirectional(0, RageColor(0,0,0,1), RageColor(1,1,1,1),
            RageColor(0,0,0,1), RageVector3(0,0,1));
        SetMaterial(RageColor(0,0,0,0), RageColor(0,0,0,1),
            RageColor(0.25f,0.5f,0.75f,1), RageColor(0,0,0,1), 0);
        DrawQuadStripInternal(verts, 6);
        const bool lightOK = pixel(left, 64, 128, 191);
        SetLightOff(0);
        // Emission must remain visible with zero ambient and no lights.
        SetMaterial(RageColor(0.5f,0.25f,0.125f,1), RageColor(0,0,0,1),
            RageColor(0,0,0,1), RageColor(0,0,0,1), 0);
        DrawQuadStripInternal(verts, 6);
        const bool emissionOK = pixel(left,128,64,32);
        SetMaterial(RageColor(0,0,0,1), RageColor(0,0,0,1),
            RageColor(0,0,0,1), RageColor(0,0,0,1), 0);
        DrawQuadStripInternal(verts, 6);
        const bool emissionResetOK = pixel(left,0,0,0);
        SetLighting(false);

        // A padded RGBA surface with a transparent right half, updated
        // through the real texture upload methods. Test texture modes and
        // alpha masking independently of the song/chart fixture.
        uint8_t rgba[8*40] = {};
        for (int row = 0; row < 8; ++row)
            for (int col = 0; col < 8; ++col)
            {
                uint8_t *p = &rgba[row*40+col*4];
                p[0]=128; p[1]=64; p[2]=32; p[3]=col < 4 ? 255 : 0;
            }
        const PixelFormatDesc &desc = *GetPixelFormatDesc(FMT_RGBA8);
        RageSurface *surface = CreateSurfaceFrom(8,8,desc.bpp,desc.masks[0],
            desc.masks[1],desc.masks[2],desc.masks[3],rgba,40);
        const unsigned tex = CreateTexture(FMT_RGBA8,surface,false);
        delete surface;
        for (int i = 0; i < 6; ++i)
            verts[i].t = RageVector2(float(i/2)*0.5f, float(i%2));
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D,tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        SetTextureModeModulate();
        BeginFrame();
        SetZWrite(false);
        color(128,255,255,255);
        DrawQuadStripInternal(verts, 6);
        const bool textureOK = pixel(left,64,64,32) && pixel(right,0,0,0);
        SetTextureModeGlow();
        color(32,192,64,255);
        DrawQuadStripInternal(verts, 6);
        const bool glowOK = pixel(left,32,192,64) && pixel(right,0,0,0);

        // Transparent fragments must not write depth, even in a colorless
        // mask pass. A following farther primitive should cover only them.
        BeginFrame();
        SetTextureModeModulate();
        SetZWrite(true);
        SetZBias(1);
        SetBlendMode(BLEND_NO_EFFECT);
        color(255,255,255,255);
        DrawQuadStripInternal(verts, 6);
        ClearAllTextures();
        SetZWrite(false);
        SetZBias(0);
        SetZTestMode(ZTEST_WRITE_ON_PASS);
        SetBlendMode(BLEND_NORMAL);
        color(40,80,120,255);
        DrawQuadStripInternal(verts, 6);
        const bool alphaMaskOK = pixel(left,0,0,0) && pixel(right,40,80,120);
        SetZTestMode(ZTEST_OFF);

        // Update the left half from another padded surface, as the
        // streamed movie decoder does for dynamic textures.
        uint8_t update[8*20] = {};
        for (int row=0; row<8; ++row)
            for (int col=0; col<4; ++col)
            {
                uint8_t *p = &update[row*20+col*4];
                p[0]=24; p[1]=160; p[2]=88; p[3]=255;
            }
        surface = CreateSurfaceFrom(4,8,desc.bpp,desc.masks[0],desc.masks[1],
            desc.masks[2],desc.masks[3],update,20);
        UpdateTexture(tex,surface,0,0,4,8);
        delete surface;
        glEnable(GL_TEXTURE_2D);
        BeginFrame();
        SetZWrite(false);
        color(255,255,255,255);
        DrawQuadStripInternal(verts,6);
        const bool updateOK = pixel(left,24,160,88) && pixel(right,0,0,0);
        const bool textureErrorsOK = glGetError() == GL_NO_ERROR;
        ClearAllTextures();
        DeleteTexture(tex);

        // Exercise the SDK's real temporary vertex ring. Repeated opaque
        // geometry must reuse bytes, but a subsequent color change must
        // reach the framebuffer rather than display stale cached data.
        BeginFrame();
        SetZWrite(false);
        color(41,82,123,255);
        const unsigned uploadsBefore=BrowserSkippedVertexUploads();
        for(int i=0;i<130;++i)DrawQuadStripInternal(verts,6);
        ASSERT_M(pixel(left,41,82,123)&&pixel(right,41,82,123)&&
            BrowserSkippedVertexUploads()>uploadsBefore,"Identical client upload reuse");
        color(123,82,41,255);
        DrawQuadStripInternal(verts,6);
        ASSERT_M(pixel(left,123,82,41)&&pixel(right,123,82,41)&&glGetError()==GL_NO_ERROR,
            "Changed client upload must reach framebuffer");
        color(255,255,255,255);

        // Test a wide graph/line segment including a repeated point.
        // The middle and the pixel 4 logical units above it must be
        // covered, with no invalid smoothing enums or NaN coordinates.
        BeginFrame();
        SetZWrite(false);
        RageSpriteVertex line[3] = {verts[0],verts[0],verts[0]};
        line[0].p = line[1].p = RageVector3(SCREEN_WIDTH*0.125f,SCREEN_HEIGHT*0.5f,0);
        line[2].p = RageVector3(SCREEN_WIDTH*0.875f,SCREEN_HEIGHT*0.5f,0);
        DrawLineStripInternal(line,3,12);
        GLubyte edge[4] = {0,0,0,0};
        glReadPixels(video.width/2,y+max(1,int(4.0f*video.height/SCREEN_HEIGHT)),
            1,1,GL_RGBA,GL_UNSIGNED_BYTE,edge);
        const bool lineOK = pixel(video.width/2,255,255,255) && edge[0] >= 252;
        const bool errorOK = textureErrorsOK && glGetError() == GL_NO_ERROR;
        // Exercise the real GPU conversion path for a decoded palette
        // image, including fractional and zero alpha.
        CString fixtureError;
        RageSurface *indexed=RageSurfaceUtils::LoadFile("Data/BrowserRenderFixtures/indexed.png",fixtureError);
        bool paletteGPU=false;
        if (indexed)
        {
            unsigned palTex=CreateTexture(FMT_RGBA8,indexed,false);
            delete indexed;
            glEnable(GL_TEXTURE_2D);
            glBindTexture(GL_TEXTURE_2D,palTex);
            SetTextureFiltering(false);
            SetTextureModeModulate();
            BeginFrame();
            SetZWrite(false);
            color(255,255,255,255);
            for (int i=0;i<6;++i)
                verts[i].t=RageVector2(float(i/2)*0.5f,0.5f);
            DrawQuadStripInternal(verts,6);
            paletteGPU=pixel(left,128,0,0) && pixel(right,0,0,0);
            ClearAllTextures();
            DeleteTexture(palTex);
        }

        // Test actual sampler switching, and minification after updating
        // the base level of a mipmapped texture.
        RageSurface *sample=CreateSurface(64,64,desc.bpp,desc.masks[0],
            desc.masks[1],desc.masks[2],desc.masks[3]);
        for (int j=0;j<64;++j)
            for (int i=0;i<64;++i)
            {
                uint8_t *p=sample->pixels+j*sample->pitch+i*4;
                p[0]=i<32?255:0; p[1]=0; p[2]=i<32?0:255; p[3]=255;
            }
        const unsigned sampled=CreateTexture(FMT_RGBA8,sample,true);
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D,sampled);
        SetTextureModeModulate();
        for (int i=0;i<6;++i) verts[i].t=RageVector2(0.5f,0.5f);
        BeginFrame();
        SetZWrite(false);
        SetTextureFiltering(false);
        DrawQuadStripInternal(verts,6);
        const bool pointOK=pixel(left,0,0,255);
        SetTextureFiltering(true);
        BeginFrame();
        SetZWrite(false);
        DrawQuadStripInternal(verts,6);
        const bool linearOK=pixel(left,128,0,128);

        for (int i=0;i<64*64;++i)
        {
            uint8_t *p=sample->pixels+i*4;
            p[0]=0; p[1]=200; p[2]=0; p[3]=255;
        }
        UpdateTexture(sampled,sample,0,0,64,64);
        delete sample;
        RageSpriteVertex small[4]={verts[0],verts[1],verts[3],verts[2]};
        for (int i=0;i<4;++i)
        {
            small[i].p=RageVector3(SCREEN_WIDTH*(0.5f+((i==0||i==1)?-2.f:2.f)/video.width),
                SCREEN_HEIGHT*(0.5f+((i==0||i==3)?-2.f:2.f)/video.height),0);
            small[i].t=RageVector2((i==0||i==1)?0:1,(i==0||i==3)?0:1);
        }
        BeginFrame();
        SetZWrite(false);
        DrawQuadsInternal(small,4);
        const bool mipUpdateOK=pixel(video.width/2,0,200,0);
        const bool samplingErrorsOK=glGetError()==GL_NO_ERROR;
        ClearAllTextures();
        DeleteTexture(sampled);
        LOG->Trace("Browser sampler checks: palette-gpu=%i point=%i linear=%i mip-update=%i GL=%i",
            paletteGPU,pointOK,linearOK,mipUpdateOK,samplingErrorsOK);

        // Sparse model indices and a preceding mesh occupying all 16-bit
        // indices reproduce the old client-array and absolute-index defects.
        BeginFrame();
        SetZWrite(false);
        ClearAllTextures();
        SetTextureModeModulate();
        SetLighting(false);
        SetMaterial(RageColor(0,0,0,0),RageColor(0,0,0,0),
            RageColor(0.25f,0.5f,0.75f,1),RageColor(0,0,0,0),0);
        vector<msMesh> meshes(2);
        meshes[0].Vertices.resize(65536);
        meshes[1].Vertices.resize(12);
        meshes[1].Vertices[9].p=RageVector3(SCREEN_WIDTH*0.125f,SCREEN_HEIGHT*0.25f,0);
        meshes[1].Vertices[10].p=RageVector3(SCREEN_WIDTH*0.125f,SCREEN_HEIGHT*0.75f,0);
        meshes[1].Vertices[11].p=RageVector3(SCREEN_WIDTH*0.5f,SCREEN_HEIGHT*0.5f,0);
        msTriangle tri;
        tri.nVertexIndices[0]=9; tri.nVertexIndices[1]=10; tri.nVertexIndices[2]=11;
        meshes[1].Triangles.push_back(tri);
        RageCompiledGeometry *geometry=CreateCompiledGeometry();
        geometry->Set(meshes,false);
        DrawCompiledGeometryInternal(geometry,1);
        const bool indicesOK=pixel(left,64,128,191) && pixel(right,0,0,0);
        SetMaterial(RageColor(0,0,0,0.5f),RageColor(0,0,0,0.5f),
            RageColor(0.25f,0.5f,0.75f,0.5f),RageColor(0,0,0,0),0);
        BeginFrame();
        SetZWrite(false);
        DrawCompiledGeometryInternal(geometry,1);
        const bool materialAlphaOK=pixel(left,32,64,96) && pixel(right,0,0,0);
        LOG->Trace("Browser model alpha: %i",materialAlphaOK);

        // The style menu scales complete actor subtrees to zero after a
        // choice. A filled triangle with a constant homogeneous position
        // cannot cover a pixel. Verify the optimization both by output and
        // by proving that the collapsed submission actually was skipped.
        BeginFrame();
        SetZWrite(false);
        const unsigned collapsedBefore=g_browserCollapsedModelDraws;
        PushMatrix();
        Scale(0,0,0);
        DrawCompiledGeometryInternal(geometry,1);
        PopMatrix();
        ASSERT_M(g_browserCollapsedModelDraws==collapsedBefore+1 &&
            pixel(left,0,0,0) && pixel(right,0,0,0),
            "Collapsed filled model must not submit or cover pixels");

        // A genuine polygon-line draw must leave the interior empty,
        // cover the requested four framebuffer pixels, honor face culling,
        // and restore fill drawing afterward. WebGL's no-op glPolygonMode
        // previously rendered the entire triangle in this first pass.
        SetMaterial(RageColor(0,0,0,0),RageColor(0,0,0,0),
            RageColor(1,1,1,1),RageColor(0,0,0,0),0);
        SetPolygonMode(POLYGON_LINE);
        SetLineWidth(4);
        SetCullMode(CULL_BACK);
        BeginFrame();
        SetZWrite(false);
        DrawCompiledGeometryInternal(geometry,1);
        const int edgeX=video.width/8;
        const bool outlineWidth=pixel(edgeX-1,255,255,255) &&
            pixel(edgeX+1,255,255,255) && pixel(edgeX-4,0,0,0) &&
            pixel(edgeX+4,0,0,0);
        const bool outlineInterior=pixel(left,0,0,0);
        SetCullMode(CULL_FRONT);
        BeginFrame();
        SetZWrite(false);
        DrawCompiledGeometryInternal(geometry,1);
        const bool outlineCull=pixel(edgeX,0,0,0);
        SetCullMode(CULL_BACK);
        SetPolygonMode(POLYGON_FILL);
        SetLineWidth(1);
        BeginFrame();
        SetZWrite(false);
        DrawCompiledGeometryInternal(geometry,1);
        const bool outlineFill=pixel(left,255,255,255) && pixel(edgeX-4,0,0,0);
        const bool outlineGL=glGetError()==GL_NO_ERROR;
        SetCullMode(CULL_NONE);
        LOG->Trace("Browser outline checks: width=%i interior=%i cull=%i fill=%i GL=%i",
            outlineWidth,outlineInterior,outlineCull,outlineFill,outlineGL);
        DeleteCompiledGeometry(geometry);

        // A visible final quad after the batch boundary ensures no dropped
        // or wrapped glyph/sprite indices. Earlier quads are offscreen.
        BeginFrame();
        SetZWrite(false);
        vector<RageSpriteVertex> quads(24580,verts[0]);
        for (int i=0; i<24576; ++i)
            quads[i].p=RageVector3(-100,-100,0);
        quads[24576]=verts[0]; quads[24577]=verts[1];
        quads[24578]=verts[3]; quads[24579]=verts[2];
        for (int i=24576; i<24580; ++i)
        {
            quads[i].c.r=30; quads[i].c.g=120; quads[i].c.b=220; quads[i].c.a=255;
        }
        DrawQuadsInternal(quads.data(),quads.size());
        const bool batchOK=pixel(left,30,120,220) && pixel(right,0,0,0);
        const bool geometryErrorsOK=glGetError()==GL_NO_ERROR;
        LOG->Trace("Browser geometry checks: mesh-local=%i batch=%i GL=%i",indicesOK,batchOK,geometryErrorsOK);
        LOG->Trace("Browser render extended: emission=%i reset=%i texture=%i glow=%i alpha-mask=%i update=%i line=%i",
            emissionOK,emissionResetOK,textureOK,glowOK,alphaMaskOK,updateOK,lineOK);
        LOG->Trace("Browser render pixels: strip=%i normal=%i additive=%i no-color=%i mask=%i light=%i GL=%i",
            stripOK, normalOK, addOK, noColorOK, maskOK, lightOK, errorOK);
        SetDefaultRenderStates();
        BeginFrame();
        EndFrame();
        SetZWrite(false);
    }
#endif

	// Log driver details
	LOG->Info( "OGL Vendor: %s", glGetString(GL_VENDOR) );
	LOG->Info( "OGL Renderer: %s", glGetString(GL_RENDERER) );
	LOG->Info( "OGL Version: %s", glGetString(GL_VERSION) );
	LOG->Info( "OGL Max texture size: %i", GetMaxTextureSize() );
	LOG->Info( "OGL Texture units: %i", g_iMaxTextureUnits );
	LOG->Info( "OGL Extensions: %s", glGetString(GL_EXTENSIONS) );
#ifndef __EMSCRIPTEN__
	LOG->Info( "GLU Version: %s", gluGetString(GLU_VERSION) );
#endif

	LogGLXDebugInformation();

	if( IsSoftwareRenderer() )
	{
		if( !bAllowUnacceleratedRenderer )
			return
				"Your system is reporting that OpenGL hardware acceleration is not available.  "
				"Please obtain an updated driver from your video card manufacturer.\n\n";
		LOG->Warn("This is a software renderer!");
	}

#if defined(_WINDOWS)
	/* GLDirect is a Direct3D wrapper for OpenGL.  It's rather buggy; and if in
	 * any case GLDirect can successfully render us, we should be able to do so
	 * too using Direct3D directly.  (If we can't, it's a bug that we can work
	 * around--if GLDirect can do it, so can we!) */
	if( !strncmp( (const char *) glGetString(GL_RENDERER), "GLDirect", 8 ) )
		return "GLDirect was detected.  GLDirect is not compatible with StepMania, and should be disabled.\n";
#endif

#if defined(UNIX) && !defined(__EMSCRIPTEN__)
	if( !glXIsDirect( g_X11Display, glXGetCurrentContext() ) )
	{
		if( !bAllowUnacceleratedRenderer )
			return "Your system is reporting that direct rendering is not available.  "
				"Please obtain an updated driver from your video card manufacturer.";

		LOG->Warn("Direct rendering is not enabled!");
	}
#endif

	/* Log this, so if people complain that the radar looks bad on their
	 * system we can compare them: */
#ifdef __EMSCRIPTEN__
    // WebGL exposes the aliased ranges, not the legacy smooth ranges.
    glGetFloatv(GL_ALIASED_LINE_WIDTH_RANGE, g_line_range);
    glGetFloatv(GL_ALIASED_POINT_SIZE_RANGE, g_point_range);
#else
	glGetFloatv(GL_LINE_WIDTH_RANGE, g_line_range);
	glGetFloatv(GL_POINT_SIZE_RANGE, g_point_range);
#endif

	InitScalingScript();

	return "";
}

void RageDisplay_OGL::Update(float fDeltaTime)
{
	wind->Update(fDeltaTime);
}

bool RageDisplay_OGL::IsSoftwareRenderer()
{
#if defined(WIN32)
	return 
		( strcmp((const char*)glGetString(GL_VENDOR),"Microsoft Corporation")==0 ) &&
		( strcmp((const char*)glGetString(GL_RENDERER),"GDI Generic")==0 );
#else
	return false;
#endif
}

RageDisplay_OGL::~RageDisplay_OGL()
{
	delete wind;
}

static void CheckPalettedTextures()
{
	CString error;
	do
	{
		if( !GLExt.HasExtension("GL_EXT_paletted_texture") )
		{
			error = "GL_EXT_paletted_texture missing";
			break;
		}

		if( GLExt.glColorTableEXT == NULL )
		{
			error = "glColorTableEXT missing";
			break;
		}

		if( GLExt.glGetColorTableParameterivEXT == NULL )
		{
			error = "glGetColorTableParameterivEXT missing";
			break;
		}

		/* Check to see if paletted textures really work. */
		GLenum glTexFormat = GL_PIXFMT_INFO[RageDisplay::FMT_PAL].internalfmt;
		GLenum glImageFormat = GL_PIXFMT_INFO[RageDisplay::FMT_PAL].format;
		GLenum glImageType = GL_PIXFMT_INFO[RageDisplay::FMT_PAL].type;

		int bits = 8;

		FlushGLErrors();
#define GL_CHECK_ERROR(f) \
{ \
	GLenum glError = glGetError(); \
	if( glError != GL_NO_ERROR ) { \
		error = ssprintf(f " failed (%s)", GLToString(glError).c_str() ); \
		break; \
	} \
}

		glTexImage2D(GL_PROXY_TEXTURE_2D,
				0, glTexFormat, 
				16, 16, 0,
				glImageFormat, glImageType, NULL);
		GL_CHECK_ERROR( "glTexImage2D" );

		GLuint ifmt = 0;
		glGetTexLevelParameteriv( GL_PROXY_TEXTURE_2D, 0, GLenum(GL_TEXTURE_INTERNAL_FORMAT), (GLint *)&ifmt );
		GL_CHECK_ERROR( "glGetTexLevelParameteriv(GL_TEXTURE_INTERNAL_FORMAT)" );
		if( ifmt != glTexFormat )
		{
			error = ssprintf( "Expected format %s, got %s instead",
					GLToString(glTexFormat).c_str(),
					GLToString(ifmt).c_str() );
			break;
		}

		GLubyte palette[256*4];
		memset(palette, 0, sizeof(palette));
		GLExt.glColorTableEXT(GL_PROXY_TEXTURE_2D, GL_RGBA8, 256, GL_RGBA, GL_UNSIGNED_BYTE, palette);
		GL_CHECK_ERROR( "glColorTableEXT" );

		GLint size = 0;
		glGetTexLevelParameteriv(GL_PROXY_TEXTURE_2D, 0, GLenum(GL_TEXTURE_INDEX_SIZE_EXT), &size);
		GL_CHECK_ERROR( "glGetTexLevelParameteriv(GL_TEXTURE_INDEX_SIZE_EXT)" );
		if( bits > size || size > 8 )
		{
			error = ssprintf("Expected %i-bit palette, got a %i-bit one instead", bits, int(size));
			break;
		}

		GLint RealWidth = 0;
		GLExt.glGetColorTableParameterivEXT(GL_PROXY_TEXTURE_2D, GL_COLOR_TABLE_WIDTH, &RealWidth);
		GL_CHECK_ERROR( "glGetColorTableParameterivEXT(GL_COLOR_TABLE_WIDTH)" );
		if( RealWidth != 1 << bits )
		{
			error = ssprintf("GL_COLOR_TABLE_WIDTH returned %i instead of %i", int(RealWidth), 1 << bits );
			break;
		}

		GLint RealFormat = 0;
		GLExt.glGetColorTableParameterivEXT(GL_PROXY_TEXTURE_2D, GL_COLOR_TABLE_FORMAT, &RealFormat);
		GL_CHECK_ERROR( "glGetColorTableParameterivEXT(GL_COLOR_TABLE_FORMAT)" );
		if( RealFormat != GL_RGBA8 )
		{
			error = ssprintf("GL_COLOR_TABLE_FORMAT returned %s instead of GL_RGBA8", GLToString(RealFormat).c_str() );
			break;
		}
	} while(0);
#undef GL_CHECK_ERROR

	if( error == "" )
		return;

	/* If 8-bit palettes don't work, disable them entirely--don't trust 4-bit
	 * palettes if it can't even get 8-bit ones right. */
	GLExt.glColorTableEXT = NULL;
	GLExt.glGetColorTableParameterivEXT = NULL;
	LOG->Info("Paletted textures disabled: %s.", error.c_str());
}

static void CheckReversePackedPixels()
{
	/* Try to create a texture. */
	FlushGLErrors();
	glTexImage2D(GL_PROXY_TEXTURE_2D,
				0, GL_RGBA, 
				16, 16, 0,
				GL_BGRA, GL_UNSIGNED_SHORT_1_5_5_5_REV, NULL);

	const GLenum glError = glGetError();
	if( glError == GL_NO_ERROR )
		g_bReversePackedPixelsWorks = true;
	else
	{
		g_bReversePackedPixelsWorks = false;
		LOG->Info("GL_UNSIGNED_SHORT_1_5_5_5_REV failed (%s), disabled",
			GLToString(glError).c_str() );
	}
}

void SetupExtensions()
{
#ifdef __EMSCRIPTEN__
	// WebGL 1 provides OpenGL ES 2.0 functionality; GLU is not available.
	g_glVersion = 20;
	g_gluVersion = 0;
#else
	const float fGLVersion = strtof( (const char *) glGetString(GL_VERSION), NULL );
	g_glVersion = int(roundf(fGLVersion * 10));

	const float fGLUVersion = strtof( (const char *) gluGetString(GLU_VERSION), NULL );
	g_gluVersion = int(roundf(fGLUVersion * 10));
#endif

	GLExt.Load( wind );

	g_iMaxTextureUnits = 1;
	if( GLExt.glActiveTextureARB != NULL )
		glGetIntegerv( GL_MAX_TEXTURE_UNITS_ARB, (GLint *) &g_iMaxTextureUnits );

#ifdef __EMSCRIPTEN__
	// WebGL cannot use desktop proxy textures, color index tables or BGRA uploads.
	g_bColorIndexTableWorks = false;
	g_bReversePackedPixelsWorks = false;
	GLExt.glColorTableEXT = NULL;
	GLExt.glGetColorTableParameterivEXT = NULL;
	GLExt.m_bGL_EXT_bgra = false;
#else
	CheckPalettedTextures();
	CheckReversePackedPixels();

	{
		GLint iMaxTableSize = 0;
		glGetIntegerv( GL_MAX_PIXEL_MAP_TABLE, &iMaxTableSize );
		if( iMaxTableSize < 256 )
		{
			/* The minimum GL_MAX_PIXEL_MAP_TABLE is 32; if it's not at least 256,
			 * we can't fit a palette in it, so we can't send paletted data as input
			 * for a non-paletted texture. */
			LOG->Info( "GL_MAX_PIXEL_MAP_TABLE is only %d", int(iMaxTableSize) );
			g_bColorIndexTableWorks = false;
		}
		else
			g_bColorIndexTableWorks = true;
	}
#endif
}

void RageDisplay_OGL::ResolutionChanged()
{
	// re-init the vertex shader
	InitScalingScript();

 	SetViewport(0,0);

	/* Clear any junk that's in the framebuffer. */
	if( BeginFrame() )
		EndFrame();
}

// Return true if mode change was successful.
// bNewDeviceOut is set true if a new device was created and textures
// need to be reloaded.
CString RageDisplay_OGL::TryVideoMode( VideoModeParams p, bool &bNewDeviceOut )
{
//	LOG->Trace( "RageDisplay_OGL::TryVideoMode( { .windowed=%d, .width=%d, .height=%d, .bpp=%d, .rate=%d, .vsync=%d )", p.windowed, p.width, p.height, p.bpp, p.rate, p.vsync );
	CString err;
	err = wind->TryVideoMode( p, bNewDeviceOut );
	if( err != "" )
		return err;	// failed to set video mode

	if( bNewDeviceOut )
	{
#ifdef __EMSCRIPTEN__
        g_BrowserTextureMinFilter.clear();
        browserGL.reset();
        ++g_browserGeometryGeneration;
        g_browserGeometryBytes=0;
        BrowserInstallGLCommandCoalescing();
#endif
		/* We have a new OpenGL context, so we have to tell our textures that
		 * their OpenGL texture number is invalid. */
		if(TEXTUREMAN)
			TEXTUREMAN->InvalidateTextures();

		/* Recreate all vertex buffers. */
		InvalidateAllGeometry();
	}

	this->SetDefaultRenderStates();

	/* Now that we've initialized, we can search for extensions (some of which
	 * we may need to set up the video mode). */
	SetupExtensions();

	/* Set vsync the Windows way, if we can.  (What other extensions are there
	 * to do this, for other archs?) */
	if( GLExt.wglSwapIntervalEXT )
	    GLExt.wglSwapIntervalEXT(p.vsync);
	
	ResolutionChanged();

	return "";	// successfully set mode
}

void RageDisplay_OGL::SetViewport(int shift_left, int shift_down)
{
	/* left and down are on a 0..SCREEN_WIDTH, 0..SCREEN_HEIGHT scale.
	 * Scale them to the actual viewport range. */
	shift_left = int( shift_left * float(wind->GetVideoModeParams().width) / SCREEN_WIDTH );
	shift_down = int( shift_down * float(wind->GetVideoModeParams().height) / SCREEN_HEIGHT );

	glViewport(shift_left, -shift_down, wind->GetVideoModeParams().width, wind->GetVideoModeParams().height);
}

int RageDisplay_OGL::GetMaxTextureSize() const
{
	GLint size;
	glGetIntegerv(GL_MAX_TEXTURE_SIZE, &size);
	return size;
}

bool RageDisplay_OGL::BeginFrame()
{
	glClearColor( 0,0,0,1 );
	SetZWrite( true );
    glClear( GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT );
	return true;
}

void RageDisplay_OGL::EndFrame()
{
    // Keep ordered command submission and native presentation. Measure
    // swap separately so compositor/driver backpressure isn't confused
    // with CPU geometry or state dispatch.
#ifdef __EMSCRIPTEN__
    const double began=emscripten_get_now();
    BrowserFlushDeferredGL();
#endif
	glFlush();
#ifdef __EMSCRIPTEN__
    const double flushed=emscripten_get_now();
#endif
	wind->SwapBuffers();
#ifdef __EMSCRIPTEN__
    const double swapped=emscripten_get_now();
    BrowserGLFrameStats(browserGL.submitted,browserGL.skipped,flushed-began,swapped-flushed,
        g_browserModelIndexUploads,g_browserModelVertexUploads,g_browserModelDraws,
        g_browserCachedModelDraws,unsigned(g_browserGeometryBytes),g_browserCollapsedModelDraws);
    browserGL.submitted=browserGL.skipped=0;
    g_browserModelIndexUploads=g_browserModelVertexUploads=g_browserModelDraws=g_browserCachedModelDraws=0;
    g_browserCollapsedModelDraws=0;
#endif
	ProcessStatsOnFlip();
}

RageSurface* RageDisplay_OGL::CreateScreenshot()
{
	int width = wind->GetVideoModeParams().width;
	int height = wind->GetVideoModeParams().height;

	const PixelFormatDesc &desc = PIXEL_FORMAT_DESC[FMT_RGBA8];
	RageSurface *image = CreateSurface( width, height, desc.bpp,
		desc.masks[0], desc.masks[1], desc.masks[2], 0 );

	FlushGLErrors();

#ifndef __EMSCRIPTEN__
	glReadBuffer( GL_FRONT );
	AssertNoGLError();
#endif
	
	glReadPixels(0, 0, wind->GetVideoModeParams().width, wind->GetVideoModeParams().height, GL_RGBA,
	             GL_UNSIGNED_BYTE, image->pixels);
	AssertNoGLError();

	RageSurfaceUtils::FlipVertically( image );

	return image;
}

RageDisplay::VideoModeParams RageDisplay_OGL::GetVideoModeParams() const { return wind->GetVideoModeParams(); }

static void SetupVertices( const RageSpriteVertex v[], int iNumVerts )
{
#ifdef __EMSCRIPTEN__
    // Legacy GL emulation's separate-array path repacks every draw into a
    // fixed 2 MiB scratch buffer. Supply its native interleaved fast path
    // instead, with explicit BGRA -> RGBA color conversion.
    struct BrowserSpriteVertex
    {
        RageVector3 p,n;
        GLubyte color[4];
        RageVector2 t;
    };
    static_assert(sizeof(BrowserSpriteVertex)==36,"Unexpected browser sprite layout");
    static vector<BrowserSpriteVertex> packed;
    packed.resize(iNumVerts);
    for (int i=0; i<iNumVerts; ++i)
    {
        packed[i].p=v[i].p;
        packed[i].n=v[i].n;
        packed[i].t=v[i].t;
        packed[i].color[0]=v[i].c.r;
        packed[i].color[1]=v[i].c.g;
        packed[i].color[2]=v[i].c.b;
        packed[i].color[3]=v[i].c.a;
    }
    const GLsizei stride=sizeof(BrowserSpriteVertex);
    glEnableClientState(GL_VERTEX_ARRAY);
    glVertexPointer(3,GL_FLOAT,stride,&packed[0].p);
    glEnableClientState(GL_COLOR_ARRAY);
    glColorPointer(4,GL_UNSIGNED_BYTE,stride,packed[0].color);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glTexCoordPointer(2,GL_FLOAT,stride,&packed[0].t);
    glEnableClientState(GL_NORMAL_ARRAY);
    glNormalPointer(GL_FLOAT,stride,&packed[0].n);
#else
	static float *Vertex, *Texture, *Normal;	
	static GLubyte *Color;
	static int Size = 0;
	if(iNumVerts > Size)
	{
		Size = iNumVerts;
		delete [] Vertex;
		delete [] Color;
		delete [] Texture;
		delete [] Normal;
		Vertex = new float[Size*3];
		Color = new GLubyte[Size*4];
		Texture = new float[Size*2];
		Normal = new float[Size*3];
	}

	for(unsigned i = 0; i < unsigned(iNumVerts); ++i)
	{
		Vertex[i*3+0]  = v[i].p[0];
		Vertex[i*3+1]  = v[i].p[1];
		Vertex[i*3+2]  = v[i].p[2];
		Color[i*4+0]   = v[i].c.r;
		Color[i*4+1]   = v[i].c.g;
		Color[i*4+2]   = v[i].c.b;
		Color[i*4+3]   = v[i].c.a;
		Texture[i*2+0] = v[i].t[0];
		Texture[i*2+1] = v[i].t[1];
		Normal[i*3+0] = v[i].n[0];
		Normal[i*3+1] = v[i].n[1];
		Normal[i*3+2] = v[i].n[2];
	}
	glEnableClientState(GL_VERTEX_ARRAY);
	glVertexPointer(3, GL_FLOAT, 0, Vertex);

	glEnableClientState(GL_COLOR_ARRAY);
	glColorPointer(4, GL_UNSIGNED_BYTE, 0, Color);

	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	glTexCoordPointer(2, GL_FLOAT, 0, Texture);

	glEnableClientState(GL_NORMAL_ARRAY);
	glNormalPointer(GL_FLOAT, 0, Normal);
#endif
}

#ifdef __EMSCRIPTEN__
// Stay below the SDK's 2 MiB temporary upload buffer and the 16-bit
// emulated quad index limit. Preserve primitive boundaries and strip winding.
static void BrowserDrawSpriteArrays(const RageSpriteVertex *v,int count,GLenum mode)
{
    const int limit=24576; // divisible by 2, 3 and 4
    if (count<=limit)
    {
        if (count>0)
        {
            SetupVertices(v,count);
            glDrawArrays(mode,0,count);
        }
        return;
    }
    if (mode==GL_TRIANGLE_FAN)
    {
        static vector<RageSpriteVertex> fan;
        for (int rim=1; rim<count-1;)
        {
            int n=min(limit-1,count-rim);
            fan.resize(n+1);
            fan[0]=v[0];
            std::copy(v+rim,v+rim+n,fan.begin()+1);
            SetupVertices(fan.data(),n+1);
            glDrawArrays(mode,0,n+1);
            rim+=n-1;
        }
        return;
    }
    for (int offset=0; offset<count;)
    {
        int n=min(limit,count-offset);
        SetupVertices(v+offset,n);
        glDrawArrays(mode,0,n);
        if (offset+n==count)
            break;
        offset+=n-(mode==GL_TRIANGLE_STRIP ? 2 : 0);
    }
}

struct BrowserModelVertex
{
    RageVector3 p,n;
    RageVector2 t;
};
static_assert(sizeof(BrowserModelVertex)==32,"Unexpected browser model layout");

// Invert the complete projection/model-view matrix so line expansion in
// framebuffer pixels can be submitted through the original fixed-function
// pipeline. Unlike drawing in identity clip space this retains lighting,
// texture matrices and perspective interpolation.
static bool BrowserInverseMatrix(const RageMatrix& matrix,RageMatrix& inverse)
{
    double a[4][8]={};
    for (int r=0;r<4;++r)
    {
        for (int c=0;c<4;++c) a[r][c]=matrix.m[r][c];
        a[r][r+4]=1;
    }
    for (int c=0;c<4;++c)
    {
        int pivot=c;
        for (int r=c+1;r<4;++r)
            if (std::fabs(a[r][c])>std::fabs(a[pivot][c])) pivot=r;
        if (!(std::fabs(a[pivot][c])>1e-14)) return false;
        for (int k=0;k<8;++k) std::swap(a[c][k],a[pivot][k]);
        const double divisor=a[c][c];
        for (int k=0;k<8;++k) a[c][k]/=divisor;
        for (int r=0;r<4;++r)
        {
            if (r==c) continue;
            const double factor=a[r][c];
            for (int k=0;k<8;++k) a[r][k]-=factor*a[c][k];
        }
    }
    for (int r=0;r<4;++r)
        for (int c=0;c<4;++c)
            inverse.m[r][c]=float(a[r][c+4]);
    return true;
}

struct BrowserOutlineVertex
{
    RageVector4 clip;
    RageVector3 normal;
    RageVector2 uv;
};

static float BrowserClipDistance(const RageVector4& p,int plane)
{
    switch (plane)
    {
        case 0: return p.w+p.x;
        case 1: return p.w-p.x;
        case 2: return p.w+p.y;
        case 3: return p.w-p.y;
        case 4: return p.w+p.z;
        default: return p.w-p.z;
    }
}

// Clip before dividing by w. Edges crossing the eye/near plane must
// never produce enormous or reversed screen-space line triangles.
static int BrowserClipTriangle(BrowserOutlineVertex (&polygon)[12])
{
    int count=3;
    BrowserOutlineVertex clipped[12];
    for (int plane=0;plane<6 && count;++plane)
    {
        int out=0;
        BrowserOutlineVertex previous=polygon[count-1];
        float d0=BrowserClipDistance(previous.clip,plane);
        for (int i=0;i<count;++i)
        {
            const BrowserOutlineVertex& current=polygon[i];
            const float d1=BrowserClipDistance(current.clip,plane);
            if ((d0>=0)!=(d1>=0))
            {
                const float t=d0/(d0-d1);
                ASSERT(out<12);
                BrowserOutlineVertex& intersection=clipped[out++];
                intersection.clip=previous.clip*(1-t)+current.clip*t;
                intersection.normal=previous.normal*(1-t)+current.normal*t;
                intersection.uv=previous.uv*(1-t)+current.uv*t;
            }
            if (d1>=0)
            {
                ASSERT(out<12);
                clipped[out++]=current;
            }
            previous=current;
            d0=d1;
        }
        count=out;
        std::copy(clipped,clipped+count,polygon);
    }
    return count;
}

static bool BrowserOutlineCorner(const BrowserOutlineVertex& source,float x,float y,
                                 const RageMatrix& inverse,BrowserModelVertex& target)
{
    RageVector4 clip=source.clip,object;
    clip.x+=x*clip.w;
    clip.y+=y*clip.w;
    RageVec4TransformCoord(&object,&clip,&inverse);
    if (!(fabsf(object.w)>1e-8f)) return false;
    target.p=RageVector3(object.x/object.w,object.y/object.w,object.z/object.w);
    target.n=source.normal;
    target.t=source.uv;
    return std::isfinite(target.p.x) && std::isfinite(target.p.y) && std::isfinite(target.p.z);
}

static void BrowserDrawModelOutline(const BrowserModelVertex* vertices,
                                    const msTriangle* triangles,int count)
{
    RageMatrix mvp,inverse;
    RageMatrixMultiply(&mvp,&g_BrowserProjection,&g_BrowserModelView);
    if (!BrowserInverseMatrix(mvp,inverse)) return;
    GLint viewport[4];
    glGetIntegerv(GL_VIEWPORT,viewport);
    if (viewport[2]<=0 || viewport[3]<=0) return;
    const float width=viewport[2],height=viewport[3];
    // Clip/cull the source polygon, not the triangles used to rasterize
    // its boundary. Keep original GL culling for the subsequent fill pass.
    glDisable(GL_CULL_FACE);
    static vector<BrowserModelVertex> batch;
    batch.clear();
    auto flush=[&]() {
        if (batch.empty()) return;
        const GLsizei stride=sizeof(BrowserModelVertex);
        glEnableClientState(GL_VERTEX_ARRAY);
        glVertexPointer(3,GL_FLOAT,stride,&batch[0].p);
        glDisableClientState(GL_COLOR_ARRAY);
        glEnableClientState(GL_NORMAL_ARRAY);
        glNormalPointer(GL_FLOAT,stride,&batch[0].n);
        glEnableClientState(GL_TEXTURE_COORD_ARRAY);
        glTexCoordPointer(2,GL_FLOAT,stride,&batch[0].t);
        glDrawArrays(GL_TRIANGLES,0,batch.size());
        batch.clear();
    };
    for (int i=0;i<count;++i)
    {
        BrowserOutlineVertex polygon[12];
        for (int k=0;k<3;++k)
        {
            const BrowserModelVertex& v=vertices[triangles[i].nVertexIndices[k]];
            const RageVector4 object(v.p.x,v.p.y,v.p.z,1);
            RageVec4TransformCoord(&polygon[k].clip,&object,&mvp);
            polygon[k].normal=v.n;
            polygon[k].uv=v.t;
        }
        const int corners=BrowserClipTriangle(polygon);
        if (corners<3) continue;
        bool valid=true;
        for (int k=0;k<corners;++k)
            valid=valid && polygon[k].clip.w>1e-7f;
        if (!valid) continue;
        float area=0;
        for (int k=0;k<corners;++k)
        {
            const RageVector4& a=polygon[k].clip;
            const RageVector4& b=polygon[(k+1)%corners].clip;
            area+=(a.x*b.y-a.y*b.x)/(a.w*b.w);
        }
        if (!(fabsf(area)>1e-12f) ||
            (g_BrowserCullMode==CULL_BACK && area<0) ||
            (g_BrowserCullMode==CULL_FRONT && area>0))
            continue;

        for (int k=0;k<corners;++k)
        {
            const BrowserOutlineVertex& a=polygon[k];
            const BrowserOutlineVertex& b=polygon[(k+1)%corners];
            const float dx=(b.clip.x/b.clip.w-a.clip.x/a.clip.w)*width*0.5f;
            const float dy=(b.clip.y/b.clip.w-a.clip.y/a.clip.w)*height*0.5f;
            const float length=sqrtf(dx*dx+dy*dy);
            if (!(length>1e-6f)) continue;
            // Half-width expressed in NDC; use square caps so adjoining
            // polygon edges do not leave small holes at their vertices.
            const float tx=dx/length*g_BrowserLineWidth/width;
            const float ty=dy/length*g_BrowserLineWidth/height;
            const float nx=-dy/length*g_BrowserLineWidth/width;
            const float ny=dx/length*g_BrowserLineWidth/height;
            BrowserModelVertex v[4];
            if (!BrowserOutlineCorner(a,-tx+nx,-ty+ny,inverse,v[0]) ||
                !BrowserOutlineCorner(a,-tx-nx,-ty-ny,inverse,v[1]) ||
                !BrowserOutlineCorner(b, tx-nx, ty-ny,inverse,v[2]) ||
                !BrowserOutlineCorner(b, tx+nx, ty+ny,inverse,v[3]))
                continue;
            batch.push_back(v[0]); batch.push_back(v[1]); batch.push_back(v[2]);
            batch.push_back(v[0]); batch.push_back(v[2]); batch.push_back(v[3]);
            if (batch.size()>=8190) flush();
        }
    }
    flush();
    if (g_BrowserCullMode!=CULL_NONE)
    {
        glEnable(GL_CULL_FACE);
        glCullFace(g_BrowserCullMode==CULL_BACK?GL_BACK:GL_FRONT);
    }
}
#endif

void RageDisplay_OGL::SendCurrentMatrices()
{
	RageMatrix projection;
	RageMatrixMultiply( &projection, GetCentering(), GetProjectionTop() );
	glMatrixMode( GL_PROJECTION );
	glLoadMatrixf( (const float*)&projection );

	// OpenGL has just "modelView", whereas D3D has "world" and "view"
	RageMatrix modelView;
	RageMatrixMultiply( &modelView, GetViewTop(), GetWorldTop() );
#ifdef __EMSCRIPTEN__
    g_BrowserModelView = modelView;
    g_BrowserProjection = projection;
    g_BrowserTextureMatrix = *GetTextureTop();
#endif
	glMatrixMode( GL_MODELVIEW );
	glLoadMatrixf( (const float*)&modelView );

	glMatrixMode( GL_TEXTURE );
	glLoadMatrixf( (const float*)GetTextureTop() );
}

class RageCompiledGeometrySWOGL : public RageCompiledGeometry
{
public:
#ifdef __EMSCRIPTEN__
    ~RageCompiledGeometrySWOGL() { BrowserReleaseBuffers(); }
#endif
	
	void Allocate( const vector<msMesh> &vMeshes )
	{
		m_vPosition.resize( GetTotalVertices() );
		m_vTexture.resize( GetTotalVertices() );
		m_vNormal.resize( GetTotalVertices() );
		m_vTexMatrixScale.resize( GetTotalVertices() );
		m_vTriangles.resize( GetTotalTriangles() );
#ifdef __EMSCRIPTEN__
        BrowserReleaseBuffers();
        m_vBrowserVertices.resize(GetTotalVertices());
        m_browserVertexDirty=m_browserIndexDirty=true;
#endif
	}
	void Change( const vector<msMesh> &vMeshes )
	{
		for( unsigned i=0; i<vMeshes.size(); i++ )
		{
			const MeshInfo& meshInfo = m_vMeshInfo[i];
			const msMesh& mesh = vMeshes[i];
			const vector<RageModelVertex> &Vertices = mesh.Vertices;
			const vector<msTriangle> &Triangles = mesh.Triangles;

			for( unsigned j=0; j<Vertices.size(); j++ )
			{
				m_vPosition[meshInfo.iVertexStart+j] = Vertices[j].p;
				m_vTexture[meshInfo.iVertexStart+j] = Vertices[j].t;
				m_vNormal[meshInfo.iVertexStart+j] = Vertices[j].n;
				m_vTexMatrixScale[meshInfo.iVertexStart+j] = Vertices[j].TextureMatrixScale;
#ifdef __EMSCRIPTEN__
                BrowserModelVertex &v=m_vBrowserVertices[meshInfo.iVertexStart+j];
                BrowserModelVertex next;
                next.p=Vertices[j].p;
                next.n=Vertices[j].n;
                next.t=Vertices[j].t;
                if(memcmp(&v,&next,sizeof(v)))m_browserVertexDirty=true;
                v=next;
#endif
			}

			for( unsigned j=0; j<Triangles.size(); j++ )
				for( unsigned k=0; k<3; k++ )
				{
#ifdef __EMSCRIPTEN__
                    // Each mesh gets its own vertex base. Absolute uint16
                    // indices silently wrap after 65536 combined vertices.
                    const int index=Triangles[j].nVertexIndices[k];
                    ASSERT(index<meshInfo.iVertexCount);
                    uint16_t &old=m_vTriangles[meshInfo.iTriangleStart+j].nVertexIndices[k];
                    if(old!=uint16_t(index))m_browserIndexDirty=true;
                    old=uint16_t(index);
#else
					int iVertexIndexInVBO = meshInfo.iVertexStart + Triangles[j].nVertexIndices[k];
					m_vTriangles[meshInfo.iTriangleStart+j].nVertexIndices[k] = (uint16_t) iVertexIndexInVBO;
#endif
				}
		}
	}
	void Draw( int iMeshIndex ) const
	{
		TurnOffHardwareVBO();

		const MeshInfo& meshInfo = m_vMeshInfo[iMeshIndex];
        if (!meshInfo.iVertexCount || !meshInfo.iTriangleCount)
            return;

#ifdef __EMSCRIPTEN__
        // The SDK's glDrawElements calls prepareClientAttributes with the
        // INDEX count, not the vertex count. Planar arrays therefore read
        // beyond the source or omit high sparse indices. Interleaved
        // attributes skip that repack entirely.
        const BrowserModelVertex *vertices=&m_vBrowserVertices[meshInfo.iVertexStart];
        static vector<BrowserModelVertex> transformed;
        const bool scaled=meshInfo.bNeedsTextureMatrixScale;
        if (g_bBrowserSphereMap || scaled)
        {
            transformed.assign(vertices,vertices+meshInfo.iVertexCount);
            static bool loggedScaled=false;
            for (int j=0; j<meshInfo.iVertexCount; ++j)
            {
                const int i=meshInfo.iVertexStart+j;
                const RageVector2 uv=g_bBrowserSphereMap ?
                    BrowserSphereUV(m_vPosition[i],m_vNormal[i]) : m_vTexture[i];
                transformed[j].t=scaled ? BrowserScaledUV(uv,m_vTexMatrixScale[i],
                    g_BrowserTextureMatrix) : uv;
                if (scaled && !loggedScaled)
                {
                    const RageVector2 unmasked=BrowserScaledUV(uv,RageVector2(1,1),g_BrowserTextureMatrix);
                    if (fabsf(transformed[j].t.x-unmasked.x)>1e-5f ||
                        fabsf(transformed[j].t.y-unmasked.y)>1e-5f)
                    {
                        loggedScaled=true;
                        LOG->Trace("Browser fixed UV regression: protected model coordinates from texture scroll");
                    }
                }
            }
            vertices=transformed.data();
        }
        // SwiftShader/ANGLE previously uploaded the same mesh indices and
        // vertices on every note draw; the single temporary index buffer
        // caused render-pass interruptions. Keep immutable mesh data resident,
        // retaining the native CPU UV/outline path where it is required.
        const bool filled=g_BrowserPolygonMode!=POLYGON_LINE;
        const bool indexed=filled && meshInfo.iVertexCount>1 && BrowserBindIndices();
        const bool resident=indexed && !scaled && !g_bBrowserSphereMap && BrowserBindVertices();
        const uintptr_t vertexBase=resident?
            size_t(meshInfo.iVertexStart)*sizeof(BrowserModelVertex):
            reinterpret_cast<uintptr_t>(vertices);
        glEnableClientState(GL_VERTEX_ARRAY);
        glVertexPointer(3,GL_FLOAT,sizeof(BrowserModelVertex),
            reinterpret_cast<const void*>(vertexBase+offsetof(BrowserModelVertex,p)));
        glDisableClientState(GL_COLOR_ARRAY);
        glEnableClientState(GL_TEXTURE_COORD_ARRAY);
        glTexCoordPointer(2,GL_FLOAT,sizeof(BrowserModelVertex),
            reinterpret_cast<const void*>(vertexBase+offsetof(BrowserModelVertex,t)));
        glEnableClientState(GL_NORMAL_ARRAY);
        glNormalPointer(GL_FLOAT,sizeof(BrowserModelVertex),
            reinterpret_cast<const void*>(vertexBase+offsetof(BrowserModelVertex,n)));
        if (scaled)
        {
            glMatrixMode(GL_TEXTURE);
            glLoadIdentity();
        }
        if (g_BrowserPolygonMode==POLYGON_LINE)
            BrowserDrawModelOutline(vertices,&m_vTriangles[meshInfo.iTriangleStart],
                                    meshInfo.iTriangleCount);
        else
        {
            // Each local uint16 vertex address fits the 2 MiB vertex upload.
            // Bound index uploads independently, including unusually large meshes.
            const int limit=8192;
            for (int first=0; first<meshInfo.iTriangleCount; first+=limit)
            {
                const int n=min(limit,meshInfo.iTriangleCount-first);
                ++g_browserModelDraws;
                if(indexed){
                    ++g_browserCachedModelDraws;
                    // In the pinned Emscripten SDK, the explicit range
                    // prevents the client-array path from interpreting an
                    // element-buffer offset as a Wasm pointer.
                    glDrawRangeElements(GL_TRIANGLES,0,meshInfo.iVertexCount-1,
                        n*3,GL_UNSIGNED_SHORT,reinterpret_cast<const void*>(
                        size_t(meshInfo.iTriangleStart+first)*sizeof(msTriangle)));
                }else glDrawElements(GL_TRIANGLES,n*3,GL_UNSIGNED_SHORT,
                    &m_vTriangles[meshInfo.iTriangleStart+first]);
            }
        }
        if(indexed)glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,0);
        if(resident)glBindBuffer(GL_ARRAY_BUFFER,0);
        if (scaled)
            glLoadMatrixf((const float*)&g_BrowserTextureMatrix);
#else
		glEnableClientState(GL_VERTEX_ARRAY);
		glVertexPointer(3, GL_FLOAT, 0, &m_vPosition[0]);
		glDisableClientState(GL_COLOR_ARRAY);
		glEnableClientState(GL_TEXTURE_COORD_ARRAY);
		glTexCoordPointer(2, GL_FLOAT, 0, &m_vTexture[0]);
		glEnableClientState(GL_NORMAL_ARRAY);
		glNormalPointer(GL_FLOAT, 0, &m_vNormal[0]);
		glDrawElements(GL_TRIANGLES,meshInfo.iTriangleCount*3,GL_UNSIGNED_SHORT,
			&m_vTriangles[0]+meshInfo.iTriangleStart);
#endif
	}

protected:
	vector<RageVector3> m_vPosition;
	vector<RageVector2> m_vTexture;
	vector<RageVector3> m_vNormal;
	vector<msTriangle>	m_vTriangles;
	vector<RageVector2>	m_vTexMatrixScale;
#ifdef __EMSCRIPTEN__
    vector<BrowserModelVertex> m_vBrowserVertices;
    mutable GLuint m_browserVertices=0,m_browserIndices=0;
    mutable unsigned m_browserGeneration=0;
    mutable size_t m_browserVertexBytes=0,m_browserIndexBytes=0;
    mutable bool m_browserVertexDirty=true,m_browserIndexDirty=true;

    void BrowserReleaseBuffers() const
    {
        if(m_browserGeneration==g_browserGeometryGeneration){
            if(m_browserVertices)glDeleteBuffers(1,&m_browserVertices);
            if(m_browserIndices)glDeleteBuffers(1,&m_browserIndices);
            g_browserGeometryBytes-=m_browserVertexBytes+m_browserIndexBytes;
        }
        m_browserVertices=m_browserIndices=0;
        m_browserVertexBytes=m_browserIndexBytes=0;
        m_browserVertexDirty=m_browserIndexDirty=true;
        m_browserGeneration=g_browserGeometryGeneration;
    }

    bool BrowserBindBuffer(GLenum target,GLuint &name,size_t &allocated,
        bool &dirty,const void *data,size_t bytes,unsigned &uploads) const
    {
        if(m_browserGeneration!=g_browserGeometryGeneration)BrowserReleaseBuffers();
        if(!bytes || bytes>BROWSER_GEOMETRY_BUDGET-g_browserGeometryBytes+allocated)
            return false;
        if(!name){
            glGenBuffers(1,&name);
            if(!name)return false;
            dirty=true;
        }
        glBindBuffer(target,name);
        if(dirty || bytes!=allocated){
            glBufferData(target,bytes,data,GL_STATIC_DRAW);
            g_browserGeometryBytes=g_browserGeometryBytes-allocated+bytes;
            allocated=bytes;
            dirty=false;
            ++uploads;
        }
        return true;
    }

    bool BrowserBindIndices() const
    {
        return BrowserBindBuffer(GL_ELEMENT_ARRAY_BUFFER,m_browserIndices,m_browserIndexBytes,
            m_browserIndexDirty,m_vTriangles.data(),m_vTriangles.size()*sizeof(msTriangle),
            g_browserModelIndexUploads);
    }
    bool BrowserBindVertices() const
    {
        return BrowserBindBuffer(GL_ARRAY_BUFFER,m_browserVertices,m_browserVertexBytes,
            m_browserVertexDirty,m_vBrowserVertices.data(),m_vBrowserVertices.size()*sizeof(BrowserModelVertex),
            g_browserModelVertexUploads);
    }
#endif
};

class RageCompiledGeometryHWOGL : public RageCompiledGeometrySWOGL
{
protected:
	// vertex buffer object names
	GLuint m_nPositions;
	GLuint m_nTextureCoords;
	GLuint m_nNormals;
	GLuint m_nTriangles;
	GLuint m_nTextureMatrixScale;

	void AllocateBuffers();
	void UploadData();

public:
	RageCompiledGeometryHWOGL();
	~RageCompiledGeometryHWOGL();

	/* This is called when our OpenGL context is invalidated. */
	void Invalidate();
	
	void Allocate( const vector<msMesh> &vMeshes );
	void Change( const vector<msMesh> &vMeshes );
	void Draw( int iMeshIndex ) const;
};

static set<RageCompiledGeometryHWOGL *> g_GeometryList;
static void InvalidateAllGeometry()
{
	set<RageCompiledGeometryHWOGL *>::iterator it;
	for( it = g_GeometryList.begin(); it != g_GeometryList.end(); ++it )
		(*it)->Invalidate();
}

RageCompiledGeometryHWOGL::RageCompiledGeometryHWOGL()
{
	g_GeometryList.insert( this );
	m_nPositions = m_nTextureCoords = m_nNormals = m_nTriangles = m_nTextureMatrixScale = 0;

	AllocateBuffers();
}

RageCompiledGeometryHWOGL::~RageCompiledGeometryHWOGL()
{
	g_GeometryList.erase( this );
	FlushGLErrors();

	GLExt.glDeleteBuffersARB( 1, &m_nPositions );
	AssertNoGLError();
	GLExt.glDeleteBuffersARB( 1, &m_nTextureCoords );
	AssertNoGLError();
	GLExt.glDeleteBuffersARB( 1, &m_nNormals );
	AssertNoGLError();
	GLExt.glDeleteBuffersARB( 1, &m_nTriangles );
	AssertNoGLError();
	GLExt.glDeleteBuffersARB( 1, &m_nTextureMatrixScale );
	AssertNoGLError();
}

void RageCompiledGeometryHWOGL::AllocateBuffers()
{
	FlushGLErrors();

	if( !m_nPositions )
	{
		GLExt.glGenBuffersARB( 1, &m_nPositions );
		AssertNoGLError();
	}

	if( !m_nTextureCoords )
	{
		GLExt.glGenBuffersARB( 1, &m_nTextureCoords );
		AssertNoGLError();
	}

	if( !m_nNormals )
	{
		GLExt.glGenBuffersARB( 1, &m_nNormals );
		AssertNoGLError();
	}

	if( !m_nTriangles )
	{
		GLExt.glGenBuffersARB( 1, &m_nTriangles );
		AssertNoGLError();
	}

	if( !m_nTextureMatrixScale )
	{
		GLExt.glGenBuffersARB( 1, &m_nTextureMatrixScale );
		AssertNoGLError();
	}
}

void RageCompiledGeometryHWOGL::UploadData()
{
	GLExt.glBindBufferARB( GL_ARRAY_BUFFER_ARB, m_nPositions );
	GLExt.glBufferDataARB( 
		GL_ARRAY_BUFFER_ARB, 
		GetTotalVertices()*sizeof(RageVector3), 
		&m_vPosition[0], 
		GL_STATIC_DRAW_ARB );
//		AssertNoGLError();

	GLExt.glBindBufferARB( GL_ARRAY_BUFFER_ARB, m_nTextureCoords );
	GLExt.glBufferDataARB( 
		GL_ARRAY_BUFFER_ARB, 
		GetTotalVertices()*sizeof(RageVector2), 
		&m_vTexture[0], 
		GL_STATIC_DRAW_ARB );
//		AssertNoGLError();

	GLExt.glBindBufferARB( GL_ARRAY_BUFFER_ARB, m_nNormals );
	GLExt.glBufferDataARB( 
		GL_ARRAY_BUFFER_ARB, 
		GetTotalVertices()*sizeof(RageVector3), 
		&m_vNormal[0], 
		GL_STATIC_DRAW_ARB );
//		AssertNoGLError();

	GLExt.glBindBufferARB( GL_ELEMENT_ARRAY_BUFFER_ARB, m_nTriangles );
	GLExt.glBufferDataARB( 
		GL_ELEMENT_ARRAY_BUFFER_ARB, 
		GetTotalTriangles()*sizeof(msTriangle), 
		&m_vTriangles[0], 
		GL_STATIC_DRAW_ARB );
//		AssertNoGLError();


	if( m_bNeedsTextureMatrixScale )
	{
		GLExt.glBindBufferARB( GL_ARRAY_BUFFER_ARB, m_nTextureMatrixScale );
		GLExt.glBufferDataARB( 
			GL_ARRAY_BUFFER_ARB, 
			GetTotalVertices()*sizeof(RageVector2),
			&m_vTexMatrixScale[0],
			GL_STATIC_DRAW_ARB );
	}
}

void RageCompiledGeometryHWOGL::Invalidate()
{
	/* Our vertex buffers no longer exist.  Reallocate and reupload. */
	m_nPositions = m_nTextureCoords = m_nNormals = m_nTriangles = m_nTextureMatrixScale = 0;
	AllocateBuffers();
	UploadData();
}

void RageCompiledGeometryHWOGL::Allocate( const vector<msMesh> &vMeshes )
{
	RageCompiledGeometrySWOGL::Allocate( vMeshes );
	GLExt.glBindBufferARB( GL_ARRAY_BUFFER_ARB, m_nPositions );
	GLExt.glBufferDataARB( 
		GL_ARRAY_BUFFER_ARB, 
		GetTotalVertices()*sizeof(RageVector3), 
		NULL, 
		GL_STATIC_DRAW_ARB );
	AssertNoGLError();

	GLExt.glBindBufferARB( GL_ARRAY_BUFFER_ARB, m_nTextureCoords );
	GLExt.glBufferDataARB( 
		GL_ARRAY_BUFFER_ARB, 
		GetTotalVertices()*sizeof(RageVector2), 
		NULL, 
		GL_STATIC_DRAW_ARB );
	AssertNoGLError();

	GLExt.glBindBufferARB( GL_ARRAY_BUFFER_ARB, m_nNormals );
	GLExt.glBufferDataARB( 
		GL_ARRAY_BUFFER_ARB, 
		GetTotalVertices()*sizeof(RageVector3), 
		NULL, 
		GL_STATIC_DRAW_ARB );
	AssertNoGLError();

	GLExt.glBindBufferARB( GL_ELEMENT_ARRAY_BUFFER_ARB, m_nTriangles );
	GLExt.glBufferDataARB( 
		GL_ELEMENT_ARRAY_BUFFER_ARB, 
		GetTotalTriangles()*sizeof(msTriangle), 
		NULL, 
		GL_STATIC_DRAW_ARB );
	AssertNoGLError();

	GLExt.glBindBufferARB( GL_ARRAY_BUFFER_ARB, m_nTextureMatrixScale );
	GLExt.glBufferDataARB( 
		GL_ARRAY_BUFFER_ARB, 
		GetTotalVertices()*sizeof(RageVector2), 
		NULL,
		GL_STATIC_DRAW_ARB );
}

void RageCompiledGeometryHWOGL::Change( const vector<msMesh> &vMeshes )
{
	RageCompiledGeometrySWOGL::Change( vMeshes );

	UploadData();
}

void RageCompiledGeometryHWOGL::Draw( int iMeshIndex ) const
{
	FlushGLErrors();

	const MeshInfo& meshInfo = m_vMeshInfo[iMeshIndex];
	if( !meshInfo.iVertexCount || !meshInfo.iTriangleCount )
		return;

	glEnableClientState(GL_VERTEX_ARRAY);
	GLExt.glBindBufferARB( GL_ARRAY_BUFFER_ARB, m_nPositions );
	AssertNoGLError();
	glVertexPointer(3, GL_FLOAT, 0, NULL );
	AssertNoGLError();

	glDisableClientState(GL_COLOR_ARRAY);

	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	GLExt.glBindBufferARB( GL_ARRAY_BUFFER_ARB, m_nTextureCoords );
	AssertNoGLError();
	glTexCoordPointer(2, GL_FLOAT, 0, NULL);
	AssertNoGLError();

	// TRICKY:  Don't bind and send normals if lighting is disabled.  This 
	// will save some effort transforming these values.
	GLboolean bLighting;
	glGetBooleanv( GL_LIGHTING, &bLighting );
	GLboolean bTextureGenS;
	glGetBooleanv( GL_TEXTURE_GEN_S, &bTextureGenS );
	GLboolean bTextureGenT;
	glGetBooleanv( GL_TEXTURE_GEN_T, &bTextureGenT );
	if( bLighting || bTextureGenS || bTextureGenT )
	{
		glEnableClientState(GL_NORMAL_ARRAY);
		GLExt.glBindBufferARB( GL_ARRAY_BUFFER_ARB, m_nNormals );
		AssertNoGLError();
		glNormalPointer(GL_FLOAT, 0, NULL);
		AssertNoGLError();
	}
	else
	{
		glDisableClientState(GL_NORMAL_ARRAY);
		AssertNoGLError();
	}

	if( meshInfo.bNeedsTextureMatrixScale )
	{
		if ( g_bTextureMatrixShader != 0 ) 
		{
			/* If we're using texture matrix scales, set up that buffer, too, and enable the
			* vertex shader.  This shader doesn't support all OpenGL state, so only enable it
			* if we're using it. */
			GLExt.glEnableVertexAttribArrayARB( ATTRIB_TEXTURE_MATRIX_SCALE );
			AssertNoGLError();
			GLExt.glBindBufferARB( GL_ARRAY_BUFFER_ARB, m_nTextureMatrixScale );
			AssertNoGLError();
			GLExt.glVertexAttribPointerARB( ATTRIB_TEXTURE_MATRIX_SCALE, 2, GL_FLOAT, false, 0, NULL );
			AssertNoGLError();

			GLExt.glUseProgramObjectARB( g_bTextureMatrixShader );
			// XXX: This causes the scrolling brackets problem, but avoids a crash.
			//AssertNoGLError();
			FlushGLErrors();
		}
		else
		{
			// Kill the texture translation.
			// XXX: Change me to scale the translation by the TextureTranslationScale of the first vertex.
			RageMatrix mat;
			glGetFloatv( GL_TEXTURE_MATRIX , (float*)mat );

			/*
			for( int i=0; i<4; i++ )
			{
				RString s;
				for( int j=0; j<4; j++ )
					s += ssprintf( "%f ", mat.m[i][j] );
				LOG->Trace( s );
			}
			*/

			mat.m[3][0] = 0;
			mat.m[3][1] = 0;
			mat.m[3][2] = 0;

			glMatrixMode( GL_TEXTURE );
			glLoadMatrixf( (const float*)mat );
			AssertNoGLError();
		}
	}

	GLExt.glBindBufferARB( GL_ELEMENT_ARRAY_BUFFER_ARB, m_nTriangles );
//	AssertNoGLError();

#define BUFFER_OFFSET(o) ((char*)(o))

	ASSERT( GLExt.glDrawRangeElements);
	GLExt.glDrawRangeElements( 
		GL_TRIANGLES, 
		meshInfo.iVertexStart,	// minimum array index contained in indices
		meshInfo.iVertexStart+meshInfo.iVertexCount-1,
					// maximum array index contained in indices
		meshInfo.iTriangleCount*3,	// number of elements to be rendered
		GL_UNSIGNED_SHORT,
		BUFFER_OFFSET(meshInfo.iTriangleStart*sizeof(msTriangle)) );
	AssertNoGLError();

	if( m_bNeedsTextureMatrixScale && g_bTextureMatrixShader != 0 )
	{
		GLExt.glDisableVertexAttribArrayARB( ATTRIB_TEXTURE_MATRIX_SCALE );
		GLExt.glUseProgramObjectARB( 0 );
	}
}

RageCompiledGeometry* RageDisplay_OGL::CreateCompiledGeometry()
{
#ifdef __EMSCRIPTEN__
    // Client arrays allow per-draw sphere coordinates with the original mesh.
    return new RageCompiledGeometrySWOGL;
#else
	if( GLExt.glGenBuffersARB )
		return new RageCompiledGeometryHWOGL;
	else
		return new RageCompiledGeometrySWOGL;
#endif
}

void RageDisplay_OGL::DeleteCompiledGeometry( RageCompiledGeometry* p )
{
	delete p;
}

void RageDisplay_OGL::DrawQuadsInternal( const RageSpriteVertex v[], int iNumVerts )
{
	TurnOffHardwareVBO();
	SendCurrentMatrices();

#ifdef __EMSCRIPTEN__
    BrowserDrawSpriteArrays(v,iNumVerts,GL_QUADS);
#else
	SetupVertices( v, iNumVerts );
	glDrawArrays( GL_QUADS, 0, iNumVerts );
#endif
}

void RageDisplay_OGL::DrawQuadStripInternal( const RageSpriteVertex v[], int iNumVerts )
{
	TurnOffHardwareVBO();
	SendCurrentMatrices();

#ifdef __EMSCRIPTEN__
    BrowserDrawSpriteArrays(v,iNumVerts,GL_TRIANGLE_STRIP);
#else
	SetupVertices( v, iNumVerts );
	glDrawArrays( GL_QUAD_STRIP, 0, iNumVerts );
#endif
}

void RageDisplay_OGL::DrawFanInternal( const RageSpriteVertex v[], int iNumVerts )
{
	TurnOffHardwareVBO();

	glMatrixMode( GL_PROJECTION );

	SendCurrentMatrices();

#ifdef __EMSCRIPTEN__
    BrowserDrawSpriteArrays(v,iNumVerts,GL_TRIANGLE_FAN);
#else
	SetupVertices( v, iNumVerts );
	glDrawArrays( GL_TRIANGLE_FAN, 0, iNumVerts );
#endif
}

void RageDisplay_OGL::DrawStripInternal( const RageSpriteVertex v[], int iNumVerts )
{
	TurnOffHardwareVBO();
	SendCurrentMatrices();

#ifdef __EMSCRIPTEN__
    BrowserDrawSpriteArrays(v,iNumVerts,GL_TRIANGLE_STRIP);
#else
	SetupVertices( v, iNumVerts );
	glDrawArrays( GL_TRIANGLE_STRIP, 0, iNumVerts );
#endif
}

void RageDisplay_OGL::DrawTrianglesInternal( const RageSpriteVertex v[], int iNumVerts )
{
	TurnOffHardwareVBO();
	SendCurrentMatrices();

#ifdef __EMSCRIPTEN__
    BrowserDrawSpriteArrays(v,iNumVerts,GL_TRIANGLES);
#else
	SetupVertices( v, iNumVerts );
	glDrawArrays( GL_TRIANGLES, 0, iNumVerts );
#endif
}

void RageDisplay_OGL::DrawCompiledGeometryInternal( const RageCompiledGeometry *p, int iMeshIndex )
{
#ifdef __EMSCRIPTEN__
    // Nested ActorFrames may reach exactly zero zoom while their children
    // retain normal local scales. In this case every model vertex has the
    // same homogeneous position, regardless of material or local vertex.
    // Avoid submitting those degenerate filled triangles to SwiftShader.
    // Keep all nonzero scales, including tiny or negative ones, and keep
    // the polygon-line emulation (which can expand a degenerate edge).
    if(g_BrowserPolygonMode==POLYGON_FILL){
        const RageMatrix &world=*GetWorldTop();
        bool collapsed=true;
        for(int i=0;i<3 && collapsed;++i)
            for(int j=0;j<4;++j)
                if(world.m[i][j]!=0.0f){collapsed=false;break;}
        if(collapsed){++g_browserCollapsedModelDraws;return;}
    }
#endif
	TurnOffHardwareVBO();
	SendCurrentMatrices();

	p->Draw( iMeshIndex );
}

void RageDisplay_OGL::DrawLineStripInternal( const RageSpriteVertex v[], int iNumVerts, float LineWidth )
{
#ifdef __EMSCRIPTEN__
    // GL_LINE_SMOOTH and GL_POINT_SMOOTH are not WebGL capabilities.
    // Use the original engine's polygon line renderer, which also
    // preserves requested widths on implementations limited to 1px.
    RageDisplay::DrawLineStripInternal(v, iNumVerts, LineWidth);
#else
	TurnOffHardwareVBO();

	if( !GetVideoModeParams().bSmoothLines )
	{
		/* Fall back on the generic polygon-based line strip. */
		RageDisplay::DrawLineStripInternal(v, iNumVerts, LineWidth );
		return;
	}

	SendCurrentMatrices();

	/* Draw a nice AA'd line loop.  One problem with this is that point and line
	 * sizes don't always precisely match, which doesn't look quite right.
	 * It's worth it for the AA, though. */
	glEnable(GL_LINE_SMOOTH);

	/* Our line width is wrt the regular internal SCREEN_WIDTHxSCREEN_HEIGHT screen,
	 * but these width functions actually want raster sizes (that is, actual pixels).
	 * Scale the line width and point size by the average ratio of the scale. */
	float WidthVal = float(wind->GetVideoModeParams().width) / SCREEN_WIDTH;
	float HeightVal = float(wind->GetVideoModeParams().height) / SCREEN_HEIGHT;
	LineWidth *= (WidthVal + HeightVal) / 2;

	/* Clamp the width to the hardware max for both lines and points (whichever
	 * is more restrictive). */
	LineWidth = clamp(LineWidth, g_line_range[0], g_line_range[1]);
	LineWidth = clamp(LineWidth, g_point_range[0], g_point_range[1]);

	/* Hmm.  The granularity of lines and points might be different; for example,
	 * if lines are .5 and points are .25, we might want to snap the width to the
	 * nearest .5, so the hardware doesn't snap them to different sizes.  Does it
	 * matter? */
	glLineWidth(LineWidth);

	/* Draw the line loop: */
	SetupVertices( v, iNumVerts );
	glDrawArrays( GL_LINE_STRIP, 0, iNumVerts );

	glDisable(GL_LINE_SMOOTH);

	/* Round off the corners.  This isn't perfect; the point is sometimes a little
	 * larger than the line, causing a small bump on the edge.  Not sure how to fix
	 * that. */
	glPointSize(LineWidth);

	/* Hack: if the points will all be the same, we don't want to draw
	 * any points at all, since there's nothing to connect.  That'll happen
	 * if both scale factors in the matrix are ~0.  (Actually, I think
	 * it's true if two of the three scale factors are ~0, but we don't
	 * use this for anything 3d at the moment anyway ...)  This is needed
	 * because points aren't scaled like regular polys--a zero-size point
	 * will still be drawn. */
	RageMatrix mat;
	glGetFloatv( GL_MODELVIEW_MATRIX, (float*)mat );

	if(mat.m[0][0] < 1e-5 && mat.m[1][1] < 1e-5) 
		return;

	glEnable(GL_POINT_SMOOTH);

	SetupVertices( v, iNumVerts );
	glDrawArrays( GL_POINTS, 0, iNumVerts );

	glDisable(GL_POINT_SMOOTH);
#endif
}

void RageDisplay_OGL::ClearAllTextures()
{
	for( int i=0; i<MAX_TEXTURE_UNITS; i++ )
		SetTexture( i, NULL );

	// HACK:  Reset the active texture to 0.
	// TODO:  Change all texture functions to take a stage number.
	if( GLExt.glActiveTextureARB )
		GLExt.glActiveTextureARB(GL_TEXTURE0_ARB);
}

int RageDisplay_OGL::GetNumTextureUnits()
{
#ifdef __EMSCRIPTEN__
    // Model.cpp already implements diffuse/additive rendering in two passes.
    return 1;
#else
	if( GLExt.glActiveTextureARB == NULL )
		return 1;
	else
		return g_iMaxTextureUnits;
#endif
}

void RageDisplay_OGL::SetTexture( int iTextureUnitIndex, RageTexture* pTexture )
{
#ifdef __EMSCRIPTEN__
    if (iTextureUnitIndex != 0) return;
    if (!pTexture) g_bBrowserSphereMap = false;
#endif
	if( GLExt.glActiveTextureARB == NULL )
	{
		// multitexture isn't supported.  Ignore all textures except for 0.
		if( iTextureUnitIndex != 0 )
			return;
	}
	else
	{
		switch( iTextureUnitIndex )
		{
		case 0:
			GLExt.glActiveTextureARB(GL_TEXTURE0_ARB);
			break;
		case 1:
			GLExt.glActiveTextureARB(GL_TEXTURE1_ARB);
			break;
		default:
			ASSERT(0);
		}
	}

	if( pTexture )
	{
		glEnable( GL_TEXTURE_2D );
		glBindTexture( GL_TEXTURE_2D, pTexture->GetTexHandle() );
	}
	else
	{
		glDisable( GL_TEXTURE_2D );
	}
}
void RageDisplay_OGL::SetTextureModeModulate()
{
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
}

void RageDisplay_OGL::SetTextureModeGlow()
{
	if( !GLExt.m_bEXT_texture_env_combine )
	{
		/* This is changing blend state, instead of texture state, which isn't
		 * great, but it's better than doing nothing. */
		glBlendFunc( GL_SRC_ALPHA, GL_ONE );
		return;
	}

	/* Source color is the diffuse color only: */
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE_EXT);
	glTexEnvi(GL_TEXTURE_ENV, GLenum(GL_COMBINE_RGB_EXT), GL_REPLACE);
	glTexEnvi(GL_TEXTURE_ENV, GLenum(GL_SOURCE0_RGB_EXT), GL_PRIMARY_COLOR_EXT);

	/* Source alpha is texture alpha * diffuse alpha: */
	glTexEnvi(GL_TEXTURE_ENV, GLenum(GL_COMBINE_ALPHA_EXT), GL_MODULATE);
	glTexEnvi(GL_TEXTURE_ENV, GLenum(GL_OPERAND0_ALPHA_EXT), GL_SRC_ALPHA);
	glTexEnvi(GL_TEXTURE_ENV, GLenum(GL_SOURCE0_ALPHA_EXT), GL_PRIMARY_COLOR_EXT);
	glTexEnvi(GL_TEXTURE_ENV, GLenum(GL_OPERAND1_ALPHA_EXT), GL_SRC_ALPHA);
	glTexEnvi(GL_TEXTURE_ENV, GLenum(GL_SOURCE1_ALPHA_EXT), GL_TEXTURE);
}

void RageDisplay_OGL::SetTextureModeAdd()
{
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_ADD);
}

void RageDisplay_OGL::SetTextureFiltering( bool b )
{
#ifdef __EMSCRIPTEN__
    if(!browserGL.textureKnown){
        GLint bound=0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D,&bound);
        browserGL.texture=unsigned(bound);
        browserGL.textureKnown=true;
    }
    if(!browserGL.texture)return;
    const auto it=g_BrowserTextureMinFilter.find(browserGL.texture);
    const GLint minFilter=it==g_BrowserTextureMinFilter.end()?GL_LINEAR:it->second;
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,b?GL_LINEAR:GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,b?minFilter:GL_NEAREST);
#endif
}

void RageDisplay_OGL::SetBlendMode( BlendMode mode )
{
	glEnable(GL_BLEND);

	switch( mode )
	{
	case BLEND_NORMAL:
		glBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA );
		break;
	case BLEND_ADD:
		glBlendFunc( GL_SRC_ALPHA, GL_ONE );
		break;
	case BLEND_NO_EFFECT:
		/* XXX: Would it be faster and have the same effect to say glDisable(GL_COLOR_WRITEMASK)? */
		glBlendFunc( GL_ZERO, GL_ONE );
		break;
	default:
		ASSERT(0);
	}
}

bool RageDisplay_OGL::IsZWriteEnabled() const
{
#ifdef __EMSCRIPTEN__
    if(browserGL.depthMaskKnown)return browserGL.depthMask;
#endif
	bool a;
	glGetBooleanv( GL_DEPTH_WRITEMASK, (unsigned char*)&a );
	return a;
}

bool RageDisplay_OGL::IsZTestEnabled() const
{
#ifdef __EMSCRIPTEN__
    if(browserGL.depthFuncKnown)return browserGL.depthFunc!=GL_ALWAYS;
#endif
	GLenum a;
	glGetIntegerv( GL_DEPTH_FUNC, (GLint*)&a );
	return a != GL_ALWAYS;
}

void RageDisplay_OGL::ClearZBuffer()
{
	bool write = IsZWriteEnabled();
	SetZWrite( true );
    glClear( GL_DEPTH_BUFFER_BIT );
	SetZWrite( write );
}

void RageDisplay_OGL::SetZWrite( bool b )
{
	glDepthMask( b );
}

void RageDisplay_OGL::SetZBias( float f )
{
	float fNear = SCALE( f, 0.0f, 1.0f, 0.05f, 0.0f );
	float fFar = SCALE( f, 0.0f, 1.0f, 1.0f, 0.95f );

	glDepthRange( fNear, fFar );
}

void RageDisplay_OGL::SetZTestMode( ZTestMode mode )
{
	glEnable( GL_DEPTH_TEST );
	switch( mode )
	{
	case ZTEST_OFF:				glDepthFunc( GL_ALWAYS );	break;
	case ZTEST_WRITE_ON_PASS:	glDepthFunc( GL_LEQUAL );	break;
	case ZTEST_WRITE_ON_FAIL:	glDepthFunc( GL_GREATER );	break;
	default:	ASSERT( 0 );
	}
}

void RageDisplay_OGL::SetTextureWrapping( bool b )
{
	GLenum mode = b ? GL_REPEAT : GL_CLAMP_TO_EDGE;
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, mode );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, mode );
}

void RageDisplay_OGL::SetMaterial( 
	const RageColor &emissive,
	const RageColor &ambient,
	const RageColor &diffuse,
	const RageColor &specular,
	float shininess
	)
{
	// TRICKY:  If lighting is off, then setting the material 
	// will have no effect.  Even if lighting is off, we still
	// want Models to have basic color and transparency.
	// We can do this fake lighting by setting the vertex color.
	// XXX: unintended: SetLighting must be called before SetMaterial
#ifdef __EMSCRIPTEN__
    const bool bLighting = g_bBrowserLighting;
#else
	GLboolean bLighting;
	glGetBooleanv( GL_LIGHTING, &bLighting );
#endif

	if( bLighting )
	{
#ifdef __EMSCRIPTEN__
        const bool emission = BrowserSetMaterialEmission(emissive.r, emissive.g,
            emissive.b, emissive.a) != 0;
        if (!emission)
        {
            static bool warned = false;
            if (!warned)
            {
                warned = true;
                LOG->Warn("Browser material emission uniform unavailable; using ambient fallback");
            }
        }
        glMaterialfv(GL_FRONT, GL_AMBIENT, emission ? ambient : ambient + emissive);
#else
		glMaterialfv( GL_FRONT, GL_EMISSION, emissive );
		glMaterialfv( GL_FRONT, GL_AMBIENT, ambient );
#endif
		glMaterialfv( GL_FRONT, GL_DIFFUSE, diffuse );
		glMaterialfv( GL_FRONT, GL_SPECULAR, specular );
#ifdef __EMSCRIPTEN__
		glMaterialfv( GL_FRONT, GL_SHININESS, &shininess );
#else
		glMaterialf( GL_FRONT, GL_SHININESS, shininess );
#endif
	}
	else
	{
        RageColor color = emissive + ambient + diffuse;
        // The fixed-function lighting equation uses diffuse alpha only.
        // Summing ambient/emission alpha prevents unlit models from fading.
        color.a = diffuse.a;
		glColor4fv( color );
	}
}

void RageDisplay_OGL::SetLighting( bool b )
{
#ifdef __EMSCRIPTEN__
    g_bBrowserLighting = b;
#endif
	if( b )	glEnable( GL_LIGHTING );
	else	glDisable( GL_LIGHTING );
}

void RageDisplay_OGL::SetLightOff( int index )
{
	glDisable( GL_LIGHT0+index );
}
void RageDisplay_OGL::SetLightDirectional( 
	int index, 
	const RageColor &ambient, 
	const RageColor &diffuse, 
	const RageColor &specular, 
	const RageVector3 &dir )
{
	// Light coordinates are transformed by the modelview matrix, but
	// we are being passed in world-space coords. SendCurrentMatrices
    // leaves GL_TEXTURE selected, so explicitly select MODELVIEW here.
    GLint previousMatrix;
#ifdef __EMSCRIPTEN__
    if(browserGL.matrixModeKnown)previousMatrix=browserGL.matrixMode;
    else
#endif
    glGetIntegerv(GL_MATRIX_MODE, &previousMatrix);
    glMatrixMode(GL_MODELVIEW);
	glPushMatrix();
	glLoadIdentity();

	glEnable( GL_LIGHT0+index );
	glLightfv(GL_LIGHT0+index, GL_AMBIENT, ambient);
	glLightfv(GL_LIGHT0+index, GL_DIFFUSE, diffuse);
	glLightfv(GL_LIGHT0+index, GL_SPECULAR, specular);
	float position[4] = {dir.x, dir.y, dir.z, 0};
	glLightfv(GL_LIGHT0+index, GL_POSITION, position);

	glPopMatrix();
    glMatrixMode(previousMatrix);
}

void RageDisplay_OGL::SetCullMode( CullMode mode )
{
#ifdef __EMSCRIPTEN__
    g_BrowserCullMode=mode;
#endif
	switch( mode )
	{
	case CULL_BACK:
		glEnable( GL_CULL_FACE );
		glCullFace( GL_BACK );
		break;
	case CULL_FRONT:
		glEnable( GL_CULL_FACE );
		glCullFace( GL_FRONT );
		break;
	case CULL_NONE:
        glDisable( GL_CULL_FACE );
		break;
	default:
		ASSERT(0);
	}
}

const RageDisplay::PixelFormatDesc *RageDisplay_OGL::GetPixelFormatDesc(RagePixelFormat pf) const
{
	ASSERT( pf < NUM_PIX_FORMATS );
	return &PIXEL_FORMAT_DESC[pf];
}

void RageDisplay_OGL::DeleteTexture( unsigned uTexHandle )
{
#ifdef __EMSCRIPTEN__
    g_BrowserTextureMinFilter.erase(uTexHandle);
    browserGL.samplers.erase(uTexHandle);
    if(browserGL.textureKnown&&browserGL.texture==uTexHandle)browserGL.textureKnown=false;
#endif
	unsigned int uTexID = uTexHandle;

	FlushGLErrors();
	glDeleteTextures(1,reinterpret_cast<GLuint*>(&uTexID));

	AssertNoGLError();
}


RageDisplay::RagePixelFormat RageDisplay_OGL::GetImgPixelFormat( RageSurface* &img, bool &FreeImg, int width, int height, bool bPalettedTexture )
{
	RagePixelFormat pixfmt = FindPixelFormat( img->format->BitsPerPixel, img->format->Rmask, img->format->Gmask, img->format->Bmask, img->format->Amask );
	
	/* If img is paletted, we're setting up a non-paletted texture, and color indexes
	 * are too small, depalettize. */
	bool bSupported = true;
	if( !bPalettedTexture && img->fmt.BytesPerPixel == 1 && !g_bColorIndexTableWorks )
		bSupported = false;

	if( pixfmt == NUM_PIX_FORMATS || !SupportsSurfaceFormat(pixfmt) )
		bSupported = false;

	if( !bSupported )
	{
		/* The source isn't in a supported, known pixel format.  We need to convert
		 * it ourself.  Just convert it to RGBA8, and let OpenGL convert it back
		 * down to whatever the actual pixel format is.  This is a very slow code
		 * path, which should almost never be used. */
		pixfmt = FMT_RGBA8;
		ASSERT( SupportsSurfaceFormat(pixfmt) );

		const PixelFormatDesc *pfd = GetPixelFormatDesc(pixfmt);

		RageSurface *imgconv = CreateSurface( width, height,
			pfd->bpp, pfd->masks[0], pfd->masks[1], pfd->masks[2], pfd->masks[3] );
		RageSurfaceUtils::Blit( img, imgconv, width, height );
		img = imgconv;
		FreeImg = true;
	}
	else
		FreeImg = false;

	return pixfmt;
}

#ifndef __EMSCRIPTEN__
/* If we're sending a paletted surface to a non-paletted texture, set the palette. */
void SetPixelMapForSurface( int glImageFormat, int glTexFormat, const RageSurfacePalette *palette )
{
	if( glImageFormat != GL_COLOR_INDEX || glTexFormat == GL_COLOR_INDEX8_EXT )
	{
		glPixelTransferi( GL_MAP_COLOR, false );
		return;
	}

	GLushort buf[4][256];
	memset( buf, 0, sizeof(buf) );

	for( int i = 0; i < palette->ncolors; ++i )
	{
		buf[0][i] = SCALE( palette->colors[i].r, 0, 255, 0, 65535 );
		buf[1][i] = SCALE( palette->colors[i].g, 0, 255, 0, 65535 );
		buf[2][i] = SCALE( palette->colors[i].b, 0, 255, 0, 65535 );
		buf[3][i] = SCALE( palette->colors[i].a, 0, 255, 0, 65535 );
	}

	FlushGLErrors();
	glPixelMapusv( GL_PIXEL_MAP_I_TO_R, 256, buf[0] );
	glPixelMapusv( GL_PIXEL_MAP_I_TO_G, 256, buf[1] );
	glPixelMapusv( GL_PIXEL_MAP_I_TO_B, 256, buf[2] );
	glPixelMapusv( GL_PIXEL_MAP_I_TO_A, 256, buf[3] );
	glPixelTransferi( GL_MAP_COLOR, true );
	GLenum error = glGetError();
	ASSERT_M( error == GL_NO_ERROR, GLToString(error) );
}

#else
// WebGL 1 lacks UNPACK_ROW_LENGTH. Pack rows only when the input has padding.
static const void *BrowserTexturePixels(const RageSurface *img, int width, int height, vector<uint8_t> &packed)
{
	const size_t row = size_t(width) * 4;
	if (size_t(img->pitch) == row)
		return img->pixels;
	packed.resize(row * size_t(height));
	for (int y = 0; y < height; ++y)
		memcpy(&packed[size_t(y) * row], img->pixels + size_t(y) * img->pitch, row);
	return packed.data();
}
#endif

unsigned RageDisplay_OGL::CreateTexture( 
	RagePixelFormat pixfmt,
	RageSurface* img,
	bool bGenerateMipMaps )
{
	ASSERT( pixfmt < NUM_PIX_FORMATS );
	ASSERT( img->w == power_of_two(img->w) && img->h == power_of_two(img->h) );


#ifdef __EMSCRIPTEN__
	// Keep all texture allocations compatible with WebGL 1 RGBA/UNSIGNED_BYTE.
	pixfmt = FMT_RGBA8;
#endif
	/* Find the pixel format of the image we've been given. */
	bool FreeImg;
	RagePixelFormat imgpixfmt = GetImgPixelFormat( img, FreeImg, img->w, img->h, pixfmt == FMT_PAL );

#ifdef __EMSCRIPTEN__
	GLenum glTexFormat = GL_RGBA;
	GLenum glImageFormat = GL_RGBA;
	GLenum glImageType = GL_UNSIGNED_BYTE;
#else
	GLenum glTexFormat = GL_PIXFMT_INFO[pixfmt].internalfmt;
	GLenum glImageFormat = GL_PIXFMT_INFO[imgpixfmt].format;
	GLenum glImageType = GL_PIXFMT_INFO[imgpixfmt].type;

	/* If the image is paletted, but we're not sending it to a paletted image,
	 * set up glPixelMap. */
	SetPixelMapForSurface( glImageFormat, glTexFormat, img->format->palette );

	// HACK:  OpenGL 1.2 types aren't available in GLU 1.3.  Don't call GLU for mip
	// mapping if we're using an OGL 1.2 type and don't have >= GLU 1.3.
	// http://pyopengl.sourceforge.net/documentation/manual/gluBuild2DMipmaps.3G.html
	if( bGenerateMipMaps && g_gluVersion < 13 )
	{
		switch( pixfmt )
		{
		// OpenGL 1.1 types
		case FMT_RGBA8:
		case FMT_RGB8:
		case FMT_PAL:
		case FMT_BGR8:
			break;
		// OpenGL 1.2 types
		default:
			LOG->Trace( "Can't generate mipmaps for type %s because GLU version %.1f is too old.", GLToString(glImageType).c_str(), g_gluVersion/10.f );
			bGenerateMipMaps = false;
			break;
		}
	}

#endif
	// allocate OpenGL texture resource
	unsigned int uTexHandle;
	glGenTextures(1, reinterpret_cast<GLuint*>(&uTexHandle));
	ASSERT(uTexHandle);
	
	glBindTexture( GL_TEXTURE_2D, uTexHandle );
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	GLint minFilter;
	if( bGenerateMipMaps )
	{
		if( wind->GetVideoModeParams().bTrilinearFiltering )
			minFilter = GL_LINEAR_MIPMAP_LINEAR;
		else
			minFilter = GL_LINEAR_MIPMAP_NEAREST;
	}
	else
	{
		minFilter = GL_LINEAR;
	}
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, minFilter);
#ifdef __EMSCRIPTEN__
    g_BrowserTextureMinFilter[uTexHandle]=minFilter;
#endif

	if( wind->GetVideoModeParams().bAnisotropicFiltering &&
		GLExt.HasExtension("GL_EXT_texture_filter_anisotropic") )
	{
		GLfloat largest_supported_anisotropy;
		glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &largest_supported_anisotropy);
		glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, largest_supported_anisotropy);
	}

	SetTextureWrapping( false );

#ifndef __EMSCRIPTEN__
	glPixelStorei(GL_UNPACK_ROW_LENGTH, img->pitch / img->format->BytesPerPixel);


	if( pixfmt == FMT_PAL )
	{
		/* The texture is paletted; set the texture palette. */
		GLubyte palette[256*4];
		memset(palette, 0, sizeof(palette));
		int p = 0;
		/* Copy the palette to the format OpenGL expects. */
		for(int i = 0; i < img->format->palette->ncolors; ++i)
		{
			palette[p++] = img->format->palette->colors[i].r;
			palette[p++] = img->format->palette->colors[i].g;
			palette[p++] = img->format->palette->colors[i].b;
			palette[p++] = img->format->palette->colors[i].a;
		}

		/* Set the palette. */
		GLExt.glColorTableEXT(GL_TEXTURE_2D, GL_RGBA8, 256, GL_RGBA, GL_UNSIGNED_BYTE, palette);

		GLint RealFormat = 0;
		GLExt.glGetColorTableParameterivEXT(GL_TEXTURE_2D, GL_COLOR_TABLE_FORMAT, &RealFormat);
		ASSERT( RealFormat == GL_RGBA8);	/* This is a case I don't expect to happen. */
	}
#endif


	
	{
		ostringstream s;
		
#ifdef __EMSCRIPTEN__
		s << (bGenerateMipMaps? "glGenerateMipmap":"glTexImage2D");
#else
		s << (bGenerateMipMaps? "gluBuild2DMipmaps":"glTexImage2D");
#endif
		s << "(format " << GLToString(glTexFormat) <<
				", " << img->w << "x" <<  img->h <<
				", format " << GLToString(glImageFormat) <<
				", type " << GLToString(glImageType) <<
				", pixfmt " << pixfmt <<
				", imgpixfmt " << imgpixfmt <<
				")";
		LOG->Trace( "%s", s.str().c_str() );
	}

	FlushGLErrors();

#ifdef __EMSCRIPTEN__
	vector<uint8_t> packed;
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, img->w, img->h, 0,
		GL_RGBA, GL_UNSIGNED_BYTE, BrowserTexturePixels(img, img->w, img->h, packed));
	AssertNoGLError();
	if (bGenerateMipMaps)
	{
		glGenerateMipmap(GL_TEXTURE_2D);
		AssertNoGLError();
	}
#else
	if( bGenerateMipMaps )
	{
		GLenum error = gluBuild2DMipmaps(
			GL_TEXTURE_2D, glTexFormat, 
			img->w, img->h,
			glImageFormat, glImageType, img->pixels );
		ASSERT_M( error == 0, (char *) gluErrorString(error) );
	}
	else
	{
		glTexImage2D(
			GL_TEXTURE_2D, 0, glTexFormat, 
			img->w, img->h, 0,
			glImageFormat, glImageType, img->pixels);
		
		GLenum error = glGetError();
		ASSERT_M( error == GL_NO_ERROR, GLToString(error) );
	}


	/* Sanity check: */
	if( pixfmt == FMT_PAL )
	{
		GLint size = 0;
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GLenum(GL_TEXTURE_INDEX_SIZE_EXT), &size);
		if(size != 8)
			RageException::Throw("Thought paletted textures worked, but they don't.");
	}

	glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
#endif
#ifndef __EMSCRIPTEN__
    glFlush();
#endif

	if( FreeImg )
		delete img;
	return uTexHandle;
}

/* This doesn't support img being paletted if the surface itself isn't paletted.
 * This is only used for movies anyway, which are never paletted. */
void RageDisplay_OGL::UpdateTexture( 
	unsigned uTexHandle, 
	RageSurface* img,
	int xoffset, int yoffset, int width, int height )
{
	glBindTexture( GL_TEXTURE_2D, uTexHandle );

	bool FreeImg;
	RagePixelFormat pixfmt = GetImgPixelFormat( img, FreeImg, width, height, false );

#ifdef __EMSCRIPTEN__
	vector<uint8_t> packed;
	glTexSubImage2D(GL_TEXTURE_2D, 0, xoffset, yoffset, width, height,
		GL_RGBA, GL_UNSIGNED_BYTE, BrowserTexturePixels(img, width, height, packed));
    const auto filter=g_BrowserTextureMinFilter.find(uTexHandle);
    if (filter!=g_BrowserTextureMinFilter.end() && filter->second!=GL_LINEAR)
        glGenerateMipmap(GL_TEXTURE_2D);
#else
	glPixelStorei(GL_UNPACK_ROW_LENGTH, img->pitch / img->format->BytesPerPixel);

//	GLenum glTexFormat = GL_PIXFMT_INFO[pixfmt].internalfmt;
	GLenum glImageFormat = GL_PIXFMT_INFO[pixfmt].format;
	GLenum glImageType = GL_PIXFMT_INFO[pixfmt].type;

	glTexSubImage2D(GL_TEXTURE_2D, 0,
		xoffset, yoffset,
		width, height,
		glImageFormat, glImageType, img->pixels);

	/* Must unset PixelStore when we're done! */
	glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
#endif
#ifndef __EMSCRIPTEN__
    glFlush();
#endif

	if( FreeImg )
		delete img;
}

void RageDisplay_OGL::SetPolygonMode( PolygonMode pm )
{
#ifdef __EMSCRIPTEN__
    g_BrowserPolygonMode=pm;
#else
	GLenum m;
	switch( pm )
	{
	case POLYGON_FILL:	m = GL_FILL; break;
	case POLYGON_LINE:	m = GL_LINE; break;
	default:	ASSERT(0);	return;
	}
	glPolygonMode( GL_FRONT_AND_BACK, m );
#endif
}

void RageDisplay_OGL::SetLineWidth( float fWidth )
{
#ifdef __EMSCRIPTEN__
    g_BrowserLineWidth=std::isfinite(fWidth) && fWidth>0 ? fWidth : 1;
#else
	glLineWidth( fWidth );
#endif
}

CString RageDisplay_OGL::GetTextureDiagnostics( unsigned id ) const
{
	return "";
}

void RageDisplay_OGL::SetAlphaTest( bool b )
{
	glAlphaFunc( GL_GREATER, 0.01f );
	if( b )
		glEnable( GL_ALPHA_TEST );
	else
		glDisable( GL_ALPHA_TEST );
}


/*
 * Although we pair texture formats (eg. GL_RGB8) and surface formats
 * (pairs of eg. GL_RGB8,GL_UNSIGNED_SHORT_5_5_5_1), it's possible for
 * a format to be supported for a texture format but not a surface
 * format.  This is abstracted, so you don't need to know about this
 * as a user calling CreateTexture.
 *
 * One case of this is if packed pixels aren't supported.  We can still
 * use 16-bit color modes, but we have to send it in 32-bit.  Almost
 * everything supports packed pixels.
 *
 * Another case of this is incomplete packed pixels support.  Some implementations
 * neglect GL_UNSIGNED_SHORT_*_REV. 
 */
bool RageDisplay_OGL::SupportsSurfaceFormat( RagePixelFormat pixfmt )
{
#ifdef __EMSCRIPTEN__
	return pixfmt == FMT_RGBA8;
#else
	switch( GL_PIXFMT_INFO[pixfmt].type )
	{
	case GL_UNSIGNED_SHORT_1_5_5_5_REV:
		return GLExt.m_bGL_EXT_bgra && g_bReversePackedPixelsWorks;
	default:
		return true;
	}
#endif
}


bool RageDisplay_OGL::SupportsTextureFormat( RagePixelFormat pixfmt, bool realtime )
{
#ifdef __EMSCRIPTEN__
	return pixfmt == FMT_RGBA8;
#else
	/* If we support a pixfmt for texture formats but not for surface formats, then
	 * we'll have to convert the texture to a supported surface format before uploading.
	 * This is too slow for dynamic textures. */
	if( realtime && !SupportsSurfaceFormat( pixfmt ) )
		return false;

	switch( GL_PIXFMT_INFO[pixfmt].format )
	{
	case GL_COLOR_INDEX:
		return GLExt.glColorTableEXT && GLExt.glGetColorTableParameterivEXT;
	case GL_BGR:
	case GL_BGRA:
		return GLExt.m_bGL_EXT_bgra;
	default:
		return true;
	}
#endif
}

void RageDisplay_OGL::SetSphereEnvironmentMapping( bool b )
{
#ifdef __EMSCRIPTEN__
    g_bBrowserSphereMap = b;
#else
	if( b )
	{
		glTexGeni(GL_S, GL_TEXTURE_GEN_MODE, GL_SPHERE_MAP);
		glTexGeni(GL_T, GL_TEXTURE_GEN_MODE, GL_SPHERE_MAP);
		glEnable(GL_TEXTURE_GEN_S);
		glEnable(GL_TEXTURE_GEN_T);
	}
	else
	{
		glDisable(GL_TEXTURE_GEN_S);
		glDisable(GL_TEXTURE_GEN_T);
	}
#endif
}

/*
 * Copyright (c) 2001-2004 Chris Danford, Glenn Maynard
 * All rights reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, and/or sell copies of the Software, and to permit persons to
 * whom the Software is furnished to do so, provided that the above
 * copyright notice(s) and this permission notice appear in all copies of
 * the Software and that both the above copyright notice(s) and this
 * permission notice appear in supporting documentation.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 * OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT OF
 * THIRD PARTY RIGHTS. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR HOLDERS
 * INCLUDED IN THIS NOTICE BE LIABLE FOR ANY CLAIM, OR ANY SPECIAL INDIRECT
 * OR CONSEQUENTIAL DAMAGES, OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS
 * OF USE, DATA OR PROFITS, WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR
 * OTHER TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR
 * PERFORMANCE OF THIS SOFTWARE.
 */

