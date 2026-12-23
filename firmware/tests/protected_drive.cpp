#include "protected_drive.hpp"
#include "ChassisPowerLimiter.hpp"
#include <cstdio>

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr,"FAIL %d %s\n",__LINE__,#c); return 1; } } while(0)

int main()
{
    using P = chassis_safety::ProtectedDrive;
    CHECK(P::active(true,false,true));
    CHECK(!P::active(false,false,true) && !P::active(true,true,true) && !P::active(true,false,false));
    for (const float a : {-1.f,0.f,1.f})
    for (const float b : {-1.f,0.f,1.f})
    {
        if (!a && !b) continue;
        P p{};
        p.seed(0,0);
        for (int i=1; i<=220; ++i)
        {
            float x=a*1.2f, y=b*1.2f;
            chassis_def::clampProtectedTranslation(x,y);
            const float ox=p.x, oy=p.y;
            p.ramp(x,y,0.002f);
            CHECK(std::hypot(x-ox,y-oy)<=0.006001f);
            CHECK(std::abs(std::hypot(x,y)-std::min(i*0.006f,1.2f))<0.00001f);
        }
        float x=-a, y=-b;
        p.ramp(x,y,0.002f);
        CHECK(x*a+y*b<0 && std::hypot(x,y)<=0.006001f);
        x=y=0;
        p.ramp(x,y,0.002f);
        CHECK(x==0 && y==0 && p.x==0 && p.y==0);
    }
    P p{};
    p.seed(0.9f,0.f);
    float x=1.2f,y=0.f;
    p.ramp(x,y,0.003f);
    CHECK(std::abs(x-0.909f)<1e-6f);
    x=0.3f; y=1.f;
    p.ramp(x,y,0.002f);
    CHECK(x==0.3f && std::abs(y-0.006f)<1e-6f);
    p={};
    CHECK(!p.initialized);
    constexpr float unit=20.f/16384.f;
    std::array<float,4> raw{};
    for (unsigned i=0;i<4;++i)
    {
        const float sign=i%2 ? -1.f : 1.f;
        const float amps=10.f*sign;
        CHECK(p.limit(i,amps,P::braking(0,amps))==6.f*sign && p.clipped[i]);
        CHECK(p.limit(i,amps,P::braking(-sign,amps))==amps && !p.clipped[i]);
        CHECK(p.limit(i,3.f*sign,false)==3.f*sign);
        raw[i]=p.limit(i,amps,P::braking(sign,amps))/unit;
    }
    zenith::power::ChassisPowerLimiter limiter;
    for (float rpm : {0.f, 500.f, 3000.f})
    for (float budget : {28.f,30.f,35.f,40.f})
    {
        const auto result=limiter.limit(raw,{rpm,-rpm,rpm,-rpm},budget);
        for (float value : result.limitedrawcurrent) CHECK(std::abs(value*unit)<=6.00001f);
        CHECK(result.predictedlimitedpower_w<=budget+0.001f);
    }
}
