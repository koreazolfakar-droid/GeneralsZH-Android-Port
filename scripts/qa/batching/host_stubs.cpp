/*
** Host stand-ins for the few SDL3/Android calls d3d8gles makes, backed by a headless
** EGL pbuffer (Mesa llvmpipe). Lets the real d3d8gles backend run on a Linux host for
** pixel-exact A/B tests. Test-only; never part of the game build.
*/
#include <SDL3/SDL.h>
#include <android/native_window.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>

#include <atomic>
#include <cstdio>
#include <mutex>
#include <pthread.h>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static EGLDisplay s_dpy = EGL_NO_DISPLAY;
static EGLSurface s_surf = EGL_NO_SURFACE;
static EGLContext s_ctx = EGL_NO_CONTEXT;

int g_hostWidth = 640, g_hostHeight = 480;
uint64_t g_hostTicksMs = 0; // the harness drives the clock (perf lines fire every 2 s of it)
std::vector<uint8_t> g_lastFrame; // RGBA, bottom-up, captured at every swap
std::mutex g_frameMutex;          // guards g_lastFrame (the swap may run on the render thread)
std::atomic<uint64_t> g_framesSwapped{0};
std::string g_prefPath;

typedef void (*PFN_ReadPixels)(int, int, int, int, unsigned, unsigned, void *);

extern "C" {

SDL_GLContext SDL_GL_CreateContext(SDL_Window *)
{
	s_dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	if (s_dpy == EGL_NO_DISPLAY || !eglInitialize(s_dpy, nullptr, nullptr)) return nullptr;
	const EGLint cfgAttr[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
		EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
		EGL_DEPTH_SIZE, 24, EGL_STENCIL_SIZE, 8, EGL_NONE };
	EGLConfig cfg;
	EGLint n = 0;
	if (!eglChooseConfig(s_dpy, cfgAttr, &cfg, 1, &n) || n < 1) return nullptr;
	const EGLint pbAttr[] = { EGL_WIDTH, g_hostWidth, EGL_HEIGHT, g_hostHeight, EGL_NONE };
	s_surf = eglCreatePbufferSurface(s_dpy, cfg, pbAttr);
	eglBindAPI(EGL_OPENGL_ES_API);
	const EGLint ctxAttr[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 0, EGL_NONE };
	s_ctx = eglCreateContext(s_dpy, cfg, EGL_NO_CONTEXT, ctxAttr);
	if (s_ctx == EGL_NO_CONTEXT) return nullptr;
	eglMakeCurrent(s_dpy, s_surf, s_surf, s_ctx);
	return (SDL_GLContext)s_ctx;
}

bool SDL_GL_MakeCurrent(SDL_Window *, SDL_GLContext ctx)
{
	// d3d8gles hands the context between the engine and its render thread: honour a release.
	if (ctx == nullptr)
		return eglMakeCurrent(s_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	return eglMakeCurrent(s_dpy, s_surf, s_surf, (EGLContext)ctx);
}
SDL_GLContext SDL_GL_GetCurrentContext(void) { return (SDL_GLContext)eglGetCurrentContext(); }
SDL_FunctionPointer SDL_GL_GetProcAddress(const char *name) { return (SDL_FunctionPointer)eglGetProcAddress(name); }
SDL_ThreadID SDL_GetCurrentThreadID(void) { return (SDL_ThreadID)pthread_self(); }
bool SDL_AddEventWatch(SDL_EventFilter, void *) { return true; }
bool SDL_GL_SetSwapInterval(int) { return true; }
bool SDL_GL_GetSwapInterval(int *i) { *i = 0; return true; }

bool SDL_GL_SwapWindow(SDL_Window *)
{
	static PFN_ReadPixels readPixels = (PFN_ReadPixels)eglGetProcAddress("glReadPixels");
	{
		std::lock_guard<std::mutex> lock(g_frameMutex);
		g_lastFrame.resize((size_t)g_hostWidth * g_hostHeight * 4);
		readPixels(0, 0, g_hostWidth, g_hostHeight, 0x1908 /*GL_RGBA*/, 0x1401 /*GL_UNSIGNED_BYTE*/, g_lastFrame.data());
	}
	const bool ok = eglSwapBuffers(s_dpy, s_surf);
	g_framesSwapped.fetch_add(1);
	return ok;
}

const char *SDL_GetAndroidInternalStoragePath(void) { return nullptr; }
const char *SDL_GetError(void) { return "host stub"; }
void *SDL_GetPointerProperty(SDL_PropertiesID, const char *, void *def) { return def; }
SDL_PropertiesID SDL_GetWindowProperties(SDL_Window *) { return 0; }
char *SDL_GetPrefPath(const char *, const char *) { return strdup(g_prefPath.c_str()); }
Uint64 SDL_GetTicks(void) { return g_hostTicksMs; }
bool SDL_GetWindowSizeInPixels(SDL_Window *, int *w, int *h) { *w = g_hostWidth; *h = g_hostHeight; return true; }
void SDL_free(void *p) { free(p); }

int ANativeWindow_setBuffersGeometry(ANativeWindow *, int, int, int) { return 0; }

} // extern "C"
