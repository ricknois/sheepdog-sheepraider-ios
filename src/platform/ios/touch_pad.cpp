#include "touch_pad.h"

#include "../options.h"
#include "../platform.h"
#include "ios_platform.h"

#include <cmath>
#include <cstring>

namespace {

/* Button indices match s_padMapping[12] in platform_sdl.cpp:
 * 0:Triangle, 1:Circle, 2:Cross, 3:Square, 4:L1, 5:R1, 6:L2, 7:R2, 8:Select, 9:Start, 10:L3, 11:R3 */
enum PadBtn {
    BTN_TRIANGLE = 0,
    BTN_CIRCLE   = 1,
    BTN_CROSS    = 2,
    BTN_SQUARE   = 3,
    BTN_L1       = 4,
    BTN_R1       = 5,
    BTN_L2       = 6,
    BTN_R2       = 7,
    BTN_SELECT   = 8,
    BTN_START    = 9,
    BTN_COUNT    = 10
};

struct ButtonDef {
    int padIndex;
    float nx, ny;   /* normalized center (0..1) */
    float radius;   /* normalized to screen height */
    uint32_t rgb;   /* 0x00RRGGBB accent color */
};

struct TouchFinger {
    bool active = false;
    SDL_FingerID id = 0;
    float x = 0.0f, y = 0.0f;
    bool isStick = false;
    int buttonSlot = -1; /* index into s_buttons or -1 */
};

constexpr int kMaxFingers = 10;
constexpr float kPi = 3.14159265358979323846f;

TouchFinger s_fingers[kMaxFingers];
int s_physicalConnected = 0;
int s_pausePulseFrames = 0;

/* Floating left analog stick state */
bool s_stickActive = false;
float s_stickOriginX = 0.16f;
float s_stickOriginY = 0.72f;
float s_stickX = 0.0f; /* -1..+1 */
float s_stickY = 0.0f; /* -1..+1 */
uint8_t s_btnDown[12] = {};

void ComputeLayout(ButtonDef out[BTN_COUNT], float &stickRestX, float &stickRestY, float &stickRadiusH) {
    float insL = 0.0f, insR = 0.0f, insT = 0.0f, insB = 0.0f;
    if (g_options.safeArea) {
        iOS_GetSafeInsets(&insL, &insR, &insT, &insB);
    }
    /* Clamp insets to reasonable values */
    if (insL > 0.10f) insL = 0.10f;
    if (insR > 0.10f) insR = 0.10f;
    if (insT > 0.08f) insT = 0.08f;
    if (insB > 0.08f) insB = 0.08f;

    float scale = g_options.touchScale > 0 ? (float)g_options.touchScale / 100.0f : 1.0f;
    if (scale < 0.6f) scale = 0.6f;
    if (scale > 1.4f) scale = 1.4f;

    float faceR = 0.068f * scale;
    float shoulderR = 0.058f * scale;
    float metaR = 0.042f * scale;
    stickRadiusH = 0.155f * scale;

    float leftX = insL + 0.135f;
    float rightX = 1.0f - insR - 0.135f;
    float faceCenterY = 1.0f - insB - 0.28f;
    float faceSpreadX = 0.072f * scale;
    float faceSpreadY = 0.135f * scale;

    stickRestX = leftX + 0.02f;
    stickRestY = 1.0f - insB - 0.27f;

    /* Face buttons (PlayStation diamond) */
    out[BTN_TRIANGLE] = {BTN_TRIANGLE, rightX, faceCenterY - faceSpreadY, faceR, 0x45D49B};
    out[BTN_CIRCLE]   = {BTN_CIRCLE,   rightX + faceSpreadX, faceCenterY, faceR, 0xF06565};
    out[BTN_CROSS]    = {BTN_CROSS,    rightX, faceCenterY + faceSpreadY, faceR, 0x5BA8FF};
    out[BTN_SQUARE]   = {BTN_SQUARE,   rightX - faceSpreadX, faceCenterY, faceR, 0xE879C8};

    /* Shoulders (top left / top right) */
    float shY1 = insT + 0.13f;
    float shY2 = insT + 0.28f;
    out[BTN_L1] = {BTN_L1, insL + 0.085f, shY1, shoulderR, 0xD0D8E8};
    out[BTN_L2] = {BTN_L2, insL + 0.085f, shY2, shoulderR, 0xA8B4C8};
    out[BTN_R1] = {BTN_R1, 1.0f - insR - 0.085f, shY1, shoulderR, 0xD0D8E8};
    out[BTN_R2] = {BTN_R2, 1.0f - insR - 0.085f, shY2, shoulderR, 0xA8B4C8};

    /* Select / Start (top center) */
    float metaY = insT + 0.085f;
    out[BTN_SELECT] = {BTN_SELECT, 0.43f, metaY, metaR, 0xC8D0DC};
    out[BTN_START]  = {BTN_START,  0.57f, metaY, metaR, 0xF2C94C};
}

int HitTestButton(float nx, float ny, float aspect, const ButtonDef layout[BTN_COUNT]) {
    int best = -1;
    float bestDist = 1e9f;
    for (int i = 0; i < BTN_COUNT; ++i) {
        /* Convert X delta into height-normalized units using aspect ratio */
        float dx = (nx - layout[i].nx) * aspect;
        float dy = (ny - layout[i].ny);
        float d = std::sqrt(dx * dx + dy * dy);
        float hitR = layout[i].radius * 1.28f; /* generous touch hitbox */
        if (d <= hitR && d < bestDist) {
            bestDist = d;
            best = i;
        }
    }
    return best;
}

void RecomputeState(void) {
    std::memset(s_btnDown, 0, sizeof(s_btnDown));
    s_stickActive = false;
    s_stickX = 0.0f;
    s_stickY = 0.0f;

    ButtonDef layout[BTN_COUNT];
    float restX, restY, stickRadH;
    ComputeLayout(layout, restX, restY, stickRadH);

    int sw = 1920, sh = 1080;
    iOS_GetScreenPixels(&sw, &sh);
    float aspect = (sh > 0) ? (float)sw / (float)sh : 1.777f;

    for (int i = 0; i < kMaxFingers; ++i) {
        if (!s_fingers[i].active)
            continue;
        if (s_fingers[i].isStick) {
            s_stickActive = true;
            float dx = (s_fingers[i].x - s_stickOriginX) * aspect;
            float dy = (s_fingers[i].y - s_stickOriginY);
            float dist = std::sqrt(dx * dx + dy * dy);
            float norm = (stickRadH > 0.001f) ? (dist / stickRadH) : 0.0f;
            if (norm > 1.0f) {
                dx /= norm;
                dy /= norm;
                norm = 1.0f;
            }
            if (norm > 0.08f && stickRadH > 0.001f) {
                s_stickX = dx / stickRadH;
                s_stickY = dy / stickRadH;
            }
        } else if (s_fingers[i].buttonSlot >= 0 && s_fingers[i].buttonSlot < BTN_COUNT) {
            s_btnDown[layout[s_fingers[i].buttonSlot].padIndex] = 1;
        }
    }
}

/* ---- 2D vertex emission helpers ---- */
struct VertBuf {
    TouchOverlayVertex *v;
    int count;
    int cap;

    void PushTri(float x0, float y0, float x1, float y1, float x2, float y2, uint32_t col) {
        if (count + 3 > cap)
            return;
        v[count++] = {x0, y0, 0.0f, 1.0f, col, 0.0f, 0.0f};
        v[count++] = {x1, y1, 0.0f, 1.0f, col, 0.0f, 0.0f};
        v[count++] = {x2, y2, 0.0f, 1.0f, col, 0.0f, 0.0f};
    }

    void PushQuad(float x0, float y0, float x1, float y1, uint32_t col) {
        PushTri(x0, y0, x1, y0, x0, y1, col);
        PushTri(x1, y0, x1, y1, x0, y1, col);
    }

    void PushLine(float x0, float y0, float x1, float y1, float halfW, uint32_t col) {
        float dx = x1 - x0, dy = y1 - y0;
        float len = std::sqrt(dx * dx + dy * dy);
        if (len < 0.001f)
            return;
        float nx = (-dy / len) * halfW;
        float ny = (dx / len) * halfW;
        PushTri(x0 + nx, y0 + ny, x1 + nx, y1 + ny, x0 - nx, y0 - ny, col);
        PushTri(x1 + nx, y1 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny, col);
    }

    void PushDisc(float cx, float cy, float r, int segs, uint32_t col) {
        for (int i = 0; i < segs; ++i) {
            float a0 = (2.0f * kPi * i) / (float)segs;
            float a1 = (2.0f * kPi * (i + 1)) / (float)segs;
            PushTri(cx, cy, cx + std::cos(a0) * r, cy + std::sin(a0) * r,
                    cx + std::cos(a1) * r, cy + std::sin(a1) * r, col);
        }
    }

    void PushRing(float cx, float cy, float rInner, float rOuter, int segs, uint32_t col) {
        for (int i = 0; i < segs; ++i) {
            float a0 = (2.0f * kPi * i) / (float)segs;
            float a1 = (2.0f * kPi * (i + 1)) / (float)segs;
            float c0 = std::cos(a0), s0 = std::sin(a0);
            float c1 = std::cos(a1), s1 = std::sin(a1);
            float ix0 = cx + c0 * rInner, iy0 = cy + s0 * rInner;
            float ox0 = cx + c0 * rOuter, oy0 = cy + s0 * rOuter;
            float ix1 = cx + c1 * rInner, iy1 = cy + s1 * rInner;
            float ox1 = cx + c1 * rOuter, oy1 = cy + s1 * rOuter;
            PushTri(ix0, iy0, ox0, oy0, ox1, oy1, col);
            PushTri(ix0, iy0, ox1, oy1, ix1, iy1, col);
        }
    }
};

uint32_t MakeARGB(uint32_t rgb, float alpha01) {
    if (alpha01 < 0.0f) alpha01 = 0.0f;
    if (alpha01 > 1.0f) alpha01 = 1.0f;
    uint32_t a = static_cast<uint32_t>(alpha01 * 255.0f + 0.5f);
    return (a << 24) | (rgb & 0x00FFFFFFu);
}

void DrawButtonGlyph(VertBuf &vb, int btnIdx, float cx, float cy, float r, uint32_t col) {
    float g = r * 0.44f;
    float t = r * 0.09f;
    if (t < 1.5f) t = 1.5f;

    switch (btnIdx) {
        case BTN_TRIANGLE: {
            float x0 = cx, y0 = cy - g;
            float x1 = cx + g * 0.92f, y1 = cy + g * 0.72f;
            float x2 = cx - g * 0.92f, y2 = cy + g * 0.72f;
            vb.PushLine(x0, y0, x1, y1, t, col);
            vb.PushLine(x1, y1, x2, y2, t, col);
            vb.PushLine(x2, y2, x0, y0, t, col);
            break;
        }
        case BTN_CIRCLE:
            vb.PushRing(cx, cy, g - t * 1.6f, g + t * 0.4f, 16, col);
            break;
        case BTN_CROSS:
            vb.PushLine(cx - g * 0.78f, cy - g * 0.78f, cx + g * 0.78f, cy + g * 0.78f, t, col);
            vb.PushLine(cx + g * 0.78f, cy - g * 0.78f, cx - g * 0.78f, cy + g * 0.78f, t, col);
            break;
        case BTN_SQUARE: {
            float s = g * 0.75f;
            vb.PushLine(cx - s, cy - s, cx + s, cy - s, t, col);
            vb.PushLine(cx + s, cy - s, cx + s, cy + s, t, col);
            vb.PushLine(cx + s, cy + s, cx - s, cy + s, t, col);
            vb.PushLine(cx - s, cy + s, cx - s, cy - s, t, col);
            break;
        }
        case BTN_L1:
        case BTN_L2: {
            /* "L" + 1 or 2 bars */
            vb.PushLine(cx - g * 0.55f, cy - g * 0.6f, cx - g * 0.55f, cy + g * 0.55f, t, col);
            vb.PushLine(cx - g * 0.55f, cy + g * 0.55f, cx + g * 0.05f, cy + g * 0.55f, t, col);
            vb.PushLine(cx + g * 0.35f, cy - g * 0.55f, cx + g * 0.35f, cy + g * 0.55f, t, col);
            if (btnIdx == BTN_L2)
                vb.PushLine(cx + g * 0.70f, cy - g * 0.55f, cx + g * 0.70f, cy + g * 0.55f, t, col);
            break;
        }
        case BTN_R1:
        case BTN_R2: {
            /* "R" stem + loop + 1 or 2 bars */
            vb.PushLine(cx - g * 0.65f, cy - g * 0.6f, cx - g * 0.65f, cy + g * 0.6f, t, col);
            vb.PushLine(cx - g * 0.65f, cy - g * 0.6f, cx - g * 0.15f, cy - g * 0.6f, t, col);
            vb.PushLine(cx - g * 0.15f, cy - g * 0.6f, cx - g * 0.15f, cy, t, col);
            vb.PushLine(cx - g * 0.65f, cy, cx - g * 0.15f, cy, t, col);
            vb.PushLine(cx - g * 0.35f, cy, cx - g * 0.05f, cy + g * 0.6f, t, col);
            vb.PushLine(cx + g * 0.35f, cy - g * 0.55f, cx + g * 0.35f, cy + g * 0.55f, t, col);
            if (btnIdx == BTN_R2)
                vb.PushLine(cx + g * 0.70f, cy - g * 0.55f, cx + g * 0.70f, cy + g * 0.55f, t, col);
            break;
        }
        case BTN_START:
            /* Two vertical pause bars */
            vb.PushQuad(cx - g * 0.52f, cy - g * 0.62f, cx - g * 0.14f, cy + g * 0.62f, col);
            vb.PushQuad(cx + g * 0.14f, cy - g * 0.62f, cx + g * 0.52f, cy + g * 0.62f, col);
            break;
        case BTN_SELECT:
            /* Small horizontal pill/map icon */
            vb.PushLine(cx - g * 0.7f, cy - g * 0.35f, cx + g * 0.7f, cy - g * 0.35f, t, col);
            vb.PushLine(cx + g * 0.7f, cy - g * 0.35f, cx + g * 0.7f, cy + g * 0.35f, t, col);
            vb.PushLine(cx + g * 0.7f, cy + g * 0.35f, cx - g * 0.7f, cy + g * 0.35f, t, col);
            vb.PushLine(cx - g * 0.7f, cy + g * 0.35f, cx - g * 0.7f, cy - g * 0.35f, t, col);
            break;
        default:
            break;
    }
}

} // namespace

extern "C" void TouchPad_Reset(void) {
    std::memset(s_fingers, 0, sizeof(s_fingers));
    std::memset(s_btnDown, 0, sizeof(s_btnDown));
    s_stickActive = false;
    s_stickX = 0.0f;
    s_stickY = 0.0f;
    s_pausePulseFrames = 0;
}

extern "C" void TouchPad_SetPhysicalConnected(int connected) {
    s_physicalConnected = connected ? 1 : 0;
}

extern "C" int TouchPad_IsPhysicalConnected(void) {
    return s_physicalConnected;
}

extern "C" void TouchPad_TriggerPausePulse(void) {
    s_pausePulseFrames = 3;
}

extern "C" int TouchPad_ShouldDraw(void) {
    if (g_options.touchMode == 2) /* Off */
        return 0;
    if (g_options.touchMode == 1) /* Always show */
        return 1;
    /* Auto: hide when physical MFi/PS/Xbox gamepad is connected */
    return s_physicalConnected ? 0 : 1;
}

extern "C" void TouchPad_HandleEvent(const SDL_Event *e) {
    if (!e || !TouchPad_ShouldDraw())
        return;

    if (e->type != SDL_EVENT_FINGER_DOWN && e->type != SDL_EVENT_FINGER_MOTION &&
        e->type != SDL_EVENT_FINGER_UP)
        return;

    ButtonDef layout[BTN_COUNT];
    float restX, restY, stickRadH;
    ComputeLayout(layout, restX, restY, stickRadH);

    int sw = 1920, sh = 1080;
    iOS_GetScreenPixels(&sw, &sh);
    float aspect = (sh > 0) ? (float)sw / (float)sh : 1.777f;

    SDL_FingerID fid = e->tfinger.fingerID;
    float nx = e->tfinger.x;
    float ny = e->tfinger.y;

    if (e->type == SDL_EVENT_FINGER_DOWN) {
        int slot = -1;
        for (int i = 0; i < kMaxFingers; ++i) {
            if (!s_fingers[i].active) {
                slot = i;
                break;
            }
        }
        if (slot < 0)
            return;

        TouchFinger &f = s_fingers[slot];
        f.active = true;
        f.id = fid;
        f.x = nx;
        f.y = ny;
        f.isStick = false;
        f.buttonSlot = HitTestButton(nx, ny, aspect, layout);

        /* If no button hit and finger is in the lower-left analog zone, claim floating stick */
        if (f.buttonSlot < 0 && !s_stickActive && nx < 0.44f && ny > 0.34f) {
            f.isStick = true;
            /* Clamp origin so the stick ring stays on screen */
            float minX = 0.08f, maxX = 0.34f, minY = 0.46f, maxY = 0.84f;
            s_stickOriginX = nx < minX ? minX : (nx > maxX ? maxX : nx);
            s_stickOriginY = ny < minY ? minY : (ny > maxY ? maxY : ny);
        }
        RecomputeState();
    } else if (e->type == SDL_EVENT_FINGER_MOTION) {
        for (int i = 0; i < kMaxFingers; ++i) {
            if (s_fingers[i].active && s_fingers[i].id == fid) {
                s_fingers[i].x = nx;
                s_fingers[i].y = ny;
                if (!s_fingers[i].isStick) {
                    /* Allow sliding finger across face buttons */
                    int hit = HitTestButton(nx, ny, aspect, layout);
                    if (hit >= 0)
                        s_fingers[i].buttonSlot = hit;
                }
                RecomputeState();
                break;
            }
        }
    } else if (e->type == SDL_EVENT_FINGER_UP) {
        for (int i = 0; i < kMaxFingers; ++i) {
            if (s_fingers[i].active && s_fingers[i].id == fid) {
                s_fingers[i].active = false;
                RecomputeState();
                break;
            }
        }
    }
}

extern "C" void TouchPad_MergeJoystick(int axes[5], unsigned char *buttons, int buttonCount) {
    if (s_pausePulseFrames > 0) {
        if (buttonCount > BTN_START)
            buttons[BTN_START] = 1;
        s_pausePulseFrames--;
    }

    if (!TouchPad_ShouldDraw())
        return;

    if (s_stickActive) {
        int tx = static_cast<int>(s_stickX * 65535.0f);
        int ty = static_cast<int>(s_stickY * 65535.0f);
        if (std::abs(tx) > std::abs(axes[0]))
            axes[0] = tx;
        if (std::abs(ty) > std::abs(axes[1]))
            axes[1] = ty;
    }

    int n = buttonCount < 12 ? buttonCount : 12;
    for (int i = 0; i < n; ++i) {
        if (s_btnDown[i])
            buttons[i] = 1;
    }
}

extern "C" unsigned TouchPad_MergeDpad(unsigned dpadBits) {
    /* Menus navigate smoothly with the analog stick via AnalogToDpadBits, so keep D-pad pass-through */
    return dpadBits;
}

extern "C" int TouchPad_BuildOverlayVertices(int frameW, int frameH, TouchOverlayVertex *outVerts, int maxVerts) {
    if (!TouchPad_ShouldDraw() || !outVerts || maxVerts < 64 || frameW <= 0 || frameH <= 0)
        return 0;

    float opacity = (g_options.touchOpacity >= 15 && g_options.touchOpacity <= 100)
                        ? (float)g_options.touchOpacity / 100.0f
                        : 0.55f;

    ButtonDef layout[BTN_COUNT];
    float restX, restY, stickRadH;
    ComputeLayout(layout, restX, restY, stickRadH);

    VertBuf vb{outVerts, 0, maxVerts};

    /* 1. Left analog stick (base ring + thumb knob) */
    float scx = (s_stickActive ? s_stickOriginX : restX) * (float)frameW;
    float scy = (s_stickActive ? s_stickOriginY : restY) * (float)frameH;
    float sr = stickRadH * (float)frameH;

    vb.PushDisc(scx, scy, sr, 24, MakeARGB(0x10141C, opacity * 0.45f));
    vb.PushRing(scx, scy, sr * 0.90f, sr, 24,
                MakeARGB(s_stickActive ? 0xE6EEFA : 0xB8C4D8, opacity * (s_stickActive ? 0.90f : 0.65f)));

    float kx = scx + s_stickX * (sr * 0.62f);
    float ky = scy + s_stickY * (sr * 0.62f);
    float kr = sr * 0.38f;
    vb.PushDisc(kx, ky, kr, 20,
                MakeARGB(s_stickActive ? 0xFFFFFF : 0xD0DAEA, opacity * (s_stickActive ? 0.92f : 0.72f)));

    /* 2. Buttons */
    for (int i = 0; i < BTN_COUNT; ++i) {
        float cx = layout[i].nx * (float)frameW;
        float cy = layout[i].ny * (float)frameH;
        float r = layout[i].radius * (float)frameH;
        bool pressed = s_btnDown[layout[i].padIndex] != 0;

        float bgAlpha = opacity * (pressed ? 0.85f : 0.42f);
        float ringAlpha = opacity * (pressed ? 1.0f : 0.78f);
        float glyphAlpha = opacity * (pressed ? 1.0f : 0.92f);

        vb.PushDisc(cx, cy, r, 20, MakeARGB(pressed ? layout[i].rgb : 0x10141C, bgAlpha));
        vb.PushRing(cx, cy, r * 0.87f, r, 20, MakeARGB(layout[i].rgb, ringAlpha));
        DrawButtonGlyph(vb, i, cx, cy, r, MakeARGB(pressed ? 0x10141C : layout[i].rgb, glyphAlpha));
    }

    return vb.count;
}
