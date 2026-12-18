// SPDX-License-Identifier: Apache-2.0
// Test-only Citro2D adapter. Preserve primitive order, target, color, alignment
// and 1/16-pixel geometry. No emulator, GPU or installed ROMs are required.
#pragma once
#include "3ds.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <string_view>

constexpr int C3D_DEFAULT_CMDBUF_SIZE = 0, C3D_FRAME_SYNCDRAW = 0;
constexpr u32 C2D_AlignLeft = 0, C2D_AlignCenter = 8, C2D_AlignRight = 4, C2D_WithColor = 2;
struct C3D_Tex {};
struct Tex3DS_SubTexture { float width, height; };
struct C2D_Image { Tex3DS_SubTexture* subtex; };
struct C2D_ImageTint {};
struct C2D_Text { std::string text; };
using C2D_Font = void*;
using C2D_TextBuf = void*;
struct C3D_RenderTarget { std::string name; int width; u32 color{}; };

namespace capture {
inline C3D_RenderTarget top{"top",400}, right{"right",400}, bottom{"bottom",320};
inline C3D_RenderTarget* current = nullptr;
inline int coord(float x) {
    if (!std::isfinite(x) || std::abs(x) > 32768) throw std::runtime_error("invalid coordinate");
    return static_cast<int>(std::round(x * 16));
}
// Approximate a 30 px line using the same advances during fitting and display.
// Each non-ASCII code point gets a single advance, regardless of UTF-8 length.
inline int advance(const std::string& text) {
    int w = 0;
    for (unsigned char c : text) {
        if ((c & 0xC0) == 0x80) continue;
        if (std::string_view("ilI.,!':| ").find(c) != std::string_view::npos) w += 7;
        else if (std::string_view("MWmw@").find(c) != std::string_view::npos) w += 22;
        else w += c >= 0xe3 ? 26 : (c >= 'A' && c <= 'Z') ? 17 : 14;
    }
    return w;
}
// Citro2D stores least-significant red. Emit SVG channel order.
inline u32 rgba(u32 c) {
    return (c << 24) | ((c & 0xFF00) << 8) | ((c >> 8) & 0xFF00) | (c >> 24);
}
inline void draw(const char* type, std::initializer_list<float> coords,
                 std::initializer_list<u32> colors, const std::string& text = {}) {
    if (!current) throw std::runtime_error("draw outside target");
    std::printf("%s", type);
    for (float v : coords) std::printf(" %d", coord(v));
    for (u32 c : colors) std::printf(" %08x", rgba(c));
    if (!text.empty()) {
        if (text.find_first_of("\r\n\t") != std::string::npos) throw std::runtime_error("multiline label");
        std::printf("\t%s", text.c_str());
    }
    std::putchar('\n');
}
}
inline bool C3D_Init(int) { return true; }
inline void C3D_Fini() {}
inline void C3D_FrameBegin(int) { capture::current = nullptr; }
inline void C3D_FrameEnd(int) { capture::current = nullptr; }
inline bool C2D_Init(int) { return true; }
inline void C2D_Fini() {}
inline void C2D_Prepare() {}
inline C3D_RenderTarget* C2D_CreateScreenTarget(int screen, int eye) {
    if (screen == GFX_BOTTOM) return &capture::bottom;
    return eye == GFX_LEFT ? &capture::top : &capture::right;
}
constexpr u32 C2D_Color32(u8 r,u8 g,u8 b,u8 a) {
    return r|(u32(g)<<8)|(u32(b)<<16)|(u32(a)<<24);
}
inline void C2D_TargetClear(C3D_RenderTarget* t,u32 c) { t->color = c; }
inline void C2D_SceneBegin(C3D_RenderTarget* t) {
    capture::current = t;
    std::printf("screen %s %d %08x\n", t->name.c_str(), t->width, capture::rgba(t->color));
}
inline C2D_TextBuf C2D_TextBufNew(int) { return &capture::bottom; }
inline void C2D_TextBufDelete(C2D_TextBuf) {}
inline void C2D_TextBufClear(C2D_TextBuf) {}
inline C2D_Font C2D_FontLoadSystem(int) { return &capture::top; }
inline void C2D_FontFree(C2D_Font) {}
inline const char* C2D_TextFontParse(C2D_Text* t,C2D_Font,C2D_TextBuf,const char* s) {
    t->text = s;
    return s + t->text.size();
}
inline void C2D_TextOptimize(C2D_Text*) {}
inline void C2D_TextGetDimensions(C2D_Text* t,float sx,float sy,float* w,float* h) {
    *w = sx * capture::advance(t->text);
    *h = sy * 30;
}
inline void C2D_DrawText(C2D_Text* t,u32 flags,float x,float y,float,float sx,float sy,u32 c) {
    float w,h;
    C2D_TextGetDimensions(t,sx,sy,&w,&h);
    if (flags & C2D_AlignCenter) x -= w/2;
    if (flags & C2D_AlignRight) x -= w;
    capture::draw("text",{x,y,w,h},{c},t->text);
}
inline void C2D_DrawRectSolid(float x,float y,float,float w,float h,u32 c) {
    capture::draw("rect",{x,y,w,h},{c});
}
inline void C2D_DrawRectangle(float x,float y,float,float w,float h,u32 a,u32 b,u32 c,u32 d) {
    if (a != b || c != d) throw std::runtime_error("unexpected horizontal gradient");
    capture::draw("gradient",{x,y,w,h},{a,c});
}
inline void C2D_DrawTriangle(float x,float y,u32 a,float u,float v,u32 b,float p,float q,u32 c,float) {
    capture::draw("triangle",{x,y,u,v,p,q},{a,b,c});
}
inline void C2D_DrawLine(float x,float y,u32 a,float u,float v,u32 b,float width,float) {
    if (a != b) throw std::runtime_error("unexpected line gradient");
    capture::draw("line",{x,y,u,v,width},{a});
}
inline void C2D_DrawEllipseSolid(float x,float y,float,float w,float h,u32 c) {
    capture::draw("ellipse",{x+w/2,y+h/2,w/2,h/2},{c});
}
inline void C2D_DrawCircleSolid(float x,float y,float,float r,u32 c) {
    capture::draw("ellipse",{x,y,r,r},{c});
}
inline void C2D_PlainImageTint(C2D_ImageTint*,u32,float) {}
inline bool C2D_DrawImageAt(C2D_Image,float,float,float,const C2D_ImageTint*,float,float) {
    throw std::runtime_error("fixture requires a GPU texture");
}
