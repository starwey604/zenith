#include "island_sim.hpp"
#include <cstdlib>
#include <cstring>
#include <limits>

using namespace island_sim;
using motor::DmStatus;

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); std::abort(); } } while (0)

// Synthetic fixture only. No values are imported by the firmware.
constexpr Calibration fixture{2, 10, 1, 0.1f, 0, 1, 0.01f, 0.2f, 100, 180, 40, 12};

static Input healthy()
{
    Input in{};
    in.remote_ok = true;
    in.online = in.enabled = 0xF;
    return in;
}

static void diagnosticTests()
{
    auto c = island_def::kMotors[0];
    const auto read = [&](DmStatus s, unsigned age, bool updated = true) {
        return island::assess(c, false, updated, age, s, 60, 70);
    };
    CHECK(!read(DmStatus::Enabled, 0, false).online);
    CHECK(!read(DmStatus::Enabled, island_def::kOfflineTimeoutMs).online);
    CHECK(read(DmStatus::Enabled, island_def::kOfflineTimeoutMs - 1).online);
    CHECK(!read(DmStatus::Disabled, 0).fault());
    CHECK(!read(DmStatus::Enabled, 0).fault());
    CHECK(read(DmStatus::OverCurrent, 0).drive_fault);
    CHECK(read(DmStatus::MosOverTemp, 0).mos_hot);
    CHECK(read(DmStatus::CoilOverTemp, 0).rotor_hot);
    CHECK(read(static_cast<DmStatus>(15), 0).drive_fault);
    c.mos_limit_c = 60;
    c.rotor_limit_c = 71;
    auto h = read(DmStatus::Enabled, 0);
    CHECK(h.fault() && h.mos_hot && !h.rotor_hot);
    c.rotor_limit_c = 70;
    CHECK(read(DmStatus::Enabled, 0).rotor_hot);
    CHECK(!read(DmStatus::Overload, 151).fault());
}

static void cycleTests()
{
    Model model(fixture);
    auto in = healthy();
    in.event = Event::Prepare;
    CHECK(model.step(0, in).phase == Phase::Ready);
    in.event = Event::None;
    for (unsigned t = 2; t <= 20; t += 2) CHECK(model.step(t, in).phase == Phase::Ready);
    in.event = Event::Track;
    in.requested = {20,-20};
    unsigned counts[4]{};
    Pair previous{};
    for (unsigned i = 1; i <= 500; ++i)
    {
        const unsigned now = 20 + 2 * i;
        const auto p = model.step(now, in);
        CHECK(p.phase == Phase::Tracking && p.due == (i % 2 ? 3u : 12u));
        CHECK(model.step(now, in).due == 0);
        for (unsigned j = 0; j < 4; ++j) counts[j] += (p.due >> j) & 1U;
        CHECK(std::abs(p.tracks[0] - previous[0]) <= 0.04001f);
        CHECK(p.tracks[0] == -p.tracks[1]);
        previous = in.speed = p.tracks;
        in.event = Event::None;
    }
    for (auto n : counts) CHECK(n == 250);
    CHECK(previous[0] == fixture.speed_max);
    CHECK(smooth(0) == 0 && smooth(0.5f) == 0.5f && smooth(1) == 1);
    in.requested = {};
    unsigned t = 1020;
    for (unsigned i = 0; i < 110; ++i) in.speed = model.step(t += 2, in).tracks;
    for (auto event : {Event::Extend, Event::Retract})
    {
        in.event = event;
        const auto finished = event == Event::Extend ? Phase::Supporting : Phase::Disabled;
        for (unsigned i = 0; i < 70; ++i)
        {
            auto p = model.step(t += 2, in);
            CHECK(p.fault == Fault::None);
            if (p.phase == finished)
            {
                CHECK(display(p, in).active == (finished == Phase::Supporting));
                break;
            }
            CHECK(i < 69);
            CHECK(p.legs[0] == p.legs[1] && p.legs[0] >= 0 && p.legs[0] <= 1);
            CHECK(event == Event::Extend ? p.legs[0] >= in.angle[0] : p.legs[0] <= in.angle[0]);
            in.angle = p.legs;
            in.event = Event::None;
        }
    }
}

static void faultTests()
{
    auto in = healthy();
    in.event = Event::Prepare;
    CHECK(Model{}.step(0, in).fault == Fault::Calibration);
    CHECK(!display({}, in).active);
    const auto trip = [](Input bad, Fault expected, unsigned time = 4) {
        Model model(fixture);
        auto ok = healthy();
        ok.event = Event::Prepare;
        model.step(0, ok);
        ok.event = Event::Track;
        model.step(2, ok);
        auto p = model.step(time, bad);
        CHECK(p.phase == Phase::Fault && p.fault == expected && !p.due);
        CHECK(!display(p, bad).active);
        CHECK(std::strstr(render(display(p, bad)).data(), "SIM FAULT"));
        CHECK(model.step(time + 2, ok).phase == Phase::Fault);
        ok.event = Event::Reset;
        CHECK(model.step(time + 4, ok).phase == Phase::Disabled);
        ok.event = Event::Track;
        CHECK(model.step(time + 6, ok).phase == Phase::Disabled);
    };
    in = healthy(); in.online = 0xB; trip(in, Fault::Feedback);
    in = healthy(); in.enabled = 0xE; trip(in, Fault::Feedback);
    in = healthy(); in.faults = 2; trip(in, Fault::Feedback);
    in = healthy(); in.emergency = true; trip(in, Fault::Emergency);
    in = healthy(); in.spinning = true; trip(in, Fault::Spin);
    in = healthy(); in.remote_ok = false; trip(in, Fault::Remote);
    in = healthy(); in.angle[0] = 1.1f; trip(in, Fault::Limit);
    in = healthy(); in.angle[0] = 0.25f; trip(in, Fault::Skew);
    in = healthy(); in.requested[1] = std::numeric_limits<float>::quiet_NaN(); trip(in, Fault::Invalid);
    trip(healthy(), Fault::Timing, 20);

    for (auto fault : {Fault::Stall, Fault::Timeout})
    {
        Model model(fixture);
        in = healthy();
        in.event = Event::Prepare;
        model.step(0, in);
        in.event = Event::Track;
        model.step(2, in);
        if (fault == Fault::Stall) in.requested[0] = 2;
        else in.event = Event::Extend;
        Preview p;
        for (unsigned t = 4; t < 220; t += 2)
        {
            p = model.step(t, in);
            in.event = Event::None;
            if (fault == Fault::Timeout) CHECK(p.legs[0] <= fixture.skew_max);
        }
        CHECK(p.fault == fault && p.due == 0);
    }
}

int main()
{
    diagnosticTests();
    cycleTests();
    faultTests();
    std::puts("PASS IS2 diagnostics, IS3 ramps, IS4 motion, IS5 interlocks, IS6 preview and 250 Hz schedule");
}
