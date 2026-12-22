#include "supercap.hpp"
#include "ChassisPowerLimiter.hpp"
#include <limits>
#include "../Users/tasks/chassis/drive_gate.hpp"
#include "../Users/tasks/chassis/chassis_safety.hpp"
#include "state.hpp"
#include "power_outer.hpp"
#include "dji_m3508.hpp"
#include "ui_mode.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"FAIL %d %s\n",__LINE__,#x); std::abort(); } } while(0)
using namespace supercap;
using Bus = motor::MotorBase;

static void cycle(int energy=80, float buffer=60, bool available=true, bool ready=true)
{
    test_ms += 2;
    setBufferEnergy(buffer,buffer>=0);
    if (energy >= 0)
    {
        const uint8_t f[8]{uint8_t(available),0,uint8_t(energy)};
        Bus::receive(nullptr,f,8);
    }
    poll(test_ms,ready);
}
static void checkLimit(float watts, const char* reason)
{
    const auto d=powerDecision();
    CHECK(!fastGear() && autoEnabled() && power_outer::enabled());
    CHECK(d.protected_limit && d.boost_w==0 && d.target_w==watts);
    CHECK(safety::slew(255,d,0.6f)==watts);
    CHECK(!requestGear(true));
    applyGearPreset(true);
    CHECK(!fastGear());
    const auto* label=ui_dashboard::protectionLabel(state::get<SuperCapState>(),false);
    CHECK(label && !std::strcmp(label,reason));
}
static void shiftUp()
{
    CHECK(!fastGear() && !gearProtected());
    CHECK(requestGear(true));
    cycle();
    CHECK(fastGear() && !autoEnabled() && !power_outer::enabled());
    CHECK(powerDecision().target_w==255 && powerDecision().referee_limit_w==50);
}
static void checkStopRecovery()
{
    chassis_remote::DriveGate gate;
    CHECK(gate.accept(true,true,false,true));
    shiftUp();
    CHECK(requestGear(true));
    gate.lock();
    setDriveStopped(true);
    CHECK(driveStopped() && !fastGear() && autoEnabled() && power_outer::enabled());
    CHECK(powerDecision().target_w==100);
    for(int i=0;i<500;++i)
    {
        CHECK(!requestGear(true));
        applyGearPreset(true);
        cycle();
        setDriveStopped(true);
        CHECK(!fastGear() && driveStopped());
    }
    CHECK(!gate.accept(true,true,false,true));
    CHECK(!gate.accept(true,false,true,true));
    CHECK(!gate.accept(true,true,false,false));
    CHECK(gate.accept(true,true,false,true));
    setDriveStopped(false);
    cycle();
    CHECK(!driveStopped() && !fastGear() && powerDecision().target_w==100);
    shiftUp();

    // A second stop overlaps a low buffer. Rearming cannot clear that lock.
    setDriveStopped(true);
    cycle(80,29);
    setDriveStopped(false);
    checkLimit(40,"LOW BUF");
    cycle();
    CHECK(!fastGear());
    CHECK(requestGear(true));
    setDriveStopped(true);
    setDriveStopped(false);
    cycle();
    CHECK(!fastGear());
}

static void checkForcedGear()
{
    using namespace zenith::power;
    ChassisPowerLimiter limiter;
    const std::array<float,4> raw{12000,12000,12000,12000};
    const std::array<float,4> rpm{5000,5000,5000,5000};
    auto run = [&] {
        return limiter.limit(raw,rpm,powerDecision().target_w,
            forceFastGear() ? PowerMode::TestMonitorOnly : PowerMode::Enforce);
    };
    cycle(80,0);
    CHECK(run().was_limited);
    CHECK(!requestGear(true) && setForceFastGear(true));
    CHECK(!fastGear());
    cycle(80,0);
    CHECK(fastGear() && forceFastGear() && !powerDecision().protected_limit);
    CHECK(powerDecision().target_w==300);
    const auto full = run();
    CHECK(full.predictedinitialpower_w>300 && full.scale_factor==1 && !full.was_limited);
    CHECK(full.limitedrawcurrent==raw && full.predictedlimitedpower_w==full.predictedinitialpower_w);
    const float nan=std::numeric_limits<float>::quiet_NaN();
    const auto safe=limiter.limit({20000,-20000,nan,8000},{5000,5000,5000,nan},40,PowerMode::TestMonitorOnly);
    CHECK(safe.limitedrawcurrent[0]==16000 && safe.limitedrawcurrent[1]==-16000);
    CHECK(safe.limitedrawcurrent[2]==0 && safe.limitedrawcurrent[3]==0);
    CHECK(limiter.limit(raw,rpm,0,PowerMode::TestMonitorOnly).scale_factor==0);
    CHECK(setForceFastGear(false));
    cycle(80,0);
    CHECK(!forceFastGear() && !fastGear() && power_outer::enabled());
    CHECK(powerDecision().protected_limit && powerDecision().target_w==40);
    CHECK(run().was_limited && run().predictedlimitedpower_w<=40.01f);
    cycle();
    shiftUp();
    CHECK(!forceFastGear() && run().was_limited && run().predictedlimitedpower_w<=255.01f);
    CHECK(setForceFastGear(true));
    cycle();
    CHECK(forceFastGear() && !run().was_limited);
    CHECK(requestGear(true));
    cycle();
    CHECK(!forceFastGear() && fastGear() && run().was_limited);
    CHECK(setForceFastGear(true));
    cycle();
    cycle(80,60,false);
    CHECK(!forceFastGear() && !fastGear() && !setForceFastGear(true));
    cycle();
    CHECK(setForceFastGear(true));
    cycle();
    CHECK(!run().was_limited);
    setRefereeOnline(false);
    cycle();
    CHECK(!forceFastGear() && !fastGear() && !setForceFastGear(true));
    setRefereeOnline(true);
    cycle();
    CHECK(!forceFastGear() && setForceFastGear(true));
    cycle(80,60,true,false);
    CHECK(!forceFastGear() && !setForceFastGear(true));
    cycle();
    CHECK(setForceFastGear(true));
    cycle();
    CHECK(forceFastGear() && fastGear() && powerDecision().target_w==300);
    setDriveStopped(true);
    CHECK(!forceFastGear() && !fastGear() && !setForceFastGear(true));
    setDriveStopped(false);
    cycle();
    CHECK(!fastGear() && setForceFastGear(true));
    cycle(14);
    CHECK(!forceFastGear() && !fastGear() && !setForceFastGear(true));
    cycle();
    CHECK(setForceFastGear(true));
    cycle();
    for(int i=0;i<100;++i) cycle(-1);
    CHECK(!forceFastGear() && !fastGear() && !setForceFastGear(true));
    cycle();
    CHECK(!fastGear() && setForceFastGear(true));
    cycle();
    setCommand(false,50);
    cycle();
    CHECK(!forceFastGear() && !fastGear() && !enabled() && !setForceFastGear(true));
    setCommand(true,50);
    cycle();
    CHECK(!fastGear());
}

static void checkDriveSafety()
{
    using namespace chassis_safety;
    CHECK(checkWheels(0,false,false,true)==WheelCheck::Ready);
    CHECK(checkWheels(kFaultWheelLost,false,false,true)==WheelCheck::Waiting);
    CHECK(checkWheels(kFaultWheelLost,false,false,false)==WheelCheck::Fault);
    CHECK(checkWheels(kFaultWheelLost,true,false,true)==WheelCheck::Fault);
    CHECK(checkWheels(kFaultWheelLost,false,true,true)==WheelCheck::Fault);
    for (const auto bit : {kFaultMotorError,kFaultOverTemp,kFaultBusOff,kFaultRemoteLost})
    {
        CHECK(checkWheels(bit,false,false,true)==WheelCheck::Fault);
        CHECK(checkWheels(bit|kFaultWheelLost,false,false,true)==WheelCheck::Fault);
    }

    cycle();
    shiftUp();
    cancelForceTest();
    CHECK(fastGear() && !forceTestBusy() && !setForceFastGear(true));
    cycle();
    CHECK(setForceFastGear(true) && forceTestBusy());
    cancelForceTest();
    cycle();
    CHECK(!forceTestBusy() && fastGear());
    CHECK(setForceFastGear(true));
    cycle();
    CHECK(forceFastGear() && forceTestBusy());
    cancelForceTest();
    CHECK(!forceTestBusy() && !fastGear() && autoEnabled() && power_outer::enabled());
    CHECK(!setForceFastGear(true));
    cycle(80,60,true,false);
    CHECK(!setForceFastGear(true));
    cycle();
    CHECK(!forceFastGear() && !fastGear());

    using namespace ui_dashboard;
    CHECK(!std::strcmp(gearText(gearDisplay(false,false,false)),"NORM"));
    CHECK(!std::strcmp(gearText(gearDisplay(false,false,true)),"BOOST"));
    CHECK(!std::strcmp(gearText(gearDisplay(false,true,true)),"TEST"));
    CHECK(!std::strcmp(gearText(gearDisplay(true,true,true)),"SAFE"));
    auto p=stoppedPower(1234,45,82);
    CHECK(p.stopped && p.timestamp_ms==1234 && p.p_ref_w==45 && p.energy_pct==82);
    CHECK(!p.test_unlimited && !p.was_limited && !p.p_target_w && !p.p_eff_w);
    CHECK(!p.p_pred_initial_w && !p.p_pred_limited_w && !p.boost_eff_w);
    for (unsigned i=0;i<4;i++) CHECK(!p.cmd_raw[i] && !p.limited_raw[i]);
}

int main()
{
    CHECK(init() && !requestGear(true));
    setRefereeOnline(true);
    cycle();
    CHECK(powerDecision().target_w==100);
    checkDriveSafety();
    checkForcedGear();
    checkStopRecovery();
    shiftUp();
    cycle(15,30);
    CHECK(fastGear());
    cycle(14); checkLimit(50,"LOW CAP");
    cycle(20); checkLimit(50,"LOW CAP");
    cycle(21); shiftUp();
    cycle(80,29); checkLimit(40,"LOW BUF");
    cycle(80,-1); checkLimit(40,"LOW BUF");
    cycle(80,40); checkLimit(40,"LOW BUF");
    cycle(80,41); shiftUp();
    cycle(5,15); checkLimit(40,"LOW BUF");
    cycle(20,41); checkLimit(50,"LOW CAP");
    cycle(); shiftUp();
    cycle(90,60,false); checkLimit(50,"CAP NA");
    cycle(); shiftUp();
    for(int i=0;i<99;++i) cycle(-1);
    CHECK(fastGear());
    cycle(-1); checkLimit(50,"CAP OFF");
    CHECK(Bus::tx[2]==50 && Bus::count==(test_ms-1)/10);
    cycle(); shiftUp();
    setCommand(false,50);
    cycle(); checkLimit(50,"CAP DIS");
    CHECK(!enabled());
    setCommand(true,50);
    cycle(); shiftUp();
    setPowerLimit(45);
    cycle(10,10); checkLimit(36,"LOW BUF");
    cycle(); CHECK(!fastGear() && powerDecision().target_w==95);
    CHECK(requestGear(true));
    cycle(0); checkLimit(45,"LOW CAP");
    setRefereeOnline(false);
    cycle(-1); checkLimit(35,"LOW CAP");
    setPTarget(300); setAuto(false);
    cycle(5); checkLimit(35,"LOW CAP");
    cycle(80); CHECK(!fastGear() && autoEnabled());
    CHECK(safety::slew(35,powerDecision(),0.5f)==35.5f);
}
