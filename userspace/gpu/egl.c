/*
 * libEGL.so.1 for ordinary Linux programs, on top of a phone's own Android EGL library
 * (loaded with libhybris). It adds what Linux programs expect and Android's EGL lacks:
 * the "gbm" and "surfaceless" platforms, and the EGL 1.5 names of extension functions.
 *
 * Programs draw into buffers from libgbm.so.1 (gbm.c), which are plain dma-bufs.
 * There are no window surfaces yet.
 */
#define _GNU_SOURCE
#define EGL_EGLEXT_PROTOTYPES
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include "gpu.h"

void *android_dlopen(const char *name, int flags);
void *android_dlsym(void *lib, const char *name);
const char *android_dlerror(void);

static void *egl, *gles;
static void *(*get_proc)(const char *);
static pthread_once_t once = PTHREAD_ONCE_INIT;
static __thread EGLint own_error;

static void load(void)
{
	/* where the phone's libraries and libhybris' loader are; the environment can override it */
	setenv("HYBRIS_DONT_PRINT_SYMBOLS_WITHOUT_HOOK", "1", 0);
	setenv("HYBRIS_ANDROID_SDK_VERSION", "30", 0);
	setenv("HYBRIS_LINKER_DIR", "/usr/lib/libhybris/linker", 0);
	egl = android_dlopen("/vendor/lib/egl/libEGL_mtk.so", RTLD_NOW);
	gles = egl ? android_dlopen("/vendor/lib/egl/libGLESv2_mtk.so", RTLD_NOW) : NULL;
	if (!gles) {
		fprintf(stderr, "tantraos-gpu: %s\n", android_dlerror());
		egl = NULL;
		return;
	}
	get_proc = (void *(*)(const char *))android_dlsym(egl, "eglGetProcAddress");
}

static void *egl_sym(const char *name)
{
	void *p;

	pthread_once(&once, load);
	if (!egl)
		return NULL;
	p = android_dlsym(egl, name);
	return p ? p : get_proc(name);
}

GPU_EXPORT void *gpu_gl_sym(const char *name)
{
	void *p;

	pthread_once(&once, load);
	if (!gles)
		return NULL;
	p = android_dlsym(gles, name);
	return p ? p : get_proc(name);
}

static EGLBoolean fail(EGLint error)
{
	own_error = error;
	return EGL_FALSE;
}

/* EGL 1.5 passes attributes as EGLAttrib, the extensions as EGLint: the same size on 32-bit ARM */
_Static_assert(sizeof(EGLAttrib) == sizeof(EGLint), "attribute lists need converting on this machine");

#define PASS(ret, name, args, vals) \
	GPU_EXPORT ret EGLAPIENTRY name args \
	{ \
		static ret (*p) args; \
		if (!p && !(p = (void *)egl_sym(#name))) \
			return (ret)(size_t)fail(EGL_NOT_INITIALIZED); \
		return p vals; \
	}
/* the same function under its extension name on the Android side */
#define ALIAS(ret, name, theirs, args, vals) \
	GPU_EXPORT ret EGLAPIENTRY name args \
	{ \
		static ret (*p) args; \
		if (!p && !(p = (void *)egl_sym(#theirs))) \
			return (ret)(size_t)fail(EGL_NOT_INITIALIZED); \
		return p vals; \
	}

PASS(EGLBoolean, eglInitialize, (EGLDisplay d, EGLint *major, EGLint *minor), (d, major, minor))
PASS(EGLBoolean, eglGetConfigs, (EGLDisplay d, EGLConfig *c, EGLint size, EGLint *n), (d, c, size, n))
PASS(EGLBoolean, eglChooseConfig, (EGLDisplay d, const EGLint *a, EGLConfig *c, EGLint size, EGLint *n), (d, a, c, size, n))
PASS(EGLSurface, eglCreatePbufferSurface, (EGLDisplay d, EGLConfig c, const EGLint *a), (d, c, a))
PASS(EGLSurface, eglCreatePbufferFromClientBuffer, (EGLDisplay d, EGLenum t, EGLClientBuffer b, EGLConfig c, const EGLint *a), (d, t, b, c, a))
PASS(EGLBoolean, eglDestroySurface, (EGLDisplay d, EGLSurface s), (d, s))
PASS(EGLBoolean, eglQuerySurface, (EGLDisplay d, EGLSurface s, EGLint a, EGLint *v), (d, s, a, v))
PASS(EGLBoolean, eglSurfaceAttrib, (EGLDisplay d, EGLSurface s, EGLint a, EGLint v), (d, s, a, v))
PASS(EGLBoolean, eglBindTexImage, (EGLDisplay d, EGLSurface s, EGLint b), (d, s, b))
PASS(EGLBoolean, eglReleaseTexImage, (EGLDisplay d, EGLSurface s, EGLint b), (d, s, b))
PASS(EGLBoolean, eglBindAPI, (EGLenum api), (api))
PASS(EGLenum, eglQueryAPI, (void), ())
PASS(EGLBoolean, eglWaitClient, (void), ())
PASS(EGLBoolean, eglWaitGL, (void), ())
PASS(EGLBoolean, eglWaitNative, (EGLint e), (e))
PASS(EGLBoolean, eglReleaseThread, (void), ())
PASS(EGLBoolean, eglSwapInterval, (EGLDisplay d, EGLint i), (d, i))
PASS(EGLContext, eglCreateContext, (EGLDisplay d, EGLConfig c, EGLContext s, const EGLint *a), (d, c, s, a))
PASS(EGLBoolean, eglDestroyContext, (EGLDisplay d, EGLContext c), (d, c))
PASS(EGLBoolean, eglMakeCurrent, (EGLDisplay d, EGLSurface w, EGLSurface r, EGLContext c), (d, w, r, c))
PASS(EGLContext, eglGetCurrentContext, (void), ())
PASS(EGLSurface, eglGetCurrentSurface, (EGLint w), (w))
PASS(EGLDisplay, eglGetCurrentDisplay, (void), ())
PASS(EGLBoolean, eglQueryContext, (EGLDisplay d, EGLContext c, EGLint a, EGLint *v), (d, c, a, v))
PASS(EGLBoolean, eglSwapBuffers, (EGLDisplay d, EGLSurface s), (d, s))
ALIAS(EGLSync, eglCreateSync, eglCreateSyncKHR, (EGLDisplay d, EGLenum t, const EGLAttrib *a), (d, t, a))
ALIAS(EGLBoolean, eglDestroySync, eglDestroySyncKHR, (EGLDisplay d, EGLSync s), (d, s))
ALIAS(EGLint, eglClientWaitSync, eglClientWaitSyncKHR, (EGLDisplay d, EGLSync s, EGLint f, EGLTime t), (d, s, f, t))
ALIAS(EGLBoolean, eglGetSyncAttrib, eglGetSyncAttribKHR, (EGLDisplay d, EGLSync s, EGLint a, EGLAttrib *v), (d, s, a, v))
ALIAS(EGLBoolean, eglWaitSync, eglWaitSyncKHR, (EGLDisplay d, EGLSync s, EGLint f), (d, s, f))
ALIAS(EGLImage, eglCreateImage, eglCreateImageKHR, (EGLDisplay d, EGLContext c, EGLenum t, EGLClientBuffer b, const EGLAttrib *a), (d, c, t, b, a))
ALIAS(EGLBoolean, eglDestroyImage, eglDestroyImageKHR, (EGLDisplay d, EGLImage i), (d, i))

GPU_EXPORT EGLint EGLAPIENTRY eglGetError(void)
{
	static EGLint (*p)(void);
	EGLint own = own_error, theirs;

	own_error = 0;
	if (!p && !(p = (void *)egl_sym("eglGetError")))
		return own ? own : EGL_NOT_INITIALIZED;
	theirs = p();
	return own ? own : theirs;
}

/* The phone has one display; every platform is a view of it */
static EGLDisplay display(void)
{
	static EGLDisplay (*p)(EGLNativeDisplayType);

	if (!p && !(p = (void *)egl_sym("eglGetDisplay")))
		return EGL_NO_DISPLAY;
	return p(EGL_DEFAULT_DISPLAY);
}

GPU_EXPORT EGLDisplay EGLAPIENTRY eglGetDisplay(EGLNativeDisplayType native)
{
	return display();
}

GPU_EXPORT EGLDisplay EGLAPIENTRY eglGetPlatformDisplay(EGLenum platform, void *native, const EGLAttrib *attribs)
{
	if (platform == EGL_PLATFORM_GBM_KHR || platform == EGL_PLATFORM_SURFACELESS_MESA)
		return display();
	fail(EGL_BAD_PARAMETER);
	return EGL_NO_DISPLAY;
}

GPU_EXPORT EGLDisplay EGLAPIENTRY eglGetPlatformDisplayEXT(EGLenum platform, void *native, const EGLint *attribs)
{
	return eglGetPlatformDisplay(platform, native, NULL);
}

/* All platforms share the one display, so one user must not end it for the others.
 * The kernel frees everything when the program ends. */
GPU_EXPORT EGLBoolean EGLAPIENTRY eglTerminate(EGLDisplay d)
{
	return EGL_TRUE;
}

GPU_EXPORT const char *EGLAPIENTRY eglQueryString(EGLDisplay d, EGLint name)
{
	static const char *(*p)(EGLDisplay, EGLint);

	if (d == EGL_NO_DISPLAY) {
		if (name == EGL_EXTENSIONS)
			return "EGL_EXT_client_extensions EGL_EXT_platform_base EGL_KHR_platform_gbm "
			       "EGL_MESA_platform_gbm EGL_MESA_platform_surfaceless";
		if (name == EGL_VERSION)
			return "1.4";
		fail(EGL_BAD_DISPLAY);
		return NULL;
	}
	if (!p && !(p = (void *)egl_sym("eglQueryString")))
		return NULL;
	return p(d, name);
}

/* Linux programs expect a DRM format as the native visual, Android gives its own numbers */
GPU_EXPORT EGLBoolean EGLAPIENTRY eglGetConfigAttrib(EGLDisplay d, EGLConfig c, EGLint attr, EGLint *v)
{
	static EGLBoolean (*p)(EGLDisplay, EGLConfig, EGLint, EGLint *);

	if (!p && !(p = (void *)egl_sym("eglGetConfigAttrib")))
		return fail(EGL_NOT_INITIALIZED);
	if (!p(d, c, attr, v))
		return EGL_FALSE;
	if (attr == EGL_NATIVE_VISUAL_ID)
		switch (*v) {
		case 1: *v = 0x34324241; break; /* RGBA_8888: AB24 */
		case 2: *v = 0x34324258; break; /* RGBX_8888: XB24 */
		case 4: *v = 0x36314752; break; /* RGB_565: RG16 */
		case 5: *v = 0x34325241; break; /* BGRA_8888: AR24 */
		}
	return EGL_TRUE;
}

GPU_EXPORT EGLSurface EGLAPIENTRY eglCreateWindowSurface(EGLDisplay d, EGLConfig c, EGLNativeWindowType w, const EGLint *a)
{
	fail(EGL_BAD_NATIVE_WINDOW);
	return EGL_NO_SURFACE;
}

GPU_EXPORT EGLSurface EGLAPIENTRY eglCreatePlatformWindowSurface(EGLDisplay d, EGLConfig c, void *w, const EGLAttrib *a)
{
	return eglCreateWindowSurface(d, c, (EGLNativeWindowType)w, a);
}

static EGLSurface create_window_ext(EGLDisplay d, EGLConfig c, void *w, const EGLint *a)
{
	return eglCreateWindowSurface(d, c, (EGLNativeWindowType)w, a);
}

GPU_EXPORT EGLSurface EGLAPIENTRY eglCreatePixmapSurface(EGLDisplay d, EGLConfig c, EGLNativePixmapType x, const EGLint *a)
{
	fail(EGL_BAD_NATIVE_PIXMAP);
	return EGL_NO_SURFACE;
}

GPU_EXPORT EGLSurface EGLAPIENTRY eglCreatePlatformPixmapSurface(EGLDisplay d, EGLConfig c, void *x, const EGLAttrib *a)
{
	fail(EGL_BAD_NATIVE_PIXMAP);
	return EGL_NO_SURFACE;
}

GPU_EXPORT EGLBoolean EGLAPIENTRY eglCopyBuffers(EGLDisplay d, EGLSurface s, EGLNativePixmapType x)
{
	return fail(EGL_BAD_NATIVE_PIXMAP);
}

static int by_name(const void *a, const void *b)
{
	return strcmp(((const struct gpu_func *)a)->name, ((const struct gpu_func *)b)->name);
}

GPU_EXPORT __eglMustCastToProperFunctionPointerType EGLAPIENTRY eglGetProcAddress(const char *name)
{
	static const struct gpu_func own[] = {
		{ "eglGetPlatformDisplayEXT", (void *)eglGetPlatformDisplayEXT },
		{ "eglCreatePlatformWindowSurfaceEXT", (void *)create_window_ext },
	};
	struct gpu_func key = { name, NULL };
	const struct gpu_func *f;
	void *p;

	for (unsigned i = 0; i < sizeof(own) / sizeof(own[0]); i++)
		if (!strcmp(name, own[i].name))
			return (__eglMustCastToProperFunctionPointerType)own[i].func;
	if (!strncmp(name, "egl", 3)) {
		/* our own version first, so that a program always gets the same behaviour */
		static void *self;
		if (!self)
			self = dlopen("libEGL.so.1", RTLD_LAZY | RTLD_NOLOAD);
		p = self ? dlsym(self, name) : NULL;
		return p ? p : egl_sym(name);
	}
	/* functions with decimal numbers need the converting version, if the phone has them at all */
	f = bsearch(&key, gpu_float_funcs, gpu_float_count, sizeof(key), by_name);
	p = gpu_gl_sym(name);
	return p && f ? f->func : p;
}
