/* Browser output for the original OpenITG software mixer.
 * AudioBufferSourceNodes share the device's AudioContext timeline. The
 * hardware-position estimate uses getOutputTimestamp when available.
 * File decoding and sound-position mapping remain in the native engine.
 */
#include "global.h"
#include "RageSoundDriver_Generic_Software.h"
#include "RageLog.h"
#include <emscripten/emscripten.h>
#include <emscripten/threading.h>
#include <atomic>
#include <climits>

EM_JS(int, OpenBrowserAudio, (), {
    try {
        const Audio = globalThis.AudioContext || globalThis.webkitAudioContext;
        if (!Audio) return 0;
        const context = new Audio({latencyHint: "interactive"});
        const state = {context, nodes: new Set(), lastOutput: 0};
        state.unlock = () => {
            if (context.state === "suspended") context.resume().catch(console.warn);
        };
        document.addEventListener("keydown", state.unlock, true);
        document.addEventListener("pointerdown", state.unlock, true);
        globalThis.openitgAudio = state;
        return context.sampleRate;
    } catch (e) {
        console.error("OpenITG audio initialization failed", e);
        return 0;
    }
});

EM_JS(void, CloseBrowserAudio, (), {
    const state = globalThis.openitgAudio;
    if (!state) return;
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

class RageSoundDriver_Browser : public RageSoundDriver_Generic_Software
{
public:
    RageSoundDriver_Browser(): m_rate(44100), m_open(false), m_nextFrame(0),
        m_outputFrame(0), m_latencyUs(80000) {}
    virtual ~RageSoundDriver_Browser()
    {
        if (m_open)
            CloseBrowserAudio();
    }

    CString Init()
    {
        const int rate = OpenBrowserAudio();
        if (rate <= 0)
            return "Web Audio is unavailable";
        m_rate = rate;
        m_open = true;
        SetDecodeBufferSize(8192);
        StartDecodeThread();
        LOG->Info("Browser audio: %i Hz, click or press a key to enable output", m_rate);
        return "";
    }

    int GetSampleRate(int /* rate */) const { return m_rate; }

    int64_t GetPosition(const RageSoundBase * /* sound */) const
    {
        // Other engine threads must not access the Window AudioContext.
        if (emscripten_is_main_browser_thread())
            m_outputFrame.store(int64_t(BrowserOutputTime() * m_rate));
        return m_outputFrame.load();
    }

    float GetPlayLatency() const { return m_latencyUs.load() / 1000000.0f; }

    void Update(float delta)
    {
        const double render = BrowserRenderTime();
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
    int m_rate;
    bool m_open;
    int64_t m_nextFrame;
    mutable std::atomic<int64_t> m_outputFrame;
    std::atomic<int> m_latencyUs;
};

REGISTER_SOUND_DRIVER(Browser);
