/* Decodes H.264 with MediaTek's OpenMAX component through libhybris.
 * omxdec FILE.au W H LOOPS [SAVE_FRAME OUT.yuv]; VERBOSE=1 prints the component's own log. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#include "OMX_Core.h"
#include "OMX_Component.h"
#include "OMX_Video.h"
void *android_dlopen(const char *, int);
void *android_dlsym(void *, const char *);
const char *android_dlerror(void);
typedef void *(*hook_cb)(const char *, const char *);
void hybris_set_hook_callback(hook_cb);

static int verbose;
static int log_print(int prio, const char *tag, const char *fmt, ...)
{
	if (prio < (verbose ? 2 : 6)) return 0;
	char b[600]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof(b), fmt, ap); va_end(ap);
	fprintf(stderr, "  [%c %s] %s\n", "??VDIWEF"[prio & 7], tag ? tag : "", b);
	return 1;
}
static const char *path(const char *p, char *b)
{
	if (strncmp(p, "/vendor/", 8) && strncmp(p, "/system/", 8)) { if (verbose) fprintf(stderr, "  [open] %s\n", p); return p; }
	snprintf(b, 300, "/data/hybris%s", p); if (verbose) fprintf(stderr, "  [open] %s\n", b); return b;
}
static FILE *my_fopen(const char *p, const char *m) { char b[300]; return fopen(path(p, b), m); }
static int my_open(const char *p, int fl, ...)
{ char b[300]; va_list ap; va_start(ap, fl); int mode = va_arg(ap, int); va_end(ap); int r = open(path(p, b), fl, mode); if (r < 0 && verbose) perror("    failed"); return r; }
static int my_open2(const char *p, int fl) { return my_open(p, fl, 0); }
static void *hook(const char *sym, const char *who)
{
	(void)who;
	if (!strcmp(sym, "__android_log_print")) return (void *)log_print;
	if (!strcmp(sym, "fopen")) return (void *)my_fopen;
	if (!strcmp(sym, "open")) return (void *)my_open;
	if (!strcmp(sym, "__open_2")) return (void *)my_open2;
	return NULL;
}
static void where(const char *what, unsigned long a)
{
	FILE *f = fopen("/proc/self/maps", "r"); char l[400];
	while (f && fgets(l, sizeof(l), f)) {
		unsigned long s, e, o; char n[300] = "";
		if (sscanf(l, "%lx-%lx %*s %lx %*s %*s %299s", &s, &e, &o, n) >= 3 && a >= s && a < e)
			fprintf(stderr, "  %-5s %s + 0x%lx\n", what, n[0] ? n : "anon", a - s + o);
	}
	if (f) fclose(f);
}
static void crash(int sig, siginfo_t *si, void *uc)
{
	mcontext_t *m = &((ucontext_t *)uc)->uc_mcontext; unsigned long *sp = (void *)m->arm_sp;
	fprintf(stderr, "\nCRASH signal %d at %p\n", sig, si->si_addr);
	where("pc", m->arm_pc); where("lr", m->arm_lr);
	for (int i = 0; i < 80; i++) if (sp[i] & 1) { char b[12]; snprintf(b, 12, "sp%d", i); where(b, sp[i]); }
	_exit(9);
}

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
#define MAXB 40
static OMX_BUFFERHEADERTYPE *in[MAXB], *out[MAXB], *infree[MAXB], *outq[MAXB];
static int nin, nout, ninfree, noutq, state = -1, settings, failed, port_off, port_on, flushed;
static OMX_ERRORTYPE on_event(OMX_HANDLETYPE h, OMX_PTR d, OMX_EVENTTYPE e, OMX_U32 a, OMX_U32 b, OMX_PTR p)
{
	(void)h; (void)d; (void)p;
	pthread_mutex_lock(&mu);
	if (verbose || e == OMX_EventError) fprintf(stderr, "event %d %#lx %#lx\n", e, (long)a, (long)b);
	if (e == OMX_EventCmdComplete && a == OMX_CommandStateSet) state = b;
	if (e == OMX_EventCmdComplete && a == OMX_CommandPortDisable) port_off = 1;
	if (e == OMX_EventCmdComplete && a == OMX_CommandPortEnable) port_on = 1;
	if (e == OMX_EventCmdComplete && a == OMX_CommandFlush) flushed++;
	if (e == OMX_EventPortSettingsChanged && a == 1 && (b == 0 || b == OMX_IndexParamPortDefinition)) settings = 1;
	if (e == OMX_EventError) failed = a;
	pthread_cond_broadcast(&cv); pthread_mutex_unlock(&mu);
	return OMX_ErrorNone;
}
static OMX_ERRORTYPE on_empty(OMX_HANDLETYPE h, OMX_PTR d, OMX_BUFFERHEADERTYPE *b)
{ (void)h; (void)d; pthread_mutex_lock(&mu); infree[ninfree++] = b; pthread_cond_broadcast(&cv); pthread_mutex_unlock(&mu); return 0; }
static OMX_ERRORTYPE on_fill(OMX_HANDLETYPE h, OMX_PTR d, OMX_BUFFERHEADERTYPE *b)
{ (void)h; (void)d; pthread_mutex_lock(&mu); outq[noutq++] = b; pthread_cond_broadcast(&cv); pthread_mutex_unlock(&mu); return 0; }

#define INIT(x) do { memset(&(x), 0, sizeof(x)); (x).nSize = sizeof(x); (x).nVersion.s.nVersionMajor = 1; } while (0)
#define TRY(x) do { OMX_ERRORTYPE r_ = (x); if (verbose || r_) fprintf(stderr, "%s -> %#x\n", #x, r_); if (r_) return 1; } while (0)
static int wait_for(int *what, int val, const char *name)
{
	struct timespec t; clock_gettime(CLOCK_REALTIME, &t); t.tv_sec += 5;
	pthread_mutex_lock(&mu);
	int r = 0; while (*what != val && !r) r = pthread_cond_timedwait(&cv, &mu, &t);
	pthread_mutex_unlock(&mu);
	if (r) fprintf(stderr, "timed out waiting for %s\n", name);
	return r;
}
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

static OMX_HANDLETYPE h;
static OMX_PARAM_PORTDEFINITIONTYPE pd;
static int portdef(int port)
{
	INIT(pd); pd.nPortIndex = port;
	TRY(OMX_GetParameter(h, OMX_IndexParamPortDefinition, &pd));
	fprintf(stderr, "port %d: %u buffers of %u, %ux%u stride %d slice %u colour %#x\n", port, (unsigned)pd.nBufferCountActual,
		(unsigned)pd.nBufferSize, (unsigned)pd.format.video.nFrameWidth, (unsigned)pd.format.video.nFrameHeight,
		(int)pd.format.video.nStride, (unsigned)pd.format.video.nSliceHeight, pd.format.video.eColorFormat);
	return 0;
}
static int alloc(int port, OMX_BUFFERHEADERTYPE **b, int *n)
{
	*n = pd.nBufferCountActual;
	for (int i = 0; i < *n; i++) TRY(OMX_AllocateBuffer(h, &b[i], port, NULL, pd.nBufferSize));
	return 0;
}
int main(int c, char **v)
{
	static char stk[65536]; stack_t ss = { .ss_sp = stk, .ss_size = sizeof(stk) };
	struct sigaction sa = { .sa_sigaction = crash, .sa_flags = SA_SIGINFO | SA_ONSTACK };
	sigaltstack(&ss, NULL);
	int sigs[] = { SIGSEGV, SIGBUS, SIGILL, SIGABRT, SIGALRM }; for (int i = 0; i < 5; i++) sigaction(sigs[i], &sa, NULL);
	alarm(30); setvbuf(stderr, NULL, _IONBF, 0);
	if (c < 5) return 2;
	verbose = getenv("VERBOSE") != NULL;
	int W = atoi(v[2]), H = atoi(v[3]), loops = atoi(v[4]), save = c > 6 ? atoi(v[5]) : -1;
	FILE *f = fopen(v[1], "rb"); fseek(f, 0, SEEK_END); long fl = ftell(f); rewind(f);
	unsigned char *data = malloc(fl); if (fread(data, 1, fl, f) != (size_t)fl) return 2; fclose(f);
	hybris_set_hook_callback(hook);
	void *core = android_dlopen("libMtkOmxCore.so", RTLD_NOW);
	if (!core) { fprintf(stderr, "%s\n", android_dlerror()); return 1; }
	OMX_ERRORTYPE (*init)(void) = android_dlsym(core, "Mtk_OMX_Init");
	OMX_ERRORTYPE (*get)(OMX_HANDLETYPE *, OMX_STRING, OMX_PTR, OMX_CALLBACKTYPE *) = android_dlsym(core, "Mtk_OMX_GetHandle");
	OMX_ERRORTYPE (*put)(OMX_HANDLETYPE) = android_dlsym(core, "Mtk_OMX_FreeHandle");
	static OMX_CALLBACKTYPE cb = { on_event, on_empty, on_fill };
	TRY(init());
	TRY(get(&h, "OMX.MTK.VIDEO.DECODER.AVC", NULL, &cb));
	OMX_PARAM_COMPONENTROLETYPE role; INIT(role); strcpy((char *)role.cRole, "video_decoder.avc");
	OMX_ERRORTYPE e = OMX_SetParameter(h, OMX_IndexParamStandardComponentRole, &role); if (e) fprintf(stderr, "role: %#x\n", e);
	for (int p = 0; p < 2; p++) {
		if (portdef(p)) return 1;
		pd.format.video.nFrameWidth = W; pd.format.video.nFrameHeight = H;
		if (p) { pd.format.video.nStride = W; pd.format.video.nSliceHeight = H; pd.format.video.eColorFormat = OMX_COLOR_FormatYUV420Planar; }
		else pd.format.video.eCompressionFormat = OMX_VIDEO_CodingAVC;
		e = OMX_SetParameter(h, OMX_IndexParamPortDefinition, &pd); if (e) fprintf(stderr, "set port %d: %#x\n", p, e);
	}
	TRY(OMX_SendCommand(h, OMX_CommandStateSet, OMX_StateIdle, NULL));
	if (portdef(0) || alloc(0, in, &nin) || portdef(1) || alloc(1, out, &nout)) return 1;
	if (wait_for(&state, OMX_StateIdle, "idle")) return 1;
	TRY(OMX_SendCommand(h, OMX_CommandStateSet, OMX_StateExecuting, NULL));
	if (wait_for(&state, OMX_StateExecuting, "executing")) return 1;
	pthread_mutex_lock(&mu); for (int i = 0; i < nin; i++) infree[ninfree++] = in[i]; pthread_mutex_unlock(&mu);
	for (int i = 0; i < nout; i++) TRY(OMX_FillThisBuffer(h, out[i]));

	long pos = 0; int loop = 0, sent = 0, got = 0, eos = 0, idle = 0;
	double t0 = now(); struct rusage r0, r1; getrusage(RUSAGE_SELF, &r0);
	while (!eos && !failed) {
		pthread_mutex_lock(&mu);
		if (!settings && !noutq && (!ninfree || loop > loops)) {
			struct timespec t; clock_gettime(CLOCK_REALTIME, &t); t.tv_sec += 1;
			if (pthread_cond_timedwait(&cv, &mu, &t) && ++idle > 4) { fprintf(stderr, "stuck: sent %d got %d\n", sent, got); failed = 1; }
		}
		OMX_BUFFERHEADERTYPE *i = ninfree && loop <= loops ? infree[--ninfree] : NULL;
		OMX_BUFFERHEADERTYPE *o = noutq ? outq[0] : NULL;
		if (o) memmove(outq, outq + 1, --noutq * sizeof(*outq));
		int change = settings; settings = 0;
		pthread_mutex_unlock(&mu);
		if (i) {
			i->nOffset = 0; i->nFlags = OMX_BUFFERFLAG_ENDOFFRAME; i->nTimeStamp = (OMX_TICKS)sent * 33333; i->nFilledLen = 0;
			if (loop == loops) { i->nFlags |= OMX_BUFFERFLAG_EOS; loop++; }
			else {
				unsigned n; memcpy(&n, data + pos, 4); if (n > i->nAllocLen) { fprintf(stderr, "frame too big\n"); return 1; }
				memcpy(i->pBuffer, data + pos + 4, n); i->nFilledLen = n;
				if (pos == 0) i->nFlags |= OMX_BUFFERFLAG_CODECCONFIG; else sent++;
				pos += 4 + n; if (pos >= fl) { pos = 0; loop++; }
			}
			TRY(OMX_EmptyThisBuffer(h, i));
		}
		if (o) {
			idle = 0;
			if (o->nFilledLen) {
				if (got == save) { FILE *g = fopen(v[6], "wb"); fwrite(o->pBuffer + o->nOffset, 1, o->nFilledLen, g); fclose(g);
					fprintf(stderr, "saved frame %d, %u bytes\n", got, (unsigned)o->nFilledLen); }
				got++;
			}
			if (got <= 6) fprintf(stderr, "frame %d: flags %#x time %lld filled %u\n", got, (unsigned)o->nFlags, (long long)o->nTimeStamp, (unsigned)o->nFilledLen);
			if ((o->nFlags & OMX_BUFFERFLAG_EOS) && loop > loops && (!o->nFilledLen || got >= sent)) eos = 1;
			else if (!change) { o->nFilledLen = 0; o->nFlags = 0; TRY(OMX_FillThisBuffer(h, o)); }
		}
		if (change) {
			fprintf(stderr, "output format changed\n"); port_off = port_on = 0;
			TRY(OMX_SendCommand(h, OMX_CommandPortDisable, 1, NULL));
			usleep(100000);
			for (int k = 0; k < nout; k++) TRY(OMX_FreeBuffer(h, 1, out[k]));
			if (wait_for(&port_off, 1, "port off")) return 1;
			pthread_mutex_lock(&mu); noutq = 0; pthread_mutex_unlock(&mu);
			TRY(OMX_SendCommand(h, OMX_CommandPortEnable, 1, NULL));
			if (portdef(1) || alloc(1, out, &nout) || wait_for(&port_on, 1, "port on")) return 1;
			for (int k = 0; k < nout; k++) TRY(OMX_FillThisBuffer(h, out[k]));
		}
	}
	double t = now() - t0; getrusage(RUSAGE_SELF, &r1);
	double cpu = (r1.ru_utime.tv_sec - r0.ru_utime.tv_sec) + (r1.ru_stime.tv_sec - r0.ru_stime.tv_sec)
		+ (r1.ru_utime.tv_usec - r0.ru_utime.tv_usec + r1.ru_stime.tv_usec - r0.ru_stime.tv_usec) / 1e6;
	fprintf(stderr, "RESULT sent %d, decoded %d in %.2f s = %.1f frames/s, CPU %.1f ms per frame%s\n", sent, got, t, got / t,
		got ? cpu * 1000 / got : 0, failed ? ", FAILED" : "");
	portdef(1);
	OMX_SendCommand(h, OMX_CommandStateSet, OMX_StateIdle, NULL); wait_for(&state, OMX_StateIdle, "idle");
	OMX_SendCommand(h, OMX_CommandStateSet, OMX_StateLoaded, NULL);
	for (int k = 0; k < nin; k++) OMX_FreeBuffer(h, 0, in[k]);
	for (int k = 0; k < nout; k++) OMX_FreeBuffer(h, 1, out[k]);
	wait_for(&state, OMX_StateLoaded, "loaded"); put(h);
	fprintf(stderr, "closed\n");
	return failed != 0;
}
