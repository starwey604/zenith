#pragma once

#include "island_settings.hpp"

namespace island
{
    // 此状态由底盘任务独占，按键输入采用上升沿。
    struct RemoteMode
    {
        bool selected{};
        control::Request request{};

        // 需要屏蔽常规拨轮和扳机模式选择时返回 true。
        bool update(bool drive, bool normal, bool left, bool right, bool trigger,
                    float ly, motion::Phase phase, float speed_max, bool available = true)
        {
            using motion::Phase;
            using motion::Event;
            request = {};
            if (!drive || !normal || !available)
            {
                selected = false;
                return false;
            }
            const bool busy = phase == Phase::Extending || phase == Phase::Supporting ||
                              phase == Phase::Retracting;
            if (!selected)
            {
                if (!left) return false;
                if (right || ly != 0.f) return true;
                selected = phase != Phase::Fault;
                request.event = phase == Phase::Fault ? Event::Reset : Event::Prepare;
            }
            else if ((left || right) && !busy)
            {
                selected = false;
                request.event = Event::Stop;
                return true;
            }
            else if (phase == Phase::Fault || phase == Phase::Disabled)
            {
                // 准备条件未满足或发生故障后，不能因摇杆仍有偏移而直接启动。
                return true;
            }
            else if (phase == Phase::Ready)
                request.event = Event::Track;
            else if (trigger && !left && !right)
            {
                if (phase == Phase::Tracking) request.event = Event::Extend;
                if (phase == Phase::Supporting || phase == Phase::Extending)
                    request.event = Event::Retract;
            }
            request.remote_ok = true;
            request.authorized = true;
            request.manual = true;
            const float speed = std::clamp(ly,-1.f,1.f) * speed_max;
            request.speeds = {speed,speed};
            return true;
        }
    };
}
