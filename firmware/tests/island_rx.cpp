#include "island_motor_def.hpp"

#include <cstdio>
#include <cstdlib>
#include <limits>

using namespace island_def;
using motor::DmMode;

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); std::abort(); } } while (0)

int main()
{
    // Only this fixture uses synthetic IDs and scales.
    auto table = kMotors;
    for (std::size_t i = 0; i < table.size(); ++i)
    {
        auto& c = table[i];
        CHECK(c.can_id == 5 + i);
        CHECK(c.model == (i < 2 ? Model::DM4310 : Model::DM_J6248P_2EC));
        c = {c.model, c.can_id};
        CHECK(validate(table, i) == Result::Pending);
        c.master_id = 0x40 + i;
        c.mode = DmMode::MIT;
        c.bitrate = kBusBitrate;
        c.watchdog_ms = 100;
        c.feedback = Feedback::Periodic;
        c.p_max = 1;
        c.v_max = 2;
        c.t_max = 3;
        CHECK(validate(table, i) == Result::Pending);
        c.classic_status_verified = true;
        CHECK(validate(table, i) == Result::Listening);
    }
    const auto good = table;
    for (unsigned i = 0; i < 4; ++i)
    {
        table[0].mode = static_cast<DmMode>(i + 1);
        CHECK(commandId(table[0]) == 5 + 0x100 * i);
        table[1].master_id = commandId(table[0]);
        CHECK(validate(table, 0) == Result::Conflict);
        CHECK(validate(table, 1) == Result::Conflict);
        table = good;
    }
    for (const auto id : {1, 5, 8, 0x41, 0x100, 0x1FF, 0x200, 0x201, 0x204, 0x7FF, 0x800})
    {
        table[0].master_id = id;
        CHECK(validate(table, 0) == Result::Conflict);
    }
    table = good;
    table[0].master_id.reset();
    CHECK(validate(table, 0) == Result::Pending);
    table[0].master_id = 0;
    CHECK(validate(table, 0) == Result::Listening);
    table[0].bitrate = 500000;
    CHECK(validate(table, 0) == Result::BadConfig);
    table = good;
    table[1].direction = 0;
    CHECK(validate(table, 1) == Result::BadConfig);
    table = good;
    table[1].mode = DmMode::Unknown;
    CHECK(validate(table, 1) == Result::Pending);
    table = good;
    table[2].watchdog_ms.reset();
    CHECK(validate(table, 2) == Result::Pending);
    table = good;
    table[2].t_max = 0;
    CHECK(validate(table, 2) == Result::Pending);
    table[2].t_max = std::numeric_limits<float>::quiet_NaN();
    CHECK(validate(table, 2) == Result::BadConfig);
    table = good;
    table[2].can_id = 8;
    CHECK(validate(table, 2) == Result::Conflict && validate(table, 3) == Result::Conflict);

    constexpr std::uint8_t bytes[]{0xB7, 0x12, 0x34, 0xAB, 0xCD, 0xEF, 41, 53};
    const auto s = motor::unpackDmFeedback(bytes);
    CHECK(s.node == 7 && s.status == 0xB && s.mos_c == 41 && s.rotor_c == 53);
    CHECK(s.position == 0x1234 && s.velocity == 0xABC && s.torque == 0xDEF);
    CHECK(motor::dmFromRaw(0, 16, -1, 1) == -1);
    CHECK(motor::dmFromRaw(4095, 12, -3, 3) == 3);
    std::puts("PASS island configuration, conflicts, mode IDs, status, temperatures and mapping");
}
