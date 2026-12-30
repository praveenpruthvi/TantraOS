/* Shared by the parts of TantraOS' graphics libraries for phones with Android drivers. */
#pragma once
#define GPU_EXPORT __attribute__((visibility("default")))
/* Android's 32-bit ARM code takes decimal numbers in integer registers */
#ifdef __arm__
#define SOFTFP __attribute__((pcs("aapcs")))
#else
#define SOFTFP
#endif

struct gpu_func { const char *name; void *func; };
extern const struct gpu_func gpu_float_funcs[];
extern const int gpu_float_count;

/* A function of the phone's own GLES library, or NULL. Exported by libEGL.so.1 for libGLESv2.so.2. */
void *gpu_gl_sym(const char *name);
