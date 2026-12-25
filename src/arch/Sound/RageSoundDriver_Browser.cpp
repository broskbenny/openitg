/* Browser output for the original OpenITG software mixer.
 * A native worker writes bounded stereo PCM into shared Wasm memory.
 * AudioWorklet consumes it on the device clock, independent of graphics.
 * The old scheduled-node path is an initialization-only fallback.
 */
#include "global.h"
#include "RageSoundDriver_Generic_Software.h"
#include "BrowserAudioWriteahead.h"
#include "RageLog.h"
#include <emscripten/emscripten.h>
#include <emscripten/threading.h>
#include <atomic>
#include <climits>

// Fixed lifetime and addresses: the worklet's views remain valid across
// Wasm memory growth. Cursor values are absolute audio frames modulo 2^32.
// Only the producer publishes write; only the worklet publishes read.
namespace {
enum { MODE, READ_FRAME, WRITE_FRAME, CLOCK_READY, PRIMED, MISSING, GAPS,
       NONZERO, CONSUMED, OUTPUT_DELAY, GAMEPLAY, GAME_MISSING, GAME_GAPS,
       QUEUED, SOURCE_GAPS, BASE_BUFFER, CONTROL_WORDS=16 };
// Ring capacity does not set latency; leave room for recovery at high sample rates.
const unsigned PCM_CAPACITY = 32768;
alignas(4) int32_t pcmControl[CONTROL_WORDS];
alignas(4) int16_t pcmRing[PCM_CAPACITY*2];
inline int32_t LoadControl(int slot) { return __atomic_load_n(&pcmControl[slot], __ATOMIC_ACQUIRE); }
inline void StoreControl(int slot, int32_t value) { __atomic_store_n(&pcmControl[slot], value, __ATOMIC_RELEASE); }
}

EM_JS(int, OpenBrowserAudio, (int32_t *control, int16_t *pcm, unsigned capacity), {
    try {
        const Audio = globalThis.AudioContext || globalThis.webkitAudioContext;
        if (!Audio) return 0;
        // Some devices report a very large interactive callback. Numeric
        // latency hints can select a smaller hardware buffer where supported.
        // Compare before unlocking/starting the mixer; never switch clocks
        // mid-song, and don't disturb devices with normal buffer sizes.
        const selection = Module.selectBrowserAudioContext ?
            Module.selectBrowserAudioContext(Audio) :
            {context:new Audio({latencyHint:"interactive"}),report:{selected:"interactive"}};
        const context = selection.context;
        const state = {context, latencySelection:selection.report, nodes: new Set(), lastOutput: 0};
        state.unlock = () => {
            if (context.state === "suspended") context.resume().catch(console.warn);
        };
        document.addEventListener("keydown", state.unlock, true);
        document.addEventListener("pointerdown", state.unlock, true);
        globalThis.openitgAudio = state;
        const memory = HEAPU8.buffer;
        const shared = new Int32Array(memory, control, 16);
        state.control = shared;
        // A callback may render its entire hardware buffer in one burst.
        const baseFrames=Math.ceil((context.baseLatency||0)*context.sampleRate);
        Atomics.store(shared,15,Number.isFinite(baseFrames)?Math.max(0,Math.min(capacity-512,baseFrames)):0);
        state.backend = "pending";
        const fallback = error => {
            if (state.closed) return;
            state.backend = "scheduled";
            Atomics.store(shared,0,-1);
            console.warn("OpenITG AudioWorklet unavailable; using frame-serviced audio",error);
        };
        if (Module.installAudioWorklet && context.audioWorklet && globalThis.crossOriginIsolated) {
            Module.installAudioWorklet(state, memory, control, pcm, capacity).catch(fallback);
        } else fallback("Shared AudioWorklet unavailable");
        return context.sampleRate;
    } catch (e) {
        console.error("OpenITG audio initialization failed", e);
        return 0;
    }
});

EM_JS(void, CloseBrowserAudio, (), {
    const state = globalThis.openitgAudio;
    if (!state) return;
    state.closed = true;
    Atomics.store(state.control,0,-2);
    if (state.worklet) state.worklet.disconnect();
    document.removeEventListener("keydown", state.unlock, true);
    document.removeEventListener("pointerdown", state.unlock, true);
    for (const node of state.nodes) {
        try { node.stop(); } catch (_) {}
    }
    state.context.close().catch(console.warn);
    delete globalThis.openitgAudio;
});

EM_JS(double, BrowserRenderTime, (), {
    const state = globalThis.openitgAudio;
    if (!state || state.context.state !== "running") return -1;
    return state.context.currentTime;
});

EM_JS(double, BrowserOutputTime, (), {
    const state = globalThis.openitgAudio;
    if (!state) return 0;
    const c = state.context;
    if (c.state !== "running") return state.lastOutput;
    let output = c.currentTime - (c.baseLatency || 0) - (c.outputLatency || 0);
    if (c.getOutputTimestamp) {
        const stamp = c.getOutputTimestamp();
        if (stamp.performanceTime > 0) {
            output = stamp.contextTime + (performance.now() - stamp.performanceTime) / 1000;
        }
    }
    state.lastOutput = Math.max(state.lastOutput, Math.min(c.currentTime, Math.max(0, output)));
    return state.lastOutput;
});

EM_JS(void, ReportBrowserAudioGap, (int frames), {
    const g=globalThis.openitgPerformance?.gameplay;
    if(g && Module.gameScreen==="ScreenGameplay") {
        g.audioUnderruns++;g.missingAudioFrames+=frames;
    }
});

EM_JS(int, QueueBrowserAudio, (const int16_t *pcm, int frames, double when), {
    const state = globalThis.openitgAudio;
    if (!state || state.context.state !== "running") return 0;
    const c = state.context;
    try {
        const buffer = c.createBuffer(2, frames, c.sampleRate);
        const left = buffer.getChannelData(0);
        const right = buffer.getChannelData(1);
        const offset = pcm >> 1;
        let nonzero = 0;
        for (let i = 0; i < frames; ++i) {
            left[i] = HEAP16[offset + i * 2] / 32768;
            right[i] = HEAP16[offset + i * 2 + 1] / 32768;
            if (left[i] || right[i]) nonzero++;
        }
        const node = c.createBufferSource();
        node.buffer = buffer;
        node.connect(c.destination);
        state.nodes.add(node);
        node.onended = () => { state.nodes.delete(node); node.disconnect(); };
        const g=globalThis.openitgPerformance?.gameplay;
        if(g && Module.gameScreen==="ScreenGameplay" && when<c.currentTime)
            g.lateAudioQueues++;
        node.start(when);
        state.queuedFrames = (state.queuedFrames || 0) + frames;
        state.nonzeroFrames = (state.nonzeroFrames || 0) + nonzero;
        return 1;
    } catch (e) {
        console.error("OpenITG audio queue failed", e);
        return 0;
    }
});

// Main thread retains the exact hardware timestamp estimate. Publish its
// relationship to the render cursor so the mixer can extrapolate while
// requestAnimationFrame (or synchronous asset I/O) is stalled.
EM_JS(void, UpdateWorkletClock, (double output), {
    const state = globalThis.openitgAudio;
    if (!state || state.backend !== "worklet") return;
    const c = state.control;
    const game = Module.gameScreen === "ScreenGameplay";
    Atomics.store(c,10,game ? 1 : 0);
    if (Atomics.load(c,3)) {
        const rendered = Atomics.load(c,1) >>> 0;
        const delay = (rendered - (Math.floor(output) >>> 0)) | 0;
        Atomics.store(c,9,Math.max(0,Math.min(state.context.sampleRate*2,delay)));
    }
    const g = globalThis.openitgPerformance?.gameplay;
    if (g) {
        g.audioUnderruns = Atomics.load(c,12) >>> 0;
        g.missingAudioFrames = Atomics.load(c,11) >>> 0;
        const source = Atomics.load(c,14) >>> 0;
        if (game) g.sourceMixUnderruns = (g.sourceMixUnderruns || 0) +
            ((source - (state.previousSourceGaps || 0)) >>> 0);
        state.previousSourceGaps = source;
    }
});

class RageSoundDriver_Browser : public RageSoundDriver_Generic_Software
{
public:
    RageSoundDriver_Browser(): m_rate(44100), m_open(false), m_nextFrame(0),
        m_outputFrame(0), m_latencyUs(80000), m_stop(false) {}
    virtual ~RageSoundDriver_Browser()
    {
        m_stop.store(true);
        if (m_mixerThread.IsCreated()) m_mixerThread.Wait();
        if (m_open) CloseBrowserAudio();
    }

    CString Init()
    {
        memset(pcmControl, 0, sizeof(pcmControl));
        const int rate = OpenBrowserAudio(pcmControl, pcmRing, PCM_CAPACITY);
        if (rate <= 0)
            return "Web Audio is unavailable";
        m_rate = rate;
        m_open = true;
        SetDecodeBufferSize(8192);
        StartDecodeThread();
        m_mixerThread.SetName("Browser PCM mixer");
        m_mixerThread.Create(MixerEntry, this);
        LOG->Info("Browser audio: %i Hz, click or press a key to enable output", m_rate);
        return "";
    }

    int GetSampleRate(int /* rate */) const { return m_rate; }

    int64_t GetPosition(const RageSoundBase * /* sound */) const
    {
        // Other engine threads must not access the Window AudioContext.
        if (emscripten_is_main_browser_thread()) {
            const int64_t output = int64_t(BrowserOutputTime() * m_rate);
            m_outputFrame.store(output);
            return output;
        }
        const int64_t last = m_outputFrame.load();
        if (LoadControl(MODE)==1 && LoadControl(CLOCK_READY)) {
            const uint32_t estimate = uint32_t(LoadControl(READ_FRAME)) -
                                      uint32_t(LoadControl(OUTPUT_DELAY));
            return std::max<int64_t>(last,last+int32_t(estimate-uint32_t(last)));
        }
        return last;
    }

    float GetPlayLatency() const { return m_latencyUs.load() / 1000000.0f; }

    void Update(float delta)
    {
        const int mode = LoadControl(MODE);
        if (mode == 1) UpdateWorkletClock(double(GetPosition(NULL)));
        const double render = mode == -1 ? BrowserRenderTime() : -1;
        if (render >= 0)
        {
            const int64_t output = GetPosition(NULL);
            const int64_t rendered = int64_t(render * m_rate);
            // Keep a small, bounded queue ahead of the audio rendering clock.
            // Rebase after suspension or starvation rather than scheduling in the past.
            const int64_t safety = m_rate / 100;
            const int64_t target = rendered + m_rate * 8 / 100;
            if (m_nextFrame < rendered + safety) {
                if (m_nextFrame > 0 && m_nextFrame < rendered)
                    ReportBrowserAudioGap(int(std::min<int64_t>(INT_MAX,rendered-m_nextFrame)));
                m_nextFrame = rendered + safety;
            }
            int16_t samples[512 * 2];
            while (m_nextFrame < target)
            {
                const int frames = int(std::min<int64_t>(512, target - m_nextFrame));
                Mix(samples, frames, m_nextFrame, output);
                if (!QueueBrowserAudio(samples, frames, double(m_nextFrame) / m_rate))
                    break;
                m_nextFrame += frames;
            }
            const int64_t ahead = std::max<int64_t>(0, m_nextFrame - output);
            m_latencyUs.store(int(std::min<int64_t>(2000000, ahead * 1000000 / m_rate)));
        }
        RageSoundDriver_Generic_Software::Update(delta);
    }

private:
    static int MixerEntry(void *p)
    {
        static_cast<RageSoundDriver_Browser *>(p)->MixerLoop();
        return 0;
    }

    void MixerLoop()
    {
        int64_t read64 = 0, next = 0;
        uint32_t previous = 0;
        bool started = false;
        int16_t samples[512*2];
        BrowserAudioWriteahead writeahead(m_rate, PCM_CAPACITY-512, LoadControl(BASE_BUFFER));
        while (!m_stop.load()) {
            if (LoadControl(MODE)!=1 || !LoadControl(CLOCK_READY)) {
                usleep(10000);
                continue;
            }
            const uint32_t read = uint32_t(LoadControl(READ_FRAME));
            if (!started) {
                read64 = next = read;
                started = true;
            } else {
                const uint32_t advanced = read-previous;
                read64 += advanced;
                writeahead.Observe(advanced,next-read64);
            }
            previous = read;
            // Underflow advances the device clock, never replays old PCM.
            if (next < read64) next = read64;
            const int64_t output = std::max<int64_t>(0,read64-LoadControl(OUTPUT_DELAY));
            const int64_t target = read64 + std::min<int>(writeahead.Target(),PCM_CAPACITY-512);
            while (next < target && !m_stop.load()) {
                const int frames = int(std::min<int64_t>(512,target-next));
                Mix(samples,frames,next,output);
                for (int i=0;i<frames;i++) {
                    const unsigned at = (uint32_t(next+i)&(PCM_CAPACITY-1))*2;
                    pcmRing[at] = samples[2*i];
                    pcmRing[at+1] = samples[2*i+1];
                }
                next += frames;
                // Release makes the completed stereo samples visible.
                StoreControl(WRITE_FRAME,int32_t(uint32_t(next)));
                StoreControl(PRIMED,1);
                __atomic_fetch_add(&pcmControl[QUEUED],frames,__ATOMIC_RELAXED);
                StoreControl(SOURCE_GAPS,GetMixUnderruns());
            }
            m_latencyUs.store(int(std::min<int64_t>(2000000,
                std::max<int64_t>(0,next-output)*1000000/m_rate)));
            usleep(4000);
        }
    }

    int m_rate;
    bool m_open;
    int64_t m_nextFrame;
    mutable std::atomic<int64_t> m_outputFrame;
    std::atomic<int> m_latencyUs;
    std::atomic<bool> m_stop;
    RageThread m_mixerThread;
};

REGISTER_SOUND_DRIVER(Browser);

