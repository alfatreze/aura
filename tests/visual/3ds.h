#pragma once
#include <cstdint>
using u8 = uint8_t;
using u32 = uint32_t;
enum CFG_Region { CFG_REGION_USA };
constexpr int GFX_TOP = 0, GFX_BOTTOM = 1, GFX_LEFT = 0, GFX_RIGHT = 1;
inline int CFGU_SecureInfoGetRegion(u8* out) { *out = CFG_REGION_USA; return 0; }
inline bool R_SUCCEEDED(int result) { return result == 0; }
inline float osGet3DSliderState() { return 0; }
