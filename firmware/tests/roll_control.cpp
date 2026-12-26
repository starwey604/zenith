#include "roll.hpp"
#include "roll_control.hpp"
#include "state.hpp"
#include "dji_m3508.hpp"
#undef NDEBUG
#include <cassert>

int main()
{
    using namespace motor;
    static_assert(roll::kLeftId == 6 && roll::kRightId == 7 && roll::kGroupId == 0x1FF);
    static_assert(roll::kLeftSign == -1 && roll::kRightSign == 1);
    std::uint8_t data[8]{};
    for (unsigned id = 0; id <= 0x7ff; ++id)
        assert(can3::permits(id, data, 8) == (id == 0x1ff));
    for (unsigned len = 0; len <= 9; ++len)
        assert(can3::permits(0x1ff, data, len) == (len == 8));
    assert(!can3::permits(0x1ff, nullptr, 8));
    for (unsigned i = 0; i < 8; ++i)
    {
        data[i] = 0xff;
        assert(can3::permits(0x1ff, data, 8) == (i >= 2 && i < 6));
        data[i] = 0;
    }
    assert(roll::init());
    RemoteState r{};
    r.online = true;
    r.switch_state = 1;
    auto tick = [&](bool press, bool inhibit = false, unsigned age = 0) {
        now_ms += 2;
        r.last_rx_ms = now_ms - age;
        r.trigger = press;
        const unsigned before = frames;
        roll::tick(r, .002f, inhibit);
        assert(frames - before <= 1);
        const auto s = roll::status();
        assert(s.online_mask == online);
        assert((s.active_mask & online) == s.active_mask);
        assert(s.running == (s.active_mask != 0));
        assert(speed[0] == ((s.active_mask & 1) ? roll::kLeftSign * roll::rotorRadS(s.target_rpm) : 0.f));
        assert(speed[1] == ((s.active_mask & 2) ? roll::kRightSign * roll::rotorRadS(s.target_rpm) : 0.f));
        assert(s.running == (s.target_rpm > 0));
        return s.running;
    };
    auto start = [&] { assert(!tick(false)); assert(tick(true)); };
    assert(!tick(false) && !frames);
    online = 3;
    assert(!tick(true));
    start();
    const auto before = frames;
    for (int i = 0; i < 510; ++i) assert(tick(true));
    assert(frames == before + 510 && roll::status().target_rpm == roll::kTargetRotorRpm);
    assert(tick(false) && !tick(true) && !tick(true));
    start();
    r.wheel = .38f;
    assert(tick(false));
    r.wheel = -.41f;
    assert(!tick(true));
    r.wheel = 0;
    assert(!tick(true));
    for (unsigned mode : {0u, 2u}) {
        start();
        r.switch_state = mode;
        assert(!tick(false) && !tick(true));
        r.switch_state = 1;
        assert(!tick(true));
    }
    start();
    assert(!tick(true, true) && !tick(true));
    start();
    assert(!tick(true, false, 101) && !tick(true));
    start();
    r.online = false;
    assert(!tick(false));
    r.online = true;
    assert(!tick(true));
    start();
    online = 1;
    const auto prior = frames;
    assert(!tick(true) && frames == prior + 1);
    online = 3;
    assert(!tick(true));
    start();
    feedback[0].temperature_c = 71;
    assert(!tick(true));
    feedback[0] = {};
    start();
    feedback[1].error = C620Error::Fault;
    assert(!tick(false));
    feedback[1] = {};
    start();
    regs.TXBRP = 1;
    assert(!tick(true) && !regs.TXBRP);
    start();
    tx_ok = false;
    assert(!tick(false));
    tx_ok = true;
    start();
    regs.PSR = FDCAN_PSR_BO;
    regs.CCCR = FDCAN_CCCR_INIT;
    assert(!tick(true) && !regs.CCCR && guard);
    regs.PSR = 0;
    assert(!tick(false));
    guard = 0;
    assert(!tick(true));
    now_ms = UINT32_MAX - 3;
    start();
    assert(tick(true));
    // 双轮运行中掉线先停机。重新按下时只驱动在线轮。
    for (unsigned mask : {1u, 2u})
    {
        online = mask;
        assert(!tick(false) && !tick(true));
        assert(!roll::status().ready && speed[0] == 0.f && speed[1] == 0.f);
        const auto slot = mask - 1;
        feedback[1 - slot].temperature_c = 80;
        start();
        for (int i = 0; i < 510; ++i) assert(tick(true));
        assert(roll::status().active_mask == mask && roll::status().target_rpm == roll::kTargetRotorRpm);
        assert(tick(false) && !tick(true));
        start();
        feedback[slot].temperature_c = 71;
        assert(!tick(true));
        feedback[slot] = {};
        feedback[1 - slot] = {};
        assert(!tick(true));
        start();
        assert(!tick(true, true));
        start();
        assert(!tick(true, false, 101));
        start();
        online = 3;
        assert(tick(true) && tick(false) && roll::status().active_mask == mask);
        assert(!tick(true));
        start();
        assert(roll::status().active_mask == 3);
    }
    online = 0;
    assert(!tick(false) && !tick(true));
    online = 1;
    assert(!tick(true));
    start();
    roll::tick({}, .002f, true);
    assert(!roll::status().running && speed[0] == 0.f && speed[1] == 0.f);

    static_assert(roll::kBrakeMaxA == 4.f && roll::kBrakeTimeoutMs == 1200);
    auto braking = [&](unsigned mask) {
        online = mask;
        feedback[0].rotor_rpm = -6000;
        feedback[1].rotor_rpm = 6000;
        start();
        assert(tick(false) && !tick(true));
        assert(roll::status().brake_mask == mask && !roll::status().ready);
        assert(current[0] == ((mask & 1) ? roll::kBrakeMaxA : 0.f));
        assert(current[1] == ((mask & 2) ? -roll::kBrakeMaxA : 0.f));
    };
    auto released = [&] {
        assert(!roll::status().brake_mask && !roll::status().running);
        assert(current[0] == 0 && current[1] == 0);
    };
    braking(3);
    feedback[0].rotor_rpm = -1200;
    feedback[1].rotor_rpm = 1200;
    assert(!tick(true) && current[0] > 3.14f && current[0] < 3.15f && current[1] == -current[0]);
    feedback[0].rotor_rpm = -25;
    feedback[1].rotor_rpm = 200;
    assert(!tick(false) && current[0] == 0 && current[1] > -2.f && current[1] < 0);
    assert(!tick(true) && roll::status().brake_mask == 2);
    feedback[1].rotor_rpm = -40;
    assert(!tick(true));
    released();
    braking(1);
    age_ms[0] = 11;
    assert(!tick(false));
    released();
    age_ms[0] = 0;
    now_ms = UINT32_MAX - 100;
    braking(2);
    for (unsigned i = 2; i < roll::kBrakeTimeoutMs; i += 2)
        assert(!tick(true) && current[1] == -roll::kBrakeMaxA);
    assert(!tick(true));
    released();
    braking(3);
    assert(!tick(true, true));
    released();
    braking(3);
    assert(!tick(true, false, 101));
    released();
    braking(3);
    online = 1;
    assert(!tick(false));
    released();
    braking(1);
    tx_ok = false;
    assert(!tick(false));
    released();
}
