#pragma once
#include <cstdlib>
inline void osDelay(unsigned) { std::abort(); }
