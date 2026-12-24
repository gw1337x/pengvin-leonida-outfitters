#pragma once
// ViceHook + UiKit native/script/overlay API bridged to PengVIn ABI v1.8.

#include "windows.h"
#include "types.h"
#include "uikit.h"
#include <cstdint>

typedef void (*KeyboardHandler)(DWORD key, WORD repeats, BYTE scanCode, BOOL isExtended,
                                BOOL isWithAlt, BOOL wasDownBefore, BOOL isUpNow);

extern "C" {
void nativeInit(uint64_t hash);
void nativePush64(uint64_t val);
uint64_t *nativeCall(void);
bool nativeExists(uint64_t hash);
void scriptWait(DWORD ms);
void *getGameBase(void);
uint32_t getGameVersion(void);
uint32_t getHookVersion(void);
void logLine(const char *utf8);
void keyboardHandlerRegister(KeyboardHandler handler);
void keyboardHandlerUnregister(KeyboardHandler handler);
void scriptRegister(HMODULE module, void (*main)(void));
void scriptUnregister(HMODULE module);
void lo_register_script(void (*entry)(void));
}

inline void uiWait(DWORD ms) {
    uiFrame();
    scriptWait(ms);
}
#define WAIT(ms) uiWait(ms)

#define VH_BLOCK_KEYBOARD UI_BLOCK_KEYBOARD
#define VH_BLOCK_PAD_NAV UI_BLOCK_PAD_NAV
#define VH_PAD_LT UI_PAD_LT
#define VH_PAD_RT UI_PAD_RT
typedef UiPadState VhPadState;

inline void blockGameInput(uint32_t what) { uiBlockGameInput(what); }
inline void blockGameKey(int vk) { uiBlockGameKey(vk); }
inline void blockGamePad(uint32_t buttons) { uiBlockGamePad(buttons); }
inline BOOL getPadState(VhPadState *out) { return uiGetPadState(out); }
inline int getPadKind() { return uiGetPadKind(); }

inline void drawRect(float x, float y, float w, float h, uint32_t rgba) { uiDrawRect(x, y, w, h, rgba); }
inline void drawText(const char *utf8, float x, float y, float size, uint32_t rgba, int align) {
    uiDrawText(utf8, x, y, size, rgba, align);
}
inline int createTexture(const char *utf8Path) { return uiCreateTexture(utf8Path); }
inline void drawImage(int texture, float x, float y, float w, float h, float opacity) {
    uiDrawImage(texture, x, y, w, h, opacity);
}
inline void drawRoundRect(float x, float y, float w, float h, float radius, uint32_t rgba) {
    uiDrawRoundRect(x, y, w, h, radius, rgba);
}
inline void drawRoundRectOutline(float x, float y, float w, float h, float radius, float thickness, uint32_t rgba) {
    uiDrawRoundRectOutline(x, y, w, h, radius, thickness, rgba);
}
inline void drawGradient(float x, float y, float w, float h, float radius, uint32_t from, uint32_t to, float angleDegrees) {
    uiDrawGradient(x, y, w, h, radius, from, to, angleDegrees);
}
inline void drawCircle(float cx, float cy, float radius, float thickness, uint32_t rgba) {
    uiDrawCircle(cx, cy, radius, thickness, rgba);
}
inline void drawLine(float x1, float y1, float x2, float y2, float thickness, uint32_t rgba) {
    uiDrawLine(x1, y1, x2, y2, thickness, rgba);
}
inline void drawPolygon(const float *xy, int points, uint32_t rgba) { uiDrawPolygon(xy, points, rgba); }
inline void drawShadow(float x, float y, float w, float h, float radius, float blur, uint32_t rgba) {
    uiDrawShadow(x, y, w, h, radius, blur, rgba);
}
inline void drawImageEx(int texture, float x, float y, float w, float h, float opacity, float radius) {
    uiDrawImageEx(texture, x, y, w, h, opacity, radius);
}
inline void drawTextEx(const char *utf8, float x, float y, float size, uint32_t rgba, int align,
                       const char *font, int weight, int stretch, float maxWidth) {
    uiDrawTextEx(utf8, x, y, size, rgba, align, font, weight, stretch, maxWidth);
}
#define VH_OUTLINE_NO_HOLES UI_OUTLINE_NO_HOLES
inline void drawTextOutline(const char *utf8, float x, float y, float size, float thickness,
                            uint32_t stroke, uint32_t fill, int align, const char *font,
                            int weight, int stretch, int flags) {
    uiDrawTextOutline(utf8, x, y, size, thickness, stroke, fill, align, font, weight, stretch, flags);
}
inline float measureText(const char *utf8, float size, const char *font, int weight, int stretch) {
    return uiMeasureText(utf8, size, font, weight, stretch);
}
inline BOOL loadFont(const char *utf8Path) { return uiLoadFont(utf8Path); }
inline void pushTransform(float rotateDegrees, float skewXDegrees, float cx, float cy) {
    uiPushTransform(rotateDegrees, skewXDegrees, cx, cy);
}
inline void popTransform() { uiPopTransform(); }
inline void pushClip(float x, float y, float w, float h, float radius) { uiPushClip(x, y, w, h, radius); }
inline void popClip() { uiPopClip(); }
inline void getOverlaySize(int *width, int *height) { uiGetOverlaySize(width, height); }
