/*
 * tantraos-vdecd: decodes one video with the phone's hardware decoder.
 *
 * systemd starts one for each connection to /run/tantraos-vdec.sock
 * (vdec-proto.h), with the socket as fd 0. It loads MediaTek's OpenMAX
 * component from the phone's own firmware with libhybris; apps never touch the
 * drivers, and a crash in the maker's library ends one video only.
 *
 * MediaTek's threads only put things on the queues below; everything else
 * happens in the main thread.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <OMX_Component.h>
#include <OMX_Core.h>
#include <OMX_Video.h>

#include "vdec-proto.h"

/* libhybris */
void *android_dlopen(const char *, int);
void *android_dlsym(void *, const char *);
const char *android_dlerror(void);
void hybris_set_hook_callback(void *(*)(const char *, const char *));

#define SOCK 0
#define MAXB 40
#define IN_SLOTS 4
#define IN_SIZE (1 << 20)	/* one compressed picture */
#define OUT_SPARE 4		/* frames the app may hold on to */

static const char *root = "/usr/lib/hybris";
static int verbose;

static void die(const char *fmt, ...)
{
	struct vdec_msg m = { .type = VDEC_ERROR };
	va_list ap;
	va_start(ap, fmt);
	fprintf(stderr, "tantraos-vdecd: ");
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
	send(SOCK, &m, sizeof(m), MSG_NOSIGNAL | MSG_DONTWAIT);
	_exit(1);	/* the kernel gives the decoder's memory back */
}

/* ---- what the maker's libraries get instead of Android ---- */

static int log_print(int prio, const char *tag, const char *fmt, ...)
{
	va_list ap;
	if (prio < (verbose ? 3 : 6))
		return 0;
	fprintf(stderr, "[%s] ", tag ? tag : "");
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	return 1;
}

/* Android's folders are in the hybris folder. */
static const char *path(const char *p, char *b, size_t n)
{
	if (strncmp(p, "/vendor/", 8) && strncmp(p, "/system/", 8))
		return p;
	snprintf(b, n, "%s%s", root, p);
	return b;
}

static FILE *hook_fopen(const char *p, const char *mode)
{
	char b[300];
	return fopen(path(p, b, sizeof(b)), mode);
}

static int hook_open(const char *p, int flags, ...)
{
	char b[300];
	mode_t mode = 0;
	if (flags & (O_CREAT | O_TMPFILE)) {
		va_list ap;
		va_start(ap, flags);
		mode = va_arg(ap, int);
		va_end(ap);
	}
	return open(path(p, b, sizeof(b)), flags, mode);
}

static int hook_open_2(const char *p, int flags)
{
	return hook_open(p, flags);
}

static void *hook(const char *symbol, const char *requester)
{
	(void)requester;
	if (!strcmp(symbol, "__android_log_print"))
		return log_print;
	if (!strcmp(symbol, "fopen"))
		return hook_fopen;
	if (!strcmp(symbol, "open"))
		return hook_open;
	if (!strcmp(symbol, "__open_2"))
		return hook_open_2;
	return NULL;
}

/* ---- the OpenMAX component ---- */

struct queue {
	OMX_BUFFERHEADERTYPE *b[MAXB];
	int n;
};

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv;
static struct queue in_free, out_done;
static OMX_BUFFERHEADERTYPE *in[MAXB], *out[MAXB];
static int nin, nout, state = -1, settings, failed, port_off, port_on, flushed;
static int wake = -1;
static OMX_HANDLETYPE h;
static OMX_PARAM_PORTDEFINITIONTYPE pd;

static void signal_main(void)	/* mu is held */
{
	uint64_t one = 1;
	pthread_cond_broadcast(&cv);
	if (write(wake, &one, sizeof(one)) < 0) { /* already awake */ }
}

static OMX_BUFFERHEADERTYPE *take(struct queue *q)
{
	OMX_BUFFERHEADERTYPE *b = NULL;
	pthread_mutex_lock(&mu);
	if (q->n) {
		b = q->b[0];
		memmove(q->b, q->b + 1, --q->n * sizeof(q->b[0]));
	}
	pthread_mutex_unlock(&mu);
	return b;
}

static void put(struct queue *q, OMX_BUFFERHEADERTYPE *b)
{
	pthread_mutex_lock(&mu);
	if (q->n < MAXB)
		q->b[q->n++] = b;
	signal_main();
	pthread_mutex_unlock(&mu);
}

static OMX_ERRORTYPE on_event(OMX_HANDLETYPE c, OMX_PTR d, OMX_EVENTTYPE e, OMX_U32 a, OMX_U32 b, OMX_PTR p)
{
	(void)c, (void)d, (void)p;
	pthread_mutex_lock(&mu);
	if (e == OMX_EventError)
		failed = a ? (int)a : -1;
	else if (e == OMX_EventPortSettingsChanged && a == 1 && (!b || b == OMX_IndexParamPortDefinition))
		settings = 1;
	else if (e == OMX_EventCmdComplete && a == OMX_CommandStateSet)
		state = b;
	else if (e == OMX_EventCmdComplete && a == OMX_CommandPortDisable)
		port_off = 1;
	else if (e == OMX_EventCmdComplete && a == OMX_CommandPortEnable)
		port_on = 1;
	else if (e == OMX_EventCmdComplete && a == OMX_CommandFlush)
		flushed++;
	signal_main();
	pthread_mutex_unlock(&mu);
	return OMX_ErrorNone;
}

static OMX_ERRORTYPE on_empty(OMX_HANDLETYPE c, OMX_PTR d, OMX_BUFFERHEADERTYPE *b)
{
	(void)c, (void)d;
	put(&in_free, b);
	return OMX_ErrorNone;
}

static OMX_ERRORTYPE on_fill(OMX_HANDLETYPE c, OMX_PTR d, OMX_BUFFERHEADERTYPE *b)
{
	(void)c, (void)d;
	put(&out_done, b);
	return OMX_ErrorNone;
}

static void wait_for(int *what, int val, const char *name)
{
	struct timespec t;
	int r = 0;
	clock_gettime(CLOCK_MONOTONIC, &t);
	t.tv_sec += 3;
	pthread_mutex_lock(&mu);
	while (*what < val && !failed && !r)
		r = pthread_cond_timedwait(&cv, &mu, &t);
	int f = failed;
	pthread_mutex_unlock(&mu);
	if (r || f)
		die("%s: %s (%#x)", name, r ? "no answer" : "error", f);
}

static void check(OMX_ERRORTYPE r, const char *what)
{
	if (r)
		die("%s: %#x", what, r);
}

#define INIT(x) do { memset(&(x), 0, sizeof(x)); (x).nSize = sizeof(x); (x).nVersion.s.nVersionMajor = 1; } while (0)

static void get_port(int port)
{
	INIT(pd);
	pd.nPortIndex = port;
	check(OMX_GetParameter(h, OMX_IndexParamPortDefinition, &pd), "port definition");
	if (pd.nBufferCountActual > MAXB)
		die("port %d wants %u buffers", port, (unsigned)pd.nBufferCountActual);
}

static void alloc_port(int port, OMX_BUFFERHEADERTYPE **b, int *n)
{
	*n = pd.nBufferCountActual;
	for (int i = 0; i < *n; i++)
		check(OMX_AllocateBuffer(h, &b[i], port, NULL, pd.nBufferSize), "allocate buffer");
}

static void fill(OMX_BUFFERHEADERTYPE *b)
{
	b->nFilledLen = b->nOffset = b->nFlags = 0;
	check(OMX_FillThisBuffer(h, b), "fill buffer");
}

/* ---- the app's side ---- */

static struct { uint8_t *mem; uint32_t queued[IN_SLOTS], size[IN_SLOTS]; int64_t pts[IN_SLOTS]; int n; } I;
static struct { uint8_t *mem; size_t len, size; int n, used[MAXB]; uint32_t id; } O;
static int draining, eos_sent;
static int64_t last_pts;
static struct timespec drain_since;

static void tell(struct vdec_msg *m, int fd)
{
	struct iovec v = { m, sizeof(*m) };
	union { struct cmsghdr c; char b[CMSG_SPACE(sizeof(int))]; } u;
	struct msghdr mh = { .msg_iov = &v, .msg_iovlen = 1 };
	if (fd >= 0) {
		memset(&u, 0, sizeof(u));
		mh.msg_control = u.b;
		mh.msg_controllen = sizeof(u.b);
		u.c.cmsg_level = SOL_SOCKET;
		u.c.cmsg_type = SCM_RIGHTS;
		u.c.cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(&u.c), &fd, sizeof(int));
	}
	if (sendmsg(SOCK, &mh, MSG_NOSIGNAL) < 0)
		_exit(0);	/* the app is gone */
}

static uint8_t *shared(size_t len, int *fd)
{
	*fd = memfd_create("video", MFD_CLOEXEC | MFD_ALLOW_SEALING);
	/* sealed: the app cannot shrink it under us */
	if (*fd < 0 || ftruncate(*fd, len) < 0 || fcntl(*fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) < 0)
		die("shared memory: %m");
	uint8_t *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, *fd, 0);
	if (p == MAP_FAILED)
		die("map: %m");
	return p;
}

static void send_format(void)
{
	int fd;
	const OMX_VIDEO_PORTDEFINITIONTYPE *v = &pd.format.video;
	struct vdec_msg m = { .type = VDEC_FORMAT, .width = v->nFrameWidth, .height = v->nFrameHeight,
			      .stride = v->nStride, .slice = v->nSliceHeight };
	if (v->eColorFormat != OMX_COLOR_FormatYUV420Planar || v->nStride < (OMX_S32)v->nFrameWidth ||
	    v->nSliceHeight < v->nFrameHeight || v->nFrameWidth > VDEC_MAX_W || v->nFrameHeight > VDEC_MAX_H)
		die("unexpected frame format %#x %ux%u", v->eColorFormat, (unsigned)v->nFrameWidth, (unsigned)v->nFrameHeight);
	if (O.mem)
		munmap(O.mem, O.len);
	O.size = ((size_t)m.stride * m.slice * 3 / 2 + 4095) & ~4095u;
	O.n = nout / 2 + OUT_SPARE;
	O.len = O.size * O.n;
	O.id++;
	memset(O.used, 0, sizeof(O.used));
	O.mem = shared(O.len, &fd);
	m.size = O.size;
	m.slots = O.n;
	m.pool = O.id;
	tell(&m, fd);
	close(fd);
}

/* Decoded frames to the app, as long as it has room. */
static void deliver(void)
{
	for (;;) {
		int s = 0;
		while (s < O.n && O.used[s])
			s++;
		if (O.mem && s == O.n)
			return;
		OMX_BUFFERHEADERTYPE *b = take(&out_done);
		if (!b)
			return;
		size_t len = b->nFilledLen;
		if (len && O.mem) {
			struct vdec_msg m = { .type = VDEC_FRAME, .slot = s, .pool = O.id, .pts = b->nTimeStamp };
			memcpy(O.mem + s * O.size, b->pBuffer + b->nOffset, len < O.size ? len : O.size);
			O.used[s] = 1;
			tell(&m, -1);
		}
		/* a frame's flags are garbage: they mean something only after the end was sent */
		int end = eos_sent && !len && (b->nFlags & OMX_BUFFERFLAG_EOS);
		fill(b);
		if (end)
			eos_sent = 2;
	}
}

static void reconfigure(void)
{
	/* the old size's frames first; without room they are lost, not the video */
	deliver();
	port_off = port_on = 0;
	check(OMX_SendCommand(h, OMX_CommandPortDisable, 1, NULL), "port off");
	/* the component gives its buffers back before it can let go of them */
	for (int k = 0; k < 100; k++) {
		pthread_mutex_lock(&mu);
		int n = out_done.n;
		pthread_mutex_unlock(&mu);
		if (n >= nout)
			break;
		usleep(2000);
	}
	pthread_mutex_lock(&mu);
	out_done.n = 0;
	pthread_mutex_unlock(&mu);
	for (int k = 0; k < nout; k++)
		check(OMX_FreeBuffer(h, 1, out[k]), "free buffer");
	wait_for(&port_off, 1, "port off");
	check(OMX_SendCommand(h, OMX_CommandPortEnable, 1, NULL), "port on");
	get_port(1);
	alloc_port(1, out, &nout);
	wait_for(&port_on, 1, "port on");
	send_format();
	for (int k = 0; k < nout; k++)
		fill(out[k]);
}

/* The app's pictures to the decoder, as long as it has room. */
static void feed(void)
{
	while (I.n) {
		OMX_BUFFERHEADERTYPE *b = take(&in_free);
		if (!b)
			return;
		uint32_t s = I.queued[0], size = I.size[0];
		if (size > b->nAllocLen)
			die("a picture of %u bytes", size);
		memcpy(b->pBuffer, I.mem + s * IN_SIZE, size);
		b->nFilledLen = size;
		b->nOffset = 0;
		b->nTimeStamp = last_pts = I.pts[0];
		b->nFlags = OMX_BUFFERFLAG_ENDOFFRAME;
		I.n--;
		memmove(I.queued, I.queued + 1, I.n * sizeof(I.queued[0]));
		memmove(I.size, I.size + 1, I.n * sizeof(I.size[0]));
		memmove(I.pts, I.pts + 1, I.n * sizeof(I.pts[0]));
		check(OMX_EmptyThisBuffer(h, b), "input");
		tell(&(struct vdec_msg){ .type = VDEC_INPUT_FREE, .slot = s }, -1);
	}
	if (draining && !eos_sent) {
		OMX_BUFFERHEADERTYPE *b = take(&in_free);
		if (!b)
			return;
		b->nFilledLen = b->nOffset = 0;
		b->nTimeStamp = last_pts;
		b->nFlags = OMX_BUFFERFLAG_EOS;
		eos_sent = 1;
		check(OMX_EmptyThisBuffer(h, b), "end");
	}
}

/* Empties the decoder; it starts again with the next key frame. */
static void flush(void)
{
	while (I.n)
		tell(&(struct vdec_msg){ .type = VDEC_INPUT_FREE, .slot = I.queued[--I.n] }, -1);
	flushed = 0;
	check(OMX_SendCommand(h, OMX_CommandFlush, OMX_ALL, NULL), "flush");
	wait_for(&flushed, 2, "flush");
	for (OMX_BUFFERHEADERTYPE *b; (b = take(&out_done));)
		fill(b);
	draining = eos_sent = 0;
}

static void open_decoder(const struct vdec_msg *m)
{
	static OMX_CALLBACKTYPE cb = { on_event, on_empty, on_fill };
	static const char lib[] = "libMtkOmxCore.so";
	OMX_PARAM_COMPONENTROLETYPE role;

	if (m->type != VDEC_OPEN || m->slot != VDEC_H264 || m->size != VDEC_VERSION || !m->width || !m->height ||
	    m->width > VDEC_MAX_W || m->height > VDEC_MAX_H)
		die("cannot decode this");
	hybris_set_hook_callback(hook);
	void *core = android_dlopen(lib, RTLD_NOW);
	if (!core)
		die("%s", android_dlerror());
	OMX_ERRORTYPE (*init)(void) = android_dlsym(core, "Mtk_OMX_Init");
	OMX_ERRORTYPE (*get)(OMX_HANDLETYPE *, OMX_STRING, OMX_PTR, OMX_CALLBACKTYPE *) =
		android_dlsym(core, "Mtk_OMX_GetHandle");
	if (!init || !get)
		die("%s is not what was expected", lib);
	check(init(), "OpenMAX");
	check(get(&h, "OMX.MTK.VIDEO.DECODER.AVC", NULL, &cb), "decoder");
	INIT(role);
	strcpy((char *)role.cRole, "video_decoder.avc");
	OMX_SetParameter(h, OMX_IndexParamStandardComponentRole, &role);
	for (int p = 0; p < 2; p++) {
		get_port(p);
		pd.format.video.nFrameWidth = m->width;
		pd.format.video.nFrameHeight = m->height;
		if (p) {
			pd.format.video.nStride = m->width;
			pd.format.video.nSliceHeight = m->height;
			pd.format.video.eColorFormat = OMX_COLOR_FormatYUV420Planar;
		} else {
			pd.format.video.eCompressionFormat = OMX_VIDEO_CodingAVC;
		}
		check(OMX_SetParameter(h, OMX_IndexParamPortDefinition, &pd), "set port");
	}
	check(OMX_SendCommand(h, OMX_CommandStateSet, OMX_StateIdle, NULL), "idle");
	get_port(0);
	alloc_port(0, in, &nin);
	get_port(1);
	alloc_port(1, out, &nout);
	wait_for(&state, OMX_StateIdle, "idle");
	check(OMX_SendCommand(h, OMX_CommandStateSet, OMX_StateExecuting, NULL), "start");
	wait_for(&state, OMX_StateExecuting, "start");
	for (int i = 0; i < nin; i++)
		put(&in_free, in[i]);

	int fd;
	I.mem = shared(IN_SLOTS * IN_SIZE, &fd);
	tell(&(struct vdec_msg){ .type = VDEC_READY, .slots = IN_SLOTS, .size = IN_SIZE }, fd);
	close(fd);
	send_format();
	for (int i = 0; i < nout; i++)
		fill(out[i]);
}

static int message(void)
{
	struct vdec_msg m;
	ssize_t n = recv(SOCK, &m, sizeof(m), 0);
	if (n <= 0)
		return 0;
	if (n != sizeof(m))
		die("bad message");
	if (!h) {
		open_decoder(&m);
		return 1;
	}
	switch (m.type) {
	case VDEC_INPUT:
		if (m.slot >= IN_SLOTS || m.size > IN_SIZE || I.n >= IN_SLOTS)
			die("bad input");
		I.queued[I.n] = m.slot;
		I.size[I.n] = m.size;
		I.pts[I.n++] = m.pts;
		break;
	case VDEC_FRAME_FREE:
		if (m.pool == O.id && m.slot < (uint32_t)O.n)
			O.used[m.slot] = 0;
		break;
	case VDEC_FLUSH:
		flush();
		tell(&(struct vdec_msg){ .type = VDEC_FLUSHED }, -1);
		break;
	case VDEC_DRAIN:
		draining = 1;
		clock_gettime(CLOCK_MONOTONIC, &drain_since);
		break;
	default:
		die("bad message %u", m.type);
	}
	return 1;
}

int main(void)
{
	pthread_condattr_t ca;
	struct pollfd p[2];
	const char *e;

	if ((e = getenv("TANTRAOS_HYBRIS")))
		root = e;
	verbose = getenv("VERBOSE") != NULL;
	pthread_condattr_init(&ca);
	pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
	pthread_cond_init(&cv, &ca);
	wake = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
	p[0] = (struct pollfd){ .fd = SOCK, .events = POLLIN };
	p[1] = (struct pollfd){ .fd = wake, .events = POLLIN };
	for (;;) {
		uint64_t n;
		if (poll(p, 2, draining ? 100 : -1) < 0 && errno != EINTR)
			die("poll: %m");
		if (p[1].revents && read(wake, &n, sizeof(n)) < 0) { /* nothing new */ }
		if (p[0].revents && !message())
			_exit(0);	/* the app closed it: the kernel frees the decoder */
		if (!h)
			continue;
		pthread_mutex_lock(&mu);
		int f = failed, s = settings;
		settings = 0;
		pthread_mutex_unlock(&mu);
		if (f)
			die("the decoder failed: %#x", f);
		if (s)
			reconfigure();
		feed();
		deliver();
		if (draining) {
			struct timespec t;
			clock_gettime(CLOCK_MONOTONIC, &t);
			pthread_mutex_lock(&mu);
			int left = out_done.n;
			pthread_mutex_unlock(&mu);
			if (eos_sent == 2 || (!left && t.tv_sec - drain_since.tv_sec > 1)) {
				flush();
				tell(&(struct vdec_msg){ .type = VDEC_DRAINED }, -1);
			}
		}
	}
}
