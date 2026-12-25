#include "BrowserAudioWriteahead.h"
#include <cassert>
#include <iostream>

static void exercise(int rate)
{
    const int capacity=32768-512;
    const auto ms=[&](int n){return rate*n/1000;};
    const int minimum=std::min(capacity,ms(80)), maximum=std::min(capacity,ms(240));
    BrowserAudioWriteahead ahead(rate,capacity);
    assert(ahead.Target()==std::min(capacity,ms(120)));
    int64_t queued=ahead.Target(), missing=0;
    const auto step=[&](unsigned advanced){
        queued-=advanced;
        if(queued<0) missing-=queued;
        ahead.Observe(advanced,queued);
        assert(ahead.Target()>=minimum && ahead.Target()<=maximum);
        // Model the producer: already published samples are never dropped.
        queued=std::max<int64_t>(queued,ahead.Target());
    };
    const auto quiet=[&](int seconds){
        for(int i=0;i<rate*seconds/128;i++) step(128);
    };

    quiet(4); // old policy reduced to 40 ms in under three seconds
    assert(ahead.Target()==std::min(capacity,ms(120)));
    // A 60 ms scheduling pause now fits without losing a single frame.
    for(int i=0;i<8;i++){step(ms(60));quiet(1);}
    assert(missing==0);
    quiet(150);
    assert(ahead.Target()==minimum && queued==minimum);
    // At the minimum, an isolated 60 ms delay is still recoverable.
    step(ms(60));
    assert(missing==0 && ahead.Target()>minimum);
    const int raised=ahead.Target();
    for(int i=0;i<1000;i++) ahead.Observe(0,0);
    assert(ahead.Target()==raised);
    quiet(5);
    assert(ahead.Target()==raised);
    // A larger-than-reserve outage can lose frames once; subsequent equal
    // pauses must fit after adaptation (if the ring can accommodate them).
    step(unsigned(maximum+128));
    assert(missing>0 && ahead.Target()==maximum);
    const auto firstLoss=missing;
    for(int i=0;i<5;i++){step(std::min(ms(150),maximum-128));quiet(3);}
    assert(missing==firstLoss);
    quiet(600);
    assert(ahead.Target()==minimum && queued==minimum);

    // Massive suspended-clock jump is bounded, not an overflowing target.
    ahead.Observe(UINT32_MAX,-1);
    assert(ahead.Target()==maximum);
}
static void large_callback()
{
    const int rate=48000, capacity=32768-512, burst=8192;
    BrowserAudioWriteahead old(rate,capacity), aware(rate,capacity,burst);
    int64_t oldQueue=old.Target(), newQueue=aware.Target(), oldMissing=0, newMissing=0;
    const auto step=[](BrowserAudioWriteahead &a,int64_t &q,int64_t &lost,unsigned n){
        q-=n;
        if(q<0) lost-=q;
        a.Observe(n,q);
        q=std::max<int64_t>(q,a.Target());
    };
    assert(aware.Target()>=2*burst+rate*35/1000);
    // Actual reported callback size: 171 ms at 48 kHz, with occasional
    // back-to-back callbacks before the native mixer thread gets CPU.
    for(int i=0;i<36;i++){
        const unsigned n=i%4==0?2*burst:burst;
        step(old,oldQueue,oldMissing,n);
        step(aware,newQueue,newMissing,n);
    }
    assert(oldMissing>0 && newMissing==0);
    assert(aware.Target()<=3*burst+rate*35/1000);
    // A small reported hardware buffer leaves the old timing unchanged.
    BrowserAudioWriteahead normal(rate,capacity,512);
    assert(normal.Target()==rate*120/1000);
    BrowserAudioWriteahead veryLarge(rate,capacity,INT32_MAX);
    assert(veryLarge.Target()==capacity);
    veryLarge.Observe(UINT32_MAX,-1);
    assert(veryLarge.Target()==capacity);
    std::cout << "8192-frame burst reserve: old missing " << oldMissing
              << ", device-aware missing " << newMissing << "\n";
}
int main()
{
    exercise(44100);
    exercise(48000);
    exercise(96000);
    exercise(192000);
    large_callback();
    std::cout << "Browser audio writeahead: jitter recovery, slow decay, bounded capacity\n";
}
