#include "ActorEffectTiming.h"
#include <cassert>
#include <cmath>
static bool near(float a,float b){return std::abs(a-b)<0.0001f;}
int main(){
 ActorEffectTiming t;
 assert(t.Duration()==0);
 assert(t.Set(.2f,0,1.8f,0));
 assert(near(t.Duration(),2)); assert(near(t.Phase(.1f),.25f)); assert(near(t.Phase(.2f),.5f));assert(near(t.Phase(1.1f),.75f));assert(near(t.Phase(2),1));
 assert(t.Set(.2f,1.8f,.2f,1.8f)); assert(near(t.Duration(),4));assert(near(t.Phase(1),.5f));assert(near(t.Phase(2.1f),.75f));assert(near(t.Phase(3),1));
 assert(t.Set(0,1,0,1)); assert(near(t.Phase(0),.5f)); assert(near(t.Phase(1),1));
 assert(!t.Set(0,0,0,0)); assert(!t.Set(-1,1,1,1));assert(!t.Set(INFINITY,0,0,0)); assert(near(t.Duration(),2));
}
