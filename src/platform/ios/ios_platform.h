#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Returns the app's user-visible Documents directory (accessible in the iOS Files app). */
int iOS_GetDocumentsDir(char *out, size_t cap);

/* Returns Documents/GameData (where extracted PC game files live). */
int iOS_GetGameDataDir(char *out, size_t cap);

/* Returns Documents/Saves (where saves, config and SheepD3D.log live). */
int iOS_GetSavesDir(char *out, size_t cap);

/* Configures AVAudioSession (Ambient + automatic interruption recovery) and SDL iOS hints. */
void iOS_InitPlatform(void);
void iOS_ReactivateAudioSession(void);

/* Native landscape screen size in physical pixels (width > height). */
void iOS_GetScreenPixels(int *outWidth, int *outHeight);

/* Normalized (0..1) safe-area insets for the active window in landscape orientation. */
void iOS_GetSafeInsets(float *left, float *right, float *top, float *bottom);

/* Scans Documents/ for a user-dropped .zip, .mdf, .iso, .bin, .cue, setup.exe, or folder with Levels/.
 * Returns 1 and writes the path to out if found, 0 otherwise. */
int iOS_ScanDocumentsForSource(char *out, size_t cap);

/* Returns 1 if the file resides directly inside the app's Documents/ directory (safe to offer deletion). */
int iOS_IsInsideDocuments(const char *path);

/* Entry point of the in-process iOS front-end + game runner (src/launcher/ios_frontend.cpp). */
int iOS_RunApp(int argc, char **argv);

#ifdef __cplusplus
}
#endif
