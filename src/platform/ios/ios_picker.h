#pragma once

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*iOS_PickerCallback)(const char *pathOrNull, void *userdata);

/* Presents UIDocumentPickerViewController on the main thread.
 * pickFolder = 0: pick a file (.zip, .mdf, .mds, .iso, .bin, .cue, setup.exe)
 * pickFolder = 1: pick an installed PC game folder
 * Calls cb(path, userdata) when picked, or cb(NULL, userdata) if cancelled.
 * Security-scoped access stays active until iOS_ReleasePickedSource() is called. */
void iOS_PickGameSource(int pickFolder, iOS_PickerCallback cb, void *userdata);

/* Releases security-scoped access from the previous pick (safe to call even if none). */
void iOS_ReleasePickedSource(void);

#ifdef __cplusplus
}
#endif
