#include "CustomControllerCodec.hpp"
#include "HermiteInterpolator.hpp"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>

using algo::CustomControllerCodec;
using algo::HermiteConfig;
using algo::HermiteInterpolator;
using algo::HermiteOrder;

namespace
{
    int g_failures = 0;

    void check(const bool cond, const char* msg, const int line)
    {
        if (!cond)
        {
            std::fprintf(stderr, "[FAIL] line %d: %s\n", line, msg);
            ++g_failures;
        }
    }

#define CHECK(expr) check((expr), #expr, __LINE__)

    void testCodec()
    {
        const std::array<float, 6> q_min{-2.4f, 0.0f, 0.0f, -6.28f, 0.0f, -2.14f};
        const std::array<float, 6> q_max{2.4f, 2.25f, 3.2f, 6.28f, 3.14f, 2.14f};

        CustomControllerCodec::Frame tx{};
        tx.seq = 42U;
        tx.flags = CustomControllerCodec::kFlagEnable | CustomControllerCodec::kFlagGripperClose;
        tx.gripper_norm = 0.75f;
        tx.q_target = {0.5f, 1.2f, 2.1f, -0.8f, 1.57f, -1.0f};

        const auto raw = CustomControllerCodec::encode(tx);
        CustomControllerCodec::Frame rx{};
        CHECK(CustomControllerCodec::decode(raw, q_min, q_max, rx) == CustomControllerCodec::DecodeStatus::Ok);
        CHECK(rx.seq == 42U);
        CHECK(rx.enableRequested());
        CHECK(!rx.dragOnlyRequested());
        CHECK(rx.gripperCloseRequested());
        CHECK(!rx.estopRequested());
        CHECK(rx.clamped_mask == 0U);
        CHECK(std::fabs(rx.gripper_norm - 0.75f) < 0.01f);
        for (size_t i = 0; i < 6; ++i)
        {
            CHECK(std::fabs(rx.q_target[i] - tx.q_target[i]) < 1e-6f);
        }

        // Bad magic
        auto bad_magic = raw;
        bad_magic[0] = 0x5AU;
        CHECK(CustomControllerCodec::decode(bad_magic, q_min, q_max, rx) == CustomControllerCodec::DecodeStatus::BadMagic);

        // Bad version
        auto bad_ver = raw;
        bad_ver[1] = static_cast<uint8_t>((bad_ver[1] & 0xF0U) | 0x02U);
        CHECK(CustomControllerCodec::decode(bad_ver, q_min, q_max, rx) == CustomControllerCodec::DecodeStatus::BadVersion);

        // Bad CRC
        auto bad_crc = raw;
        bad_crc[10] ^= 0x01U;
        CHECK(CustomControllerCodec::decode(bad_crc, q_min, q_max, rx) == CustomControllerCodec::DecodeStatus::BadCrc);

        // NaN target rejected
        auto tx_nan = tx;
        tx_nan.q_target[2] = std::numeric_limits<float>::quiet_NaN();
        const auto raw_nan = CustomControllerCodec::encode(tx_nan);
        CHECK(CustomControllerCodec::decode(raw_nan, q_min, q_max, rx) == CustomControllerCodec::DecodeStatus::NonFiniteTarget);

        // Inf target rejected
        auto tx_inf = tx;
        tx_inf.q_target[4] = std::numeric_limits<float>::infinity();
        const auto raw_inf = CustomControllerCodec::encode(tx_inf);
        CHECK(CustomControllerCodec::decode(raw_inf, q_min, q_max, rx) == CustomControllerCodec::DecodeStatus::NonFiniteTarget);

        // Soft-limit clamping
        auto tx_clip = tx;
        tx_clip.q_target[0] = 5.0f;
        tx_clip.q_target[1] = -1.0f;
        const auto raw_clip = CustomControllerCodec::encode(tx_clip);
        CHECK(CustomControllerCodec::decode(raw_clip, q_min, q_max, rx) == CustomControllerCodec::DecodeStatus::Ok);
        CHECK(rx.clamped_mask == 0x03U);
        CHECK(std::fabs(rx.q_target[0] - 2.4f) < 1e-6f);
        CHECK(std::fabs(rx.q_target[1] - 0.0f) < 1e-6f);

        std::printf("[PASS] CustomControllerCodec unit tests\n");
    }

    void testResetNoJump(const HermiteOrder order)
    {
        auto cfg = HermiteConfig<6>::defaults();
        cfg.order = order;
        HermiteInterpolator<6> interp(cfg);

        const std::array<float, 6> q0{0.8f, -0.4f, 1.2f, -1.0f, 0.3f, -0.9f};
        const std::array<float, 6> dq0{0.1f, -0.2f, 0.0f, 0.15f, -0.05f, 0.0f};
        interp.reset(q0, dq0);

        const auto s0 = interp.sample(0.004f);
        for (size_t i = 0; i < 6; ++i)
        {
            CHECK(std::fabs(s0.q_ref[i] - q0[i]) < 1e-5f);
            CHECK(std::fabs(s0.dq_ref[i] - dq0[i]) < 1e-5f);
        }

        // First target far away: first 4 ms step must not jump discontinuously.
        const std::array<float, 6> q_far{-1.2f, 1.5f, -0.8f, 1.4f, -1.1f, 1.0f};
        CHECK(interp.pushTarget(q_far, 1.0f / 30.0f));
        const auto s1 = interp.sample(0.004f);
        for (size_t i = 0; i < 6; ++i)
        {
            CHECK(std::isfinite(s1.q_ref[i]) && std::isfinite(s1.dq_ref[i]) && std::isfinite(s1.ddq_ref[i]));
            CHECK(std::fabs(s1.q_ref[i] - q0[i]) < 0.02f);
        }
    }

    void testStepBoundsAndConvergence(const HermiteOrder order)
    {
        auto cfg = HermiteConfig<1>::defaults();
        cfg.order = order;
        cfg.q_min = {-2.0f};
        cfg.q_max = {2.0f};
        cfg.v_max = {2.5f};
        cfg.a_max = {8.0f};
        HermiteInterpolator<1> interp(cfg);
        interp.reset({0.0f}, {0.0f});

        CHECK(interp.pushTarget({1.5f}, 1.0f / 30.0f));
        float max_v = 0.0f;
        float max_a = 0.0f;
        HermiteInterpolator<1>::Sample last{};
        for (int k = 0; k < 400; ++k)
        {
            if (k > 0 && k % 8 == 0)
            {
                CHECK(interp.pushTarget({1.5f}, 8 * 0.004f));
            }
            last = interp.sample(0.004f);
            CHECK(std::isfinite(last.q_ref[0]));
            CHECK(last.q_ref[0] >= cfg.q_min[0] - 1e-5f && last.q_ref[0] <= cfg.q_max[0] + 1e-5f);
            max_v = std::max(max_v, std::fabs(last.dq_ref[0]));
            max_a = std::max(max_a, std::fabs(last.ddq_ref[0]));
        }
        CHECK(max_v <= cfg.v_max[0] + 1e-3f);
        CHECK(max_a <= cfg.a_max[0] + 1e-3f);
        CHECK(std::fabs(last.q_ref[0] - 1.5f) < 1e-2f);
        CHECK(std::fabs(last.dq_ref[0]) < 1e-2f);
    }

    void testSineContinuityAndPacketLoss(const HermiteOrder order)
    {
        auto cfg = HermiteConfig<1>::defaults();
        cfg.order = order;
        cfg.q_min = {-1.5f};
        cfg.q_max = {1.5f};
        cfg.v_max = {4.0f};
        cfg.a_max = {15.0f};
        cfg.packet_timeout_s = 0.25f;
        HermiteInterpolator<1> interp(cfg);
        interp.reset({0.0f}, {0.0f});

        const float dt = 0.004f;
        float prev_q = 0.0f;
        float prev_dq = 0.0f;
        float prev_ddq = 0.0f;
        float max_dq_jump_at_push = 0.0f;
        float max_ddq_jump_at_push = 0.0f;
        bool just_pushed = false;

        // 1.5 s of 30 Hz sine (0.6 Hz, 1.0 rad amp) with jittered packet intervals.
        float next_pkt_t = 0.0f;
        int pkt_idx = 0;
        for (int step = 0; step < 375; ++step)
        {
            const float t = step * dt;
            if (t >= next_pkt_t)
            {
                const float jitter = ((pkt_idx % 3) - 1) * 0.004f; // -4, 0, +4 ms jitter
                const float dt_pkt = (1.0f / 30.0f) + jitter;
                const float q_des = 1.0f * std::sin(2.0f * 3.14159265f * 0.6f * t);
                CHECK(interp.pushTarget({q_des}, dt_pkt));
                next_pkt_t = t + dt_pkt;
                ++pkt_idx;
                just_pushed = true;
            }
            const auto s = interp.sample(dt);
            CHECK(std::isfinite(s.q_ref[0]) && std::isfinite(s.dq_ref[0]) && std::isfinite(s.ddq_ref[0]));
            CHECK(s.q_ref[0] >= cfg.q_min[0] && s.q_ref[0] <= cfg.q_max[0]);
            if (just_pushed && step > 10)
            {
                max_dq_jump_at_push = std::max(max_dq_jump_at_push, std::fabs(s.dq_ref[0] - prev_dq));
                max_ddq_jump_at_push = std::max(max_ddq_jump_at_push, std::fabs(s.ddq_ref[0] - prev_ddq));
                just_pushed = false;
            }
            prev_q = s.q_ref[0];
            prev_dq = s.dq_ref[0];
            prev_ddq = s.ddq_ref[0];
        }

        // Velocity must remain smooth across segment boundaries for both Cubic & Quintic.
        CHECK(max_dq_jump_at_push < 0.25f);
        if (order == HermiteOrder::Quintic)
        {
            // Quintic C2 keeps acceleration continuous across boundaries.
            CHECK(max_ddq_jump_at_push < 4.5f);
        }

        // Sudden packet loss: stop feeding targets for 0.4 s (100 cycles).
        // Must smoothly decelerate to 0, never extrapolate out of limits, and assert timed_out.
        bool saw_decel = false;
        bool saw_timeout = false;
        HermiteInterpolator<1>::Sample end_s{};
        for (int k = 0; k < 100; ++k)
        {
            end_s = interp.sample(dt);
            CHECK(std::isfinite(end_s.q_ref[0]));
            CHECK(end_s.q_ref[0] >= cfg.q_min[0] && end_s.q_ref[0] <= cfg.q_max[0]);
            if (end_s.decelerating) saw_decel = true;
            if (end_s.timed_out) saw_timeout = true;
        }
        CHECK(saw_decel);
        CHECK(saw_timeout);
        CHECK(std::fabs(end_s.dq_ref[0]) < 1e-4f);
        CHECK(std::fabs(end_s.q_ref[0] - prev_q) < 0.5f); // Stopped smoothly near drop point, no runaway.

        std::printf("[PASS] Hermite(order=%u) continuity & packet-loss tests (max_dq_step=%.4f, max_ddq_step=%.4f)\n",
                    static_cast<unsigned>(order), max_dq_jump_at_push, max_ddq_jump_at_push);
    }

    int dumpSimulationCsv(const char* out_path)
    {
        FILE* fp = std::fopen(out_path, "w");
        if (!fp)
        {
            std::fprintf(stderr, "Failed to open %s\n", out_path);
            return 1;
        }
        std::fprintf(fp, "t,raw_q,cubic_q,cubic_dq,cubic_ddq,quintic_q,quintic_dq,quintic_ddq,pkt_event,lost_flag\n");

        auto cfg_c = HermiteConfig<1>::defaults();
        cfg_c.order = HermiteOrder::Cubic;
        cfg_c.q_min = {-2.0f};
        cfg_c.q_max = {2.0f};
        cfg_c.v_max = {4.0f};
        cfg_c.a_max = {18.0f};
        cfg_c.packet_timeout_s = 0.25f;

        auto cfg_q = cfg_c;
        cfg_q.order = HermiteOrder::Quintic;

        HermiteInterpolator<1> cubic(cfg_c);
        HermiteInterpolator<1> quintic(cfg_q);
        cubic.reset({0.0f}, {0.0f});
        quintic.reset({0.0f}, {0.0f});

        const float dt = 0.004f; // 250 Hz
        float raw_q = 0.0f;
        float next_pkt_t = 0.0f;
        int pkt_idx = 0;

        // 0.0..1.2 s: 30 Hz sine (0.7 Hz, 0.9 rad) with jitter
        // 1.2..2.2 s: 30 Hz step to -0.8 rad
        // 2.2..3.2 s: 30 Hz sine resumes, then SUDDEN PACKET LOSS at t = 2.65 s!
        for (int step = 0; step <= 850; ++step)
        {
            const float t = step * dt;
            int pkt_event = 0;
            const int lost_flag = (t >= 2.65f) ? 1 : 0;

            if (!lost_flag && t >= next_pkt_t)
            {
                const float jitter = ((pkt_idx % 5) - 2) * 0.002f; // +/-4 ms jitter
                const float dt_pkt = (1.0f / 30.0f) + jitter;
                if (t < 1.2f)
                {
                    raw_q = 0.9f * std::sin(2.0f * 3.14159265f * 0.7f * t);
                }
                else if (t < 2.2f)
                {
                    raw_q = -0.8f;
                }
                else
                {
                    raw_q = 0.8f * std::sin(2.0f * 3.14159265f * 0.8f * (t - 2.2f));
                }
                cubic.pushTarget({raw_q}, dt_pkt);
                quintic.pushTarget({raw_q}, dt_pkt);
                next_pkt_t = t + dt_pkt;
                ++pkt_idx;
                pkt_event = 1;
            }

            const auto sc = cubic.sample(dt);
            const auto sq = quintic.sample(dt);
            std::fprintf(fp, "%.4f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%d,%d\n",
                         t, raw_q,
                         sc.q_ref[0], sc.dq_ref[0], sc.ddq_ref[0],
                         sq.q_ref[0], sq.dq_ref[0], sq.ddq_ref[0],
                         pkt_event, lost_flag);
        }

        std::fclose(fp);
        return 0;
    }
} // namespace

int main(int argc, char** argv)
{
    if (argc == 3 && std::strcmp(argv[1], "--dump-csv") == 0)
    {
        return dumpSimulationCsv(argv[2]);
    }

    testCodec();
    testResetNoJump(HermiteOrder::Cubic);
    testResetNoJump(HermiteOrder::Quintic);
    testStepBoundsAndConvergence(HermiteOrder::Cubic);
    testStepBoundsAndConvergence(HermiteOrder::Quintic);
    testSineContinuityAndPacketLoss(HermiteOrder::Cubic);
    testSineContinuityAndPacketLoss(HermiteOrder::Quintic);

    if (g_failures == 0)
    {
        std::printf("\nALL A4 OFFLINE C++ UNIT TESTS PASSED!\n");
        return 0;
    }
    std::fprintf(stderr, "\n%d TEST FAILURE(S)\n", g_failures);
    return 1;
}
