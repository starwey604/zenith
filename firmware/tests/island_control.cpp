#include "island_settings.hpp"
#include "island.hpp"
#include "island_remote.hpp"
#include "chassis_keyboard.hpp"
#include "chassis_def.hpp"
#include "tactical_state.hpp"
#include "ui_mode.hpp"
#include "YawCompensator.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

using namespace island::control;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"FAIL %d %s\n",__LINE__,#x); std::abort(); } } while(0)

struct Sample
{
    float position_rad{}, speed_rad_s{}, torque_nm{};
    unsigned received_ms{}, rx_count{1}, status{1};
};
struct Feedback
{
    unsigned online_mask{15}, registered_mask{15}, fault_mask{};
    std::array<Sample,4> motors{};
};

// Synthetic values only. No physical bus or motor objects.
struct Rig
{
    island_def::Configs motors = island_def::kMotors;
    Settings cfg{};
    Feedback rx{};
    Request request{Event::Prepare,{},true,true,false};
    unsigned now{}, releases{}, frames{}, fail_mask{};
    std::array<Frame,4> last{};
    std::array<unsigned,4> count{};
    Rig()
    {
        cfg.motion = {2,10,1,0.1f,0,1,0.01f,0.2f,400,600,40,12};
        cfg.freshness_ms = 10;
        for (unsigned i=0;i<4;++i)
        {
            auto& m = motors[i];
            m.master_id = 0x40+i;
            m.mode = motor::DmMode::MIT;
            m.feedback = island_def::Feedback::Periodic;
            m.bitrate = island_def::kBusBitrate;
            m.watchdog_ms = 20;
            m.p_max = 10; m.v_max = 20; m.t_max = 30;
            m.direction = i%2 ? -1 : 1;
            m.classic_status_verified = true;
            m.mos_limit_c = 80; m.rotor_limit_c = 90;
            cfg.axes[i] = {1,0,10,15,500,5,i<2 ? 0.f : 10.f,1,0,-0.1f,1.1f};
        }
    }
    bool operator()(unsigned i, const Frame& f)
    {
        if (f==disable) ++releases;
        else { ++frames; last[i]=f; ++count[i]; }
        return !(fail_mask & (1U<<i));
    }
    void tick(Controller& c, Event e=Event::None)
    {
        for (auto& m:rx.motors) m.received_ms = now;
        request.event = e;
        c.step(now,request,rx,*this);
        now += 2;
    }
};

static void schedule()
{
    Rig r;
    Controller c(r.cfg,r.motors,true);
    r.tick(c,Event::Prepare);
    for (unsigned t=0;t<500;++t)
    {
        r.tick(c,t==0 ? Event::Track : Event::None);
        CHECK(c.output.due == (t%2 ? 12U : 3U));
        CHECK(r.frames==2*(t+1));
    }
    for (auto n:r.count) CHECK(n==250);
    CHECK(c.max_gap_ms==4 && !c.failed);
    r.now += 2;
    r.tick(c);
    CHECK(c.output.fault==Fault::Timing && r.releases==4 && r.frames==1000);
}

static void mit()
{
    Frame f{};
    motor::packMit(f.data(),0x1234,0x567,0x89A,0xBCD,0xEF0);
    CHECK((f==Frame{0x12,0x34,0x56,0x78,0x9A,0xBC,0xDE,0xF0}));
    Rig r;
    Controller c(r.cfg,r.motors,true);
    r.request.speeds={1,1};
    r.tick(c,Event::Prepare);
    r.tick(c,Event::Track);
    CHECK(r.last[0][2]>=128 && r.last[1][2]<128);
    CHECK(r.last[0][4]==0 && r.last[0][5]>0);
    r.tick(c);
    CHECK(r.last[2][4]>0 && r.last[2][5]>0);
    r.rx.motors[1].torque_nm=16;
    r.tick(c);
    CHECK(!c.active() && c.output.fault==Fault::Feedback && r.releases==4);
}

static void sequence()
{
    Rig r;
    Controller c(r.cfg,r.motors,true);
    r.tick(c,Event::Prepare);
    r.tick(c,Event::Track);
    for (auto event:{Event::Extend,Event::Retract})
    {
        r.tick(c,event);
        for (unsigned i=0;i<220 && c.active();++i)
        {
            r.rx.motors[2].position_rad=c.output.legs[0];
            r.rx.motors[3].position_rad=-c.output.legs[1];
            r.tick(c);
        }
        CHECK(c.output.phase==(event==Event::Extend ? Phase::Supporting : Phase::Disabled));
    }
    CHECK(!c.active() && r.releases==4);
    r.tick(c,Event::Prepare);
    r.fail_mask=2;
    r.tick(c,Event::Track);
    CHECK(c.output.fault==Fault::Transmission && !c.active());
    for (unsigned i=0;i<10;++i) r.tick(c,Event::Track);
    CHECK(r.releases==9 && c.failed==3);
}

static void gates()
{
    Rig r;
    Rig bounds;
    Controller limited(bounds.cfg,bounds.motors,true);
    bounds.rx.motors[2].position_rad=-0.005f;
    bounds.tick(limited,Event::Prepare);
    CHECK(limited.output.phase==Phase::Ready);
    bounds.tick(limited,Event::Track);
    bounds.rx.motors[2].position_rad=-0.11f;
    bounds.tick(limited);
    CHECK(limited.output.fault==Fault::Limit && bounds.releases==4);
    Controller off(r.cfg,r.motors,island::kAllowTx);
    Controller defaults(kSettings,island_def::kMotors,true);
    for(auto c:{&off,&defaults})
    {
        CHECK(!c->ready());
        r.tick(*c,Event::Prepare); r.tick(*c,Event::Track); c->halt(r);
    }
    CHECK(!r.frames && !r.releases);
    for(unsigned i=0;i<4;++i)
    {
        auto m=r.motors;
        m[i].master_id.reset(); CHECK(!valid(r.cfg,m));
        auto cfg=r.cfg;
        cfg.axes[i].kd=0; CHECK(!valid(cfg,r.motors));
        cfg.axes[i].kd=std::numeric_limits<float>::quiet_NaN();
        CHECK(!valid(cfg,r.motors));
    }
    Controller c(r.cfg,r.motors,true);
    r.request.authorized=false;
    r.tick(c,Event::Prepare); r.tick(c,Event::Track);
    CHECK(!r.frames && !r.releases);
    r.request.authorized=true;
    r.tick(c,Event::Prepare); r.tick(c,Event::Track);
    c.step(r.now+10,r.request,r.rx,r);
    CHECK(c.output.fault==Fault::Feedback && r.releases==4);
    r.tick(c,Event::Track);
    CHECK(!c.active());
    r.tick(c,Event::Reset); r.tick(c,Event::Prepare); r.tick(c,Event::Track);
    CHECK(c.active());
    c.halt(r);
    CHECK(!c.active() && r.releases==8);
}

static void remoteMode()
{
    Rig r;
    Controller c(r.cfg,r.motors,true);
    island::RemoteMode mode{};
    const auto step = [&](bool left=false, bool trigger=false, float ly=0.f, bool right=false) {
        const bool taken = mode.update(true,true,left,right,trigger,ly,c.output.phase,
                                       r.cfg.motion.speed_max);
        r.request=mode.request;
        r.rx.motors[2].position_rad=c.output.legs[0];
        r.rx.motors[3].position_rad=-c.output.legs[1];
        r.tick(c,mode.request.event);
        return taken;
    };
    CHECK(!mode.update(false,true,true,false,false,0,Phase::Disabled,2));
    CHECK(!mode.update(true,false,true,false,false,0,Phase::Disabled,2));
    CHECK(!step(false,true));
    CHECK(step(true,false,1) && !mode.selected);
    CHECK(step(true) && mode.selected && c.output.phase==Phase::Ready);
    CHECK(step(false,false,0.5f) && c.output.phase==Phase::Tracking);
    CHECK(mode.request.speeds[0]==1 && mode.request.speeds[1]==1);
    CHECK(step(false,false,-0.5f) && mode.request.speeds[0]==-1 && mode.request.speeds[1]==-1);
    CHECK(step(false,true) && c.output.phase==Phase::Extending);
    for(int i=0;i<210;++i) CHECK(step());
    CHECK(c.output.phase==Phase::Supporting);
    CHECK(step(true) && mode.selected && c.active());
    CHECK(step(false,true) && c.output.phase==Phase::Retracting);
    for(int i=0;i<210;++i) CHECK(step());
    CHECK(c.output.phase==Phase::Tracking && mode.selected);
    CHECK(step(false,true) && c.output.phase==Phase::Extending);
    for(int i=0;i<80;++i) CHECK(step());
    CHECK(step(false,true) && c.output.phase==Phase::Retracting);
    for(int i=0;i<210;++i) CHECK(step());
    CHECK(c.output.phase==Phase::Tracking);
    CHECK(step(true) && !mode.selected && !c.active() && r.releases==4);
    CHECK(!step(false,true));
    CHECK(step(true) && step());
    CHECK(step(false,false,0,true) && !mode.selected);
    CHECK(step(true) && step());
    CHECK(!mode.update(false,true,false,false,false,1,c.output.phase,2));
    CHECK(!mode.selected && !mode.request.authorized);
    r.request=mode.request;
    r.tick(c);
    CHECK(!c.active() && c.output.fault==Fault::Remote);
    CHECK(step(true) && !mode.selected && !c.active());
    CHECK(step(true) && c.output.phase==Phase::Ready);
}

static void keyboardMode()
{
    using Keys = chassis_remote::Keyboard;
    Keys k{};
    Rig r;
    Controller c(r.cfg,r.motors,true);
    bool fast = false;
    auto tick = [&](unsigned keys=0, bool allow=true) {
        const auto action = k.gear(true,keys,false,fast,false);
        if (action == Keys::GearAction::Fast) fast = true;
        if (action == Keys::GearAction::Normal) fast = false;
        r.request = k.update(keys,c.output.phase,r.cfg.motion.speed_max,allow);
        r.rx.motors[2].position_rad = c.output.legs[0];
        r.rx.motors[3].position_rad = -c.output.legs[1];
        r.tick(c,r.request.event);
    };
    tick(Keys::shift|Keys::ctrl|Keys::e);
    CHECK(!fast && !k.spin && !r.frames);
    tick(); tick(Keys::shift); tick(Keys::shift);
    CHECK(fast);
    tick(); tick(Keys::ctrl); tick(Keys::ctrl);
    CHECK(k.spin && fast);
    tick(Keys::q|Keys::e); tick(Keys::ctrl|Keys::z);
    CHECK(!k.spin && !k.direction && !r.frames && !r.request.authorized);
    tick(Keys::shift);
    CHECK(!fast);
    tick(Keys::q); tick(Keys::q);
    CHECK(c.active() && k.direction==1 && r.request.speeds[0]==2 && r.request.speeds[1]==2);
    tick(Keys::ctrl);
    CHECK(!k.spin);
    tick(Keys::q);
    CHECK(!k.direction && !r.request.speeds[0]);
    tick(Keys::z); tick(Keys::z);
    CHECK(k.direction==-1 && r.request.speeds[0]==-2 && r.request.speeds[1]==-2);
    tick(); tick(Keys::z);
    CHECK(!k.direction);
    tick(Keys::q); tick(Keys::z);
    CHECK(k.direction==-1);
    tick(Keys::z|Keys::q);
    CHECK(!k.direction);
    tick(Keys::ctrl);
    CHECK(k.spin && !c.active());
    tick(); tick(Keys::ctrl); tick();
    CHECK(!k.spin);
    for (unsigned i=0;i<215;++i) tick(Keys::e);
    CHECK(c.output.phase==Phase::Supporting && !k.direction);
    tick(Keys::ctrl);
    CHECK(!k.spin);
    tick(Keys::e);
    CHECK(c.output.phase==Phase::Retracting);
    for (unsigned i=0;i<215;++i) tick();
    CHECK(c.output.phase==Phase::Tracking);
    tick(Keys::e);
    for (unsigned i=0;i<80;++i) tick();
    tick(Keys::e);
    CHECK(c.output.phase==Phase::Retracting);
    k = {};
    const auto disabled = k.update(0,Phase::Disabled,0,false);
    CHECK(!disabled.authorized && !k.spin);
    for (auto key : {Keys::q,Keys::e,Keys::z})
        CHECK(!k.update(key,Phase::Disabled,2,false).authorized && !k.direction);
}

static void drive()
{
    using K = chassis_remote::Keyboard;
    using A = K::GearAction;
    using namespace zenith::tactical;
    K k{};
    CHECK(k.gear(true,K::shift,false,true,false)==A::Normal);
    k.update(0,Phase::Disabled,0,false);
    for (auto state : {State::Normal,State::Boost,State::LowEnergy,State::FaultSafe,State::CapOffline})
    {
        for (bool fast : {false,true})
        {
            auto expected = gearLocked(state) && !fast ? A::Reject : fast ? A::Normal : A::Fast;
            CHECK(k.gear(false,0,true,fast,gearLocked(state))==expected);
            CHECK(k.gear(true,K::shift,false,fast,gearLocked(state))==expected);
            CHECK(k.gear(true,K::shift,true,fast,gearLocked(state))==expected);
        }
    }
    CHECK(k.gear(false,K::shift,false,false,false)==A::Keep);
    k.update(K::shift,Phase::Disabled,0,false);
    CHECK(k.gear(true,K::shift,false,true,false)==A::Keep);
    CHECK(chassis_def::driveLimits(false).linear==1.4f);
    CHECK(chassis_def::driveLimits(false).yaw==2.5f);
    CHECK(std::abs(chassis_def::driveLimits(true).linear-3.04f)<0.001f);
    CHECK(std::abs(chassis_def::driveLimits(true).yaw-7.6f)<0.001f);
    for (bool fast : {false,true}) {
        const auto protect = chassis_def::driveLimits(fast,true);
        CHECK(protect.linear==1.2f && protect.yaw==2.5f);
        float x=protect.linear, y=-protect.linear;
        chassis_def::clampProtectedTranslation(x,y);
        CHECK(x>0 && x==-y && std::abs(std::sqrt(x*x+y*y)-1.2f)<0.00001f);
        x=0.f; y=-0.6f;
        chassis_def::clampProtectedTranslation(x,y);
        CHECK(x==0.f && y==-0.6f);
    }
    island::RemoteMode m{};
    CHECK(!m.update(true,true,true,false,true,0,Phase::Disabled,0,false));
    CHECK(!m.selected && !m.request.authorized);
    CHECK(!m.update(true,true,false,false,true,0,Phase::Disabled,0,false));
    algo::YawCompensator yaw;
    yaw.update(0,0,0,0.002f);
    yaw.reset();
    CHECK(yaw.update(0,1.57f,0,0.002f)==0);
    CHECK(!std::strcmp(ui_dashboard::modePrefix(true,true,false),"KB SPIN "));
    CHECK(!std::strcmp(ui_dashboard::modePrefix(true,false,true),"KB ISLAND "));
}

static void interlock()
{
    Rig r;
    island::Interlock gate;
    island::StopLimits limits{0.1f,0.5f,0.2f,10,5};
    struct { unsigned online_mask=15; float speed_rad_s[4]{}; } wheels;
    unsigned now=100;
    auto tick=[&](float gyro=0,bool moving=false,unsigned age=0) {
        for(auto& m:r.rx.motors) m.received_ms=now;
        gate.update(now,limits,r.cfg,r.motors,wheels,gyro,now-age,r.rx,moving,false);
        now+=2;
    };
    for(int i=0;i<6;++i) tick();
    CHECK(gate.prepare && gate.spin);
    tick(1);
    CHECK(!gate.prepare);
    for(int i=0;i<6;++i) tick();
    CHECK(gate.prepare);
    tick(0,false,6);
    CHECK(!gate.prepare);
    wheels.speed_rad_s[0]=1;
    for(int i=0;i<6;++i) tick();
    CHECK(!gate.prepare);
    wheels.speed_rad_s[0]=0;
    r.rx.motors[1].speed_rad_s=1;
    tick();
    CHECK(!gate.spin && !gate.prepare);
    r.rx.motors[1].speed_rad_s=0;
    for(int i=0;i<6;++i) tick();
    CHECK(gate.spin && gate.prepare);
    r.rx.motors[2].position_rad=1;
    tick();
    CHECK(!gate.spin && !gate.prepare);
    r.rx.motors[2].position_rad=0;
    tick(0,true);
    CHECK(!gate.spin);
    chassis_remote::Keyboard k;
    k.update(0,Phase::Tracking,2,true,false);
    k.update(k.ctrl,Phase::Tracking,2,true,false);
    CHECK(!k.spin);
    Controller c(r.cfg,r.motors,true);
    r.tick(c,Event::Prepare);
    r.tick(c,Event::Track);
    CHECK(c.active() && !c.moving());
    r.request.speeds={1,1};
    r.tick(c); r.tick(c);
    CHECK(c.moving());
}

int main(int argc,char** argv)
{
    CHECK(argc==2);
    if (!std::strcmp(argv[1],"P2")) schedule();
    else if (!std::strcmp(argv[1],"P3")) mit();
    else if (!std::strcmp(argv[1],"P4")) sequence();
    else if (!std::strcmp(argv[1],"P5")) gates();
    else if (!std::strcmp(argv[1],"remote")) remoteMode();
    else if (!std::strcmp(argv[1],"keyboard")) keyboardMode();
    else if (!std::strcmp(argv[1],"drive")) drive();
    else if (!std::strcmp(argv[1],"interlock")) interlock();
    else return 1;
}
