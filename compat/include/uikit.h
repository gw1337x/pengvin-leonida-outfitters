#pragma once
// Native PengVIn Linux implementation of the Wardrobe Studio UiKit C API (matching shared/uikit.h).

#include "windows.h"
#include <cstdint>

#define UIKIT_NEEDED 0x010100u
#define UIKIT_NEEDED_STRING "1.1.0"

#define UI_OUTLINE_NO_HOLES 1
#define UI_BLOCK_KEYBOARD 1
#define UI_BLOCK_PAD_NAV 2
#define UI_PAD_LT 0x10000
#define UI_PAD_RT 0x20000
#define UI_PAD_LS 0x40000
#define UI_PAD_RS 0x80000

#define UI_MENU_NO_COVER 1
#define UI_MENU_CAMERA 2
#define UI_MENU_CLOSED 0
#define UI_MENU_ACTIVE 1
#define UI_MENU_WAITING 2

typedef struct UiPadState {
    WORD buttons;
    BYTE leftTrigger, rightTrigger;
    SHORT lx, ly, rx, ry;
} UiPadState;

typedef int (*UiKeyDownFn)(int vk);

extern "C" {
uint32_t uiVersion(void);
const char *uiVersionString(void);
void uiFrame(void);

void uiDrawRect(float x, float y, float w, float h, uint32_t rgba);
void uiDrawText(const char *utf8, float x, float y, float size, uint32_t rgba, int align);
void uiDrawRoundRect(float x, float y, float w, float h, float radius, uint32_t rgba);
void uiDrawRoundRectOutline(float x, float y, float w, float h, float radius, float thickness, uint32_t rgba);
void uiDrawGradient(float x, float y, float w, float h, float radius, uint32_t from, uint32_t to, float angleDegrees);
void uiDrawCircle(float cx, float cy, float radius, float thickness, uint32_t rgba);
void uiDrawLine(float x1, float y1, float x2, float y2, float thickness, uint32_t rgba);
void uiDrawPolygon(const float *xy, int points, uint32_t rgba);
void uiDrawShadow(float x, float y, float w, float h, float radius, float blur, uint32_t rgba);
void uiDrawTextEx(const char *utf8, float x, float y, float size, uint32_t rgba, int align,
                  const char *font, int weight, int stretch, float maxWidth);
void uiDrawTextOutline(const char *utf8, float x, float y, float size, float thickness,
                       uint32_t stroke, uint32_t fill, int align, const char *font,
                       int weight, int stretch, int flags);
void uiPushTransform(float rotateDegrees, float skewXDegrees, float cx, float cy);
void uiPopTransform(void);
void uiPushClip(float x, float y, float w, float h, float radius);
void uiPopClip(void);

int uiCreateTexture(const char *utf8Path);
void uiFreeTexture(int texture);
void uiDrawImage(int texture, float x, float y, float w, float h, float opacity);
void uiDrawImageEx(int texture, float x, float y, float w, float h, float opacity, float radius);

float uiMeasureText(const char *utf8, float size, const char *font, int weight, int stretch);
BOOL uiLoadFont(const char *utf8Path);

void uiGetOverlaySize(int *width, int *height);
HWND uiOverlayWindow(void);

void uiBlockGameInput(uint32_t what);
void uiBlockGameKey(int vk);
void uiBlockGamePad(uint32_t buttons);
int uiKeyDown(int vk);
BOOL uiGetPadState(UiPadState *out);
int uiGetPadKind(void);

int uiMenuRegister(const char *name, uint32_t flags);
int uiMenuOpen(int id);
void uiMenuClose(int id);
int uiMenuState(int id);
int uiScreenOwner(char *name, int size);
int uiMenuNotice(int id, char *buf, int size);
}

inline UiKeyDownFn uikitKeyDown() { return &uiKeyDown; }
inline BOOL uikitAvailable() { return TRUE; }
