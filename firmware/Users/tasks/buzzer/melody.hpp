#pragma once

#include <cstdint>
#include <iterator>
#include <span>

namespace melody {
enum class Request : std::uint8_t { None, Stop, BadApple, Low, High, Tori, Boot, Loss };
void request(Request value);
void setRemoteLoss(bool lost);

struct Automatic {
    bool first = true, previous_loss = false;

    Request select(Request manual, bool lost, bool sound, Request current, bool boot_ready = true)
    {
        // 等待期间保留一次开机请求。静音、手动操作和失联提醒仍优先处理。
        if (first && !boot_ready && manual == Request::None && !lost && sound)
            return Request::None;
        const bool boot = first;
        const bool edge = lost && !previous_loss;
        first = false;
        previous_loss = lost;
        if (manual == Request::Stop) return manual;
        if (edge && sound) return Request::Loss;
        if (manual != Request::None) return manual;
        if (current == Request::Loss && (!lost || !sound)) return Request::Stop;
        if (current == Request::Boot && !sound) return Request::Stop;
        return boot && sound ? Request::Boot : Request::None;
    }
};

// 采用十二平均律，MIDI 音高范围为 48（C3）至 95（B6），0 表示休止。
inline constexpr unsigned table[] = {
        131,139,147,156,165,175,185,196,208,220,233,247,
        262,277,294,311,330,349,370,392,415,440,466,494,
        523,554,587,622,659,698,740,784,831,880,932,988,
        1047,1109,1175,1245,1319,1397,1480,1568,1661,1760,1865,1976
};
constexpr unsigned hz(int midi)
{
    return midi >= 48 && midi <= 95 ? table[midi-48] : 0;
}

struct Note { std::uint8_t midi, units; };
// 升 F 小调的单声部短曲，乐句之间以休止符分隔。
inline constexpr Note bad_apple[] = {
    {66,1},{68,1},{69,1},{71,1},{73,2},{78,2},{76,2},{73,2},{78,2},{76,2},
    {73,1},{71,1},{69,1},{68,1},{66,1},{68,1},{69,1},{71,1},{73,2},{71,2},{69,2},{68,2},
    {66,1},{68,1},{69,1},{68,1},{66,2},{64,2},{66,6},{0,2},
    {66,1},{68,1},{69,1},{71,1},{73,2},{78,2},{76,2},{73,2},{78,2},{76,2},
    {73,1},{71,1},{69,1},{68,1},{66,1},{68,1},{69,1},{71,1},{73,2},{71,2},{69,2},{68,2},
    {66,1},{68,1},{69,1},{71,1},{73,2},{76,2},{78,6},{0,2}
};

// 《鸟之诗》开头片段，以十六分音符为时值单位，速度为每分钟 112 拍。
inline constexpr Note tori[] = {
    {71,4},{73,2},{74,2},{81,2},{71,1},{74,3},{78,2},{76,1},{78,12},{0,3},
    {76,2},{78,2},{81,2},{78,2},{73,2},{74,2},{73,4},{73,2},{71,1},{66,12},{0,3},
    {71,4},{73,2},{74,2},{81,2},{74,4},{78,2},{76,1},{78,12},{0,3},
    {76,2},{78,2},{81,2},{78,2},{81,2},{86,2},{85,3},{83,3},{78,10},{0,3}
};

struct Player {
    std::uint32_t start_ms{}, end_units{};
    Request current = Request::None;
    unsigned index{};
    int transpose{};
    bool active{};

    template<class Output>
    void tick(Output& out, std::uint32_t now, Request value, bool alarm)
    {
        if (alarm || value != Request::None)
        {
            if (active) out.stop();
            active = !alarm && value != Request::Stop && value != Request::None;
            current = active ? value : Request::None;
            if (!active) return;
            start_ms = now;
            index = end_units = 0;
            transpose = value == Request::Low ? -12 : value == Request::High ? 12 : 0;
        }
        if (!active) return;
        const bool bird = current == Request::Boot || current == Request::Tori;
        const std::span<const Note> score = bird ? std::span<const Note>(tori) : std::span<const Note>(bad_apple);
        const auto deadline = [&] { return bird ? end_units * 15000U / 112U : end_units * 30000U / 138U; };
        const auto elapsed = now - start_ms;
        // 按绝对时间安排各拍，避免 RTOS 计时取整误差累积。
        while (elapsed >= deadline())
        {
            if (index == score.size())
            {
                active = false;
                current = Request::None;
                out.stop();
                return;
            }
            const auto note = score[index++];
            end_units += note.units;
            const auto end = deadline();
            if (elapsed >= end) continue;
            const auto remaining = end - elapsed;
            const bool repeated = index < score.size() && score[index].midi == note.midi;
            const unsigned gap_ms = bird ? (repeated ? 38U : 12U) : 18U;
            if (!note.midi || remaining <= gap_ms) out.stop();
            else out.startMusicHz(hz(note.midi + transpose), remaining - gap_ms);
        }
    }
};
}
