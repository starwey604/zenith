#pragma once
#include "fdcan.h"
#include <array>
#include <algorithm>
namespace motor {
struct MotorBase {
    inline static void (*receive)(void*,const uint8_t*,uint32_t){};
    inline static std::array<uint8_t,8> tx{};
    inline static unsigned count{};
    static bool registerRxCallback(int*, unsigned id, decltype(receive) callback, void*)
    {
        receive = callback;
        return id == 0x100;
    }
    static bool sendClassicFrame(int*, unsigned id, const uint8_t* bytes, unsigned n)
    {
        if (id!=1 || n!=8) return false;
        std::copy_n(bytes,n,tx.begin());
        ++count;
        return true;
    }
};
}
