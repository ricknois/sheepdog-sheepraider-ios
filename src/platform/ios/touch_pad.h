#pragma once

#include <SDL3/SDL.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TouchOverlayVertex {
    float x, y, z, rhw;
    uint32_t diffuse;
    float u, v;
} TouchOverlayVertex;

/* Initializes/resets the virtual touch gamepad state. */
void TouchPad_Reset(void);

/* Call when a physical MFi/PS/Xbox gamepad connects or disconnects. */
void TouchPad_SetPhysicalConnected(int connected);
int TouchPad_IsPhysicalConnected(void);

/* Injects a brief Start button press (e.g., on app backgrounding or controller disconnect). */
void TouchPad_TriggerPausePulse(void);

/* Processes SDL_EVENT_FINGER_DOWN / MOTION / UP (coordinates are normalized 0..1). */
void TouchPad_HandleEvent(const SDL_Event *e);

/* Combines virtual touch state into the game's joystick axes & 12 PlayStation buttons. */
void TouchPad_MergeJoystick(int axes[5], unsigned char *buttons, int buttonCount);

/* Combines virtual touch D-pad bits (if any) into PLATFORM_DPAD_* mask. */
unsigned TouchPad_MergeDpad(unsigned dpadBits);

/* Returns 1 when the touch overlay should be rendered on screen. */
int TouchPad_ShouldDraw(void);

/* Emits pre-transformed 2D TRIANGLELIST vertices (untextured, ARGB diffuse) into outVerts.
 * Returns the number of vertices written (always a multiple of 3). */
int TouchPad_BuildOverlayVertices(int frameW, int frameH, TouchOverlayVertex *outVerts, int maxVerts);

#ifdef __cplusplus
}
#endif
