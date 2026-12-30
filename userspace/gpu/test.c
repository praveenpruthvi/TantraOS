/* Checks the graphics libraries as an ordinary program would use them: test [THREADS [PICTURES]] */
#define EGL_EGLEXT_PROTOTYPES
#define GL_GLEXT_PROTOTYPES
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>
#include <gbm.h>

/* EVICT=1: push everything out of the caches by using other memory, to see whether wrong pixels are old cache lines */
static void evict(void)
{
	static __thread unsigned char *other;
	if (!other) other = malloc(8 << 20);
	for (int k = 0; k < 2; k++) for (int i = 0; i < 8 << 20; i += 32) other[i]++;
}

#define W 720
#define H 1448
static EGLDisplay dpy;
static EGLConfig cfg;
static struct gbm_device *gbm;
static int bad, pictures = 60;
#define CHECK(c, ...) do { if (!(c)) { __atomic_add_fetch(&bad, 1, __ATOMIC_SEQ_CST); printf("FAIL " __VA_ARGS__); printf("  (egl 0x%x gl 0x%x)\n", eglGetError(), glGetError()); } } while (0)
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }

static GLuint program(void)
{
	const char *vs = "attribute vec2 p; uniform vec4 box; void main(){ gl_Position=vec4(box.xy+p*box.zw,0.,1.); }";
	const char *fs = "precision mediump float; uniform vec4 c; uniform float k; void main(){ gl_FragColor=c*k; }";
	GLuint a = glCreateShader(GL_VERTEX_SHADER), b = glCreateShader(GL_FRAGMENT_SHADER), p = glCreateProgram();
	GLint ok;
	glShaderSource(a, 1, &vs, NULL); glCompileShader(a);
	glShaderSource(b, 1, &fs, NULL); glCompileShader(b);
	glAttachShader(p, a); glAttachShader(p, b); glBindAttribLocation(p, 0, "p"); glLinkProgram(p);
	glGetProgramiv(p, GL_LINK_STATUS, &ok);
	CHECK(ok, "link");
	return p;
}

static void *work(void *arg)
{
	int id = (long)arg, wrong = 0;
	static const EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
	static const float quad[] = { 0, 0, 1, 0, 0, 1, 1, 1 };
	PFNEGLCREATEIMAGEKHRPROC mk = (void *)eglGetProcAddress("eglCreateImageKHR");
	PFNGLEGLIMAGETARGETTEXTURE2DOESPROC tt = (void *)eglGetProcAddress("glEGLImageTargetTexture2DOES");
	EGLContext x = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ca);
	uint32_t stride;
	void *data;
	unsigned seed = 7 + id;
	double draw = 0, cpu = 0, t;

	CHECK(eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, x), "surfaceless context");
	if (!id) printf("%s, %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
	struct gbm_bo *bo = gbm_bo_create(gbm, W, H, GBM_FORMAT_ARGB8888, GBM_BO_USE_RENDERING);
	CHECK(bo, "gbm_bo_create");
	if (!bo) return NULL;
	EGLint at[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_LINUX_DRM_FOURCC_EXT, GBM_FORMAT_ARGB8888, EGL_DMA_BUF_PLANE0_FD_EXT, gbm_bo_get_fd(bo),
		EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0, EGL_DMA_BUF_PLANE0_PITCH_EXT, gbm_bo_get_stride(bo),
		EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, 0, EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, 0, EGL_NONE };
	EGLImageKHR im = mk(dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, at);
	CHECK(im, "image from the buffer");
	GLuint tex, fb, p = program();
	glGenTextures(1, &tex); glBindTexture(GL_TEXTURE_2D, tex); tt(GL_TEXTURE_2D, im);
	glGenFramebuffers(1, &fb); glBindFramebuffer(GL_FRAMEBUFFER, fb);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
	CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "framebuffer");
	glViewport(0, 0, W, H);
	glUseProgram(p); glVertexAttribPointer(0, 2, GL_FLOAT, 0, 0, quad); glEnableVertexAttribArray(0);
	/* the chip draws, the processor reads and scribbles over it, again and again: old data in the caches would show */
	for (int f = 0; f < pictures; f++) {
		int c[4], x0 = rand_r(&seed) % (W / 2), y0 = rand_r(&seed) % (H / 2), w = 1 + rand_r(&seed) % (W / 2), h = 1 + rand_r(&seed) % (H / 2);
		int bg[3] = { rand_r(&seed) & 255, rand_r(&seed) & 255, rand_r(&seed) & 255 };
		for (int i = 0; i < 3; i++) c[i] = rand_r(&seed) & 254;
		t = now();
		glClearColor(bg[0] / 255.f, bg[1] / 255.f, bg[2] / 255.f, 1.f);
		glClear(GL_COLOR_BUFFER_BIT);
		glUniform4f(glGetUniformLocation(p, "box"), x0 * 2.f / W - 1, y0 * 2.f / H - 1, w * 2.f / W, h * 2.f / H);
		glUniform4f(glGetUniformLocation(p, "c"), c[0] / 510.f, c[1] / 510.f, c[2] / 510.f, .5f);
		glUniform1f(glGetUniformLocation(p, "k"), 2.f);
		glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
		glFinish();
		draw += now() - t; t = now();
		unsigned char *m = gbm_bo_map(bo, 0, 0, W, H, GBM_BO_TRANSFER_READ_WRITE, &stride, &data);
		if (getenv("EVICT")) evict();
		for (int y = 0; y < H; y++)
			for (int i = 0; i < W; i++) {
				int in = i >= x0 && i < x0 + w && y >= y0 && y < y0 + h, *e = in ? c : bg;
				unsigned char *q = m + y * stride + i * 4;
				if (abs(q[0] - e[2]) > 1 || abs(q[1] - e[1]) > 1 || abs(q[2] - e[0]) > 1 || q[3] != 255) wrong++;
			}
		for (int y = f % 7; y < H; y += 7) memset(m + y * stride, f, W * 4);
		if (getenv("EVICT")) evict();
		gbm_bo_unmap(bo, data);
		cpu += now() - t;
	}
	CHECK(!wrong, "%d wrong pixels in thread %d", wrong, id);
	/* functions with decimal numbers, asked back from the driver */
	float v[4] = { 0 };
	glBlendColor(.25f, .5f, .75f, 1.f); glGetFloatv(GL_BLEND_COLOR, v);
	CHECK(fabsf(v[0] - .25f) < .01f && fabsf(v[2] - .75f) < .01f, "glBlendColor %f %f", v[0], v[2]);
	glDepthRangef(.25f, .5f); glGetFloatv(GL_DEPTH_RANGE, v);
	CHECK(v[0] == .25f && v[1] == .5f, "glDepthRangef %f %f", v[0], v[1]);
	glLineWidth(3.f); glGetFloatv(GL_LINE_WIDTH, v); CHECK(v[0] == 3.f, "glLineWidth %f", v[0]);
	glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); GLint n; glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &n);
	CHECK(n == GL_NEAREST, "glTexParameterf 0x%x", n);
	CHECK(!glGetError(), "GL error");
	printf("thread %d: draw %.1f ms, processor checks %.1f ms a picture\n", id, draw / pictures, cpu / pictures);
	eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	eglDestroyContext(dpy, x);
	gbm_bo_destroy(bo);
	return NULL;
}

int main(int c, char **v)
{
	int threads = c > 1 ? atoi(v[1]) : 2, fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
	PFNEGLGETPLATFORMDISPLAYEXTPROC gpd = (void *)eglGetProcAddress("eglGetPlatformDisplayEXT");
	static const EGLint ca[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_RED_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE };
	EGLint ma, mi, n = 0;
	pthread_t th[8];

	if (c > 2) pictures = atoi(v[2]);
	if (threads < 1 || threads > 8 || pictures < 1) return 2;
	alarm(20 + pictures / 10); /* a chip that does not answer must not keep the caller waiting: ends the program */

	setvbuf(stdout, NULL, _IOLBF, 0);
	CHECK(strstr(eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS), "EGL_KHR_platform_gbm"), "client extensions");
	gbm = gbm_create_device(fd);
	CHECK(gbm, "gbm_create_device");
	dpy = gpd(EGL_PLATFORM_GBM_KHR, gbm, NULL);
	CHECK(dpy && eglInitialize(dpy, &ma, &mi), "eglInitialize");
	if (bad) return 1;
	eglBindAPI(EGL_OPENGL_ES_API);
	CHECK(eglChooseConfig(dpy, ca, &cfg, 1, &n) && n, "eglChooseConfig");
	PFNEGLQUERYDMABUFFORMATSEXTPROC qf = (void *)eglGetProcAddress("eglQueryDmaBufFormatsEXT");
	PFNEGLQUERYDMABUFMODIFIERSEXTPROC qm = (void *)eglGetProcAddress("eglQueryDmaBufModifiersEXT");
	EGLint fm[64], nf = 0;
	if (qf && qf(dpy, 64, fm, &nf))
		for (int i = 0; i < nf; i++) {
			EGLuint64KHR mod[16]; EGLBoolean ext[16]; EGLint nm = 0;
			if (qm) qm(dpy, fm[i], 16, mod, ext, &nm);
			printf("%.4s:", (char *)&fm[i]);
			for (int j = 0; j < nm; j++) printf("%llx%s ", (unsigned long long)mod[j], ext[j] ? "x" : "");
		}
	printf("\n");
	for (long i = 0; i < threads; i++) pthread_create(&th[i], NULL, work, (void *)i);
	for (int i = 0; i < threads; i++) pthread_join(th[i], NULL);
	printf(bad ? "%d FAILED\n" : "all passed\n", bad);
	return !!bad;
}
