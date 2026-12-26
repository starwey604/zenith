#pragma once
#include <stdint.h>

namespace motor
{
inline void packMit(uint8_t* data, uint16_t p_val, uint16_t v_val, uint16_t kp_val,
                    uint16_t kd_val, uint16_t t_val)
{
    data[0] = static_cast<uint8_t>(p_val >> 8);
    data[1] = static_cast<uint8_t>(p_val & 0xFF);
    data[2] = static_cast<uint8_t>(v_val >> 4);
    data[3] = static_cast<uint8_t>(((v_val & 0x0F) << 4) | (kp_val >> 8));
    data[4] = static_cast<uint8_t>(kp_val & 0xFF);
    data[5] = static_cast<uint8_t>(kd_val >> 4);
    data[6] = static_cast<uint8_t>(((kd_val & 0x0F) << 4) | (t_val >> 8));
    data[7] = static_cast<uint8_t>(t_val & 0xFF);

}
}
