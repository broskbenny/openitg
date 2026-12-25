#include "BrowserAudioWriteahead.h"
#include <cassert>
#include <iostream>

static void exercise(int rate)
{
    BrowserAudioWriteahead ahead(rate);
    const int minimum=rate*40/1000, maximum=rate*80/1000;
    const unsigned quantum=128;
    assert(ahead.Target()==maximum);
    int64_t queued=maximum;
    // Simulate ordinary Worklet quanta with the native producer filling the
    // requested target; queue should shrink by playback, not dropped samples.
    for (int i=0;i<rate*4/int(quantum);i++) {
        queued-=quantum;
        assert(queued>=0);
        const int before=ahead.Target();
        ahead.Observe(quantum,queued);
        assert(ahead.Target()<=before && ahead.Target()>=minimum);
        if(queued<ahead.Target()) queued=ahead.Target();
    }
    assert(ahead.Target()==minimum);
    assert(queued==minimum);
    // Suspended clocks cannot affect the target or reset the audio queue.
    for(int i=0;i<1000;i++) ahead.Observe(0,0);
    assert(ahead.Target()==minimum);
    // A real late wake raises the safety reserve before the next write.
    const unsigned late=rate*30/1000;
    queued-=late;
    assert(queued>0);
    ahead.Observe(late,queued);
    assert(ahead.Target()==maximum);
    queued=maximum;
    // The policy also recovers immediately after unavoidable starvation.
    ahead.Observe(unsigned(maximum+128),-128);
    assert(ahead.Target()==maximum);
    // A second quiet interval converges again without clock discontinuities.
    for (int i=0;i<rate*4/int(quantum);i++) {
        queued-=quantum;
        assert(queued>=0);
        ahead.Observe(quantum,queued);
        if (queued<ahead.Target()) queued=ahead.Target();
    }
    assert(ahead.Target()==minimum);
}
int main()
{
    exercise(44100);
    exercise(48000);
    exercise(96000);
    std::cout << "Browser audio writeahead: adaptive, bounded and suspension-safe\n";
}

