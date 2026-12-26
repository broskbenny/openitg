#ifndef ACTOR_EFFECT_TIMING_H
#define ACTOR_EFFECT_TIMING_H

#include <cmath>

// A legacy four-part effect cycle: ramp to half, hold, ramp back, hold.
// Convert it to the native actor's [0,1] phase without changing its
// color interpolation, effect clock or offset.
struct ActorEffectTiming
{
    float rise, half, fall, zero;
    ActorEffectTiming(): rise(0), half(0), fall(0), zero(0) {}
    float Duration() const { return rise+half+fall+zero; }
    bool Set(float a, float b, float c, float d)
    {
        if(!std::isfinite(a)||!std::isfinite(b)||!std::isfinite(c)||!std::isfinite(d)||
            a<0||b<0||c<0||d<0||!std::isfinite(a+b+c+d)||a+b+c+d<=0)
            return false;
        rise=a; half=b; fall=c; zero=d;
        return true;
    }
    float Phase(float time) const
    {
        if(time<0) return 0;
        if(time<rise) return 0.5f*time/rise;
        time-=rise;
        if(time<half) return 0.5f;
        time-=half;
        if(time<fall) return 0.5f+0.5f*time/fall;
        return 1;
    }
};
#endif
