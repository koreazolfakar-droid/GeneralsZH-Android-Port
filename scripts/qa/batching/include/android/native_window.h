/* Host stand-in for the one NDK declaration d3d8gles uses (test harness only). */
#pragma once
typedef struct ANativeWindow ANativeWindow;
#define WINDOW_FORMAT_RGBX_8888 2
#ifdef __cplusplus
extern "C"
#endif
int ANativeWindow_setBuffersGeometry(ANativeWindow *, int, int, int);
