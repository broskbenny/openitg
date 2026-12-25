#ifndef OPENITG_BROWSER_AUDIO_WRITEAHEAD_H
#define OPENITG_BROWSER_AUDIO_WRITEAHEAD_H

#include <algorithm>
#include <cstdint>

// Adapt only the final mixed PCM queue. The decoder's streaming reserve and
// the mapping between mixed frames and the hardware audio clock are separate.
class BrowserAudioWriteahead
{
public:
    explicit BrowserAudioWriteahead(int rate):
        m_min(rate*40/1000), m_max(rate*80/1000),
        m_guard(rate*20/1000), m_step(std::max(1,rate*4/1000)),
        m_interval(std::max(1,rate/4)), m_target(m_max), m_stable(0) {}

    int Target() const { return m_target; }

    // advanced: frames rendered since the previous mixer wake.
    // remaining: already published audio ahead of that render cursor,
    // before producing more. It can be negative after starvation.
    void Observe(uint32_t advanced, int64_t remaining)
    {
        if (!advanced) return; // stopped/suspended audio clock
        if (remaining < m_guard || advanced > uint32_t(m_target/2)) {
            // Recover the old, conservative queue immediately when the
            // worker wakes late; never discard/rewrite already published PCM.
            m_target = m_max;
            m_stable = 0;
            return;
        }
        m_stable += advanced;
        if (m_stable >= uint32_t(m_interval)) {
            m_target = std::max(m_min,m_target-m_step);
            m_stable = 0;
        }
    }

private:
    const int m_min, m_max, m_guard, m_step, m_interval;
    int m_target;
    uint32_t m_stable;
};

#endif

