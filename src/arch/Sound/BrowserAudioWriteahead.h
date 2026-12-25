#ifndef OPENITG_BROWSER_AUDIO_WRITEAHEAD_H
#define OPENITG_BROWSER_AUDIO_WRITEAHEAD_H

#include <algorithm>
#include <cstdint>

// Adapt only the final mixed PCM queue. The decoder's streaming reserve and
// the mapping between mixed frames and the hardware audio clock are separate.
// Prefer uninterrupted audio: a short stretch of good scheduling is not proof
// that a phone or heavily loaded computer can sustain low writeahead.
class BrowserAudioWriteahead
{
public:
    BrowserAudioWriteahead(int rate, int capacity, int baseFrames=0):
        m_min(std::min(capacity,std::max(rate*80/1000,
            LargeCallback(rate,capacity,baseFrames)+rate*35/1000))),
        m_max(std::min(capacity,std::max(rate*240/1000,
            3*LargeCallback(rate,capacity,baseFrames)+rate*35/1000))),
        m_guard(rate*35/1000), m_growth(std::max(1,rate*40/1000)),
        m_step(std::max(1,rate*10/1000)), m_interval(std::max(1,rate*30)),
        m_target(std::min(capacity,std::max(rate*120/1000,
            2*LargeCallback(rate,capacity,baseFrames)+rate*35/1000))), m_stable(0) {}

    int Target() const { return m_target; }

    // advanced: frames rendered since the previous mixer wake.
    // remaining: already published audio ahead of that render cursor,
    // before producing more. It can be negative after starvation.
    void Observe(uint32_t advanced, int64_t remaining)
    {
        if (!advanced) return; // stopped/suspended audio clock
        if (remaining < m_guard || advanced > uint32_t(m_target/2)) {
            // Recover before starvation when possible. A late wake is evidence
            // of scheduling jitter; reserve enough for the observed gap plus
            // a safety margin. Do not discard/rewrite already published PCM.
            m_target = int(std::min<int64_t>(m_max,
                std::max<int64_t>(int64_t(m_target)+m_growth,
                                  int64_t(advanced)+m_guard)));
            m_stable = 0;
            return;
        }
        m_stable += advanced;
        // Hold the larger reserve across bursts of load. Retreat slowly,
        // never below the former fixed 80 ms queue.
        if (m_stable >= uint32_t(m_interval)) {
            m_target = std::max(m_min,m_target-m_step);
            m_stable = 0;
        }
    }

private:
    // Preserve the established policy on ordinary devices. On a device
    // with e.g. an 8192-frame callback, even two normal callbacks can
    // exhaust a 240 ms reserve. Size the reserve from the browser's
    // actual base buffer, not its separate physical-output latency.
    static int LargeCallback(int rate, int capacity, int frames)
    {
        return frames>=rate*80/1000 ? std::min(frames,capacity) : 0;
    }

    const int m_min, m_max, m_guard, m_growth, m_step, m_interval;
    int m_target;
    uint32_t m_stable;
};

#endif
