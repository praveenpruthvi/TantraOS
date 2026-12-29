/*
 * GStreamer element "tantravdec": H.264 with the phone's hardware decoder,
 * through tantraos-vdecd (vdec-proto.h). Without the service (another phone,
 * the emulator) it fails to open and the next decoder is used.
 *
 * Frames are passed on without a copy, in the memory shared with the service.
 */
#include <gst/gst.h>
#include <gst/video/gstvideodecoder.h>
#include <gst/video/gstvideometa.h>
#include <gst/video/video.h>
#include <errno.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "vdec-proto.h"

GST_DEBUG_CATEGORY_STATIC(tantravdec_debug);
#define GST_CAT_DEFAULT tantravdec_debug

#define MAX_SLOTS 64

/* A connection: kept by the element and by every frame still in use. */
typedef struct {
	gint ref;
	int fd;
} Conn;

/* The frames' memory; it changes with the video's size. */
typedef struct {
	gint ref;
	Conn *conn;
	guint8 *mem;
	gsize len;
	guint32 id;
} Pool;

typedef struct {
	Pool *pool;
	guint32 slot;
} FrameRef;

typedef struct {
	GstVideoDecoder parent;
	Conn *conn;
	Pool *pool;
	guint8 *in_mem;
	gsize in_len, in_size;
	GThread *thread;
	GMutex lock;		/* the fields below */
	GCond cond;
	gboolean in_busy[MAX_SLOTS];
	guint in_slots;
	gboolean flushing, answered, failed;
	/* from the caps */
	GstVideoCodecState *input;
	guint nal_size;		/* avc: bytes of a NAL's length; 0 for byte-stream */
	GByteArray *headers;	/* avc: SPS and PPS, sent before the first picture */
	gboolean send_headers;
	GstVideoInfo info;
	gsize offset[GST_VIDEO_MAX_PLANES];
	gint stride[GST_VIDEO_MAX_PLANES];
	gsize frame_size;
} TantraVdec;

typedef struct { GstVideoDecoderClass parent_class; } TantraVdecClass;

GType tantra_vdec_get_type(void);
G_DEFINE_TYPE(TantraVdec, tantra_vdec, GST_TYPE_VIDEO_DECODER)
#define SELF(d) ((TantraVdec *)(d))

static GstStaticPadTemplate sink_t = GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS,
	GST_STATIC_CAPS("video/x-h264, stream-format=(string){ byte-stream, avc }, alignment=(string)au, "
			"profile=(string){ constrained-baseline, baseline, main, high, constrained-high, progressive-high }, "
			"width=(int)[ 16, 1920 ], height=(int)[ 16, 1088 ]"));
static GstStaticPadTemplate src_t = GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS,
	GST_STATIC_CAPS(GST_VIDEO_CAPS_MAKE("I420")));

/* ---- shared things ---- */

static void conn_unref(Conn *c)
{
	if (g_atomic_int_dec_and_test(&c->ref)) {
		close(c->fd);
		g_free(c);
	}
}

static void pool_unref(Pool *p)
{
	if (g_atomic_int_dec_and_test(&p->ref)) {
		munmap(p->mem, p->len);
		conn_unref(p->conn);
		g_free(p);
	}
}

static gboolean tell(Conn *c, struct vdec_msg *m)
{
	return send(c->fd, m, sizeof(*m), MSG_NOSIGNAL) == sizeof(*m);
}

static void frame_free(gpointer data)
{
	FrameRef *f = data;
	tell(f->pool->conn, &(struct vdec_msg){ .type = VDEC_FRAME_FREE, .slot = f->slot, .pool = f->pool->id });
	pool_unref(f->pool);
	g_free(f);
}

static gboolean hear(Conn *c, struct vdec_msg *m, int *fd)
{
	struct iovec v = { m, sizeof(*m) };
	union { struct cmsghdr c; char b[CMSG_SPACE(sizeof(int))]; } u;
	struct msghdr mh = { .msg_iov = &v, .msg_iovlen = 1, .msg_control = u.b, .msg_controllen = sizeof(u.b) };
	ssize_t n;
	*fd = -1;
	do
		n = recvmsg(c->fd, &mh, MSG_CMSG_CLOEXEC);
	while (n < 0 && errno == EINTR);
	struct cmsghdr *h = n > 0 ? CMSG_FIRSTHDR(&mh) : NULL;
	if (h && h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS)
		memcpy(fd, CMSG_DATA(h), sizeof(int));
	return n == sizeof(*m);
}

/* ---- the service's messages ---- */

/* Sleeps until the thread has news. */
static void wait_news(TantraVdec *s, gint64 until)
{
	if (!g_cond_wait_until(&s->cond, &s->lock, until)) {
		GST_ERROR_OBJECT(s, "the decoder does not answer");
		s->failed = TRUE;
	}
}

static gboolean got_format(TantraVdec *s, const struct vdec_msg *m, int fd)
{
	GstVideoDecoder *d = GST_VIDEO_DECODER(s);
	gsize need = (gsize)m->stride * m->slice * 3 / 2, len = (gsize)m->size * m->slots;
	if (fd < 0 || need > m->size || !m->slots || m->slots > MAX_SLOTS || m->width > m->stride || m->height > m->slice)
		return FALSE;
	guint8 *mem = mmap(NULL, len, PROT_READ, MAP_SHARED, fd, 0);
	if (mem == MAP_FAILED)
		return FALSE;
	Pool *p = g_new0(Pool, 1);
	p->ref = 1;
	p->conn = s->conn;
	g_atomic_int_inc(&s->conn->ref);
	p->mem = mem;
	p->len = len;
	p->id = m->pool;

	GST_VIDEO_DECODER_STREAM_LOCK(d);
	if (s->pool)
		pool_unref(s->pool);
	s->pool = p;
	s->frame_size = need;
	s->stride[0] = m->stride;
	s->stride[1] = s->stride[2] = m->stride / 2;
	s->offset[0] = 0;
	s->offset[1] = (gsize)m->stride * m->slice;
	s->offset[2] = s->offset[1] * 5 / 4;
	/* the size from the caps: the decoder's is rounded up for some videos */
	guint w = m->width, h = m->height;
	if (s->input && GST_VIDEO_INFO_WIDTH(&s->input->info) > 0) {
		w = MIN(w, (guint)GST_VIDEO_INFO_WIDTH(&s->input->info));
		h = MIN(h, (guint)GST_VIDEO_INFO_HEIGHT(&s->input->info));
	}
	GstVideoCodecState *o = gst_video_decoder_set_output_state(d, GST_VIDEO_FORMAT_I420, w, h, s->input);
	s->info = o->info;
	gst_video_codec_state_unref(o);
	GST_INFO_OBJECT(s, "frames %ux%u, stride %u, slice %u, %u in the pool", w, h, m->stride, m->slice, m->slots);
	GST_VIDEO_DECODER_STREAM_UNLOCK(d);
	return TRUE;
}

static void got_frame(TantraVdec *s, const struct vdec_msg *m)
{
	GstVideoDecoder *d = GST_VIDEO_DECODER(s);
	FrameRef *ref = g_new(FrameRef, 1);

	GST_VIDEO_DECODER_STREAM_LOCK(d);
	ref->pool = s->pool;
	ref->slot = m->slot;
	g_atomic_int_inc(&s->pool->ref);
	gsize slot_size = (s->frame_size + 4095) & ~(gsize)4095;
	if (m->pool != s->pool->id || (m->slot + (gsize)1) * slot_size > s->pool->len)
		goto drop;
	g_mutex_lock(&s->lock);
	gboolean skip = s->flushing;
	g_mutex_unlock(&s->lock);
	if (skip)
		goto drop;

	/* its input, by time stamp; older ones that gave no picture are let go */
	GList *all = gst_video_decoder_get_frames(d), *l;
	GstVideoCodecFrame *frame = NULL;
	for (l = all; l; l = l->next) {
		GstVideoCodecFrame *f = l->data;
		if (GST_CLOCK_TIME_IS_VALID(f->pts) && (gint64)(f->pts / 1000) == m->pts) {
			frame = gst_video_codec_frame_ref(f);
			break;
		}
	}
	if (!frame && all)
		frame = gst_video_codec_frame_ref(all->data);
	for (l = all; l && frame; l = l->next) {
		GstVideoCodecFrame *f = l->data;
		if (f != frame && f->system_frame_number + 32 < frame->system_frame_number)
			gst_video_decoder_release_frame(d, gst_video_codec_frame_ref(f));
	}
	g_list_free_full(all, (GDestroyNotify)gst_video_codec_frame_unref);
	if (!frame)
		goto drop;

	GstBuffer *b = gst_buffer_new();
	gst_buffer_append_memory(b, gst_memory_new_wrapped(GST_MEMORY_FLAG_READONLY, s->pool->mem + m->slot * slot_size,
							   slot_size, 0, s->frame_size, ref, frame_free));
	gst_buffer_add_video_meta_full(b, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_I420,
				       GST_VIDEO_INFO_WIDTH(&s->info), GST_VIDEO_INFO_HEIGHT(&s->info), 3,
				       s->offset, s->stride);
	frame->output_buffer = b;
	gst_video_decoder_finish_frame(d, frame);
	GST_VIDEO_DECODER_STREAM_UNLOCK(d);
	return;
drop:
	GST_VIDEO_DECODER_STREAM_UNLOCK(d);
	frame_free(ref);
}

static gpointer reader(gpointer data)
{
	TantraVdec *s = data;
	struct vdec_msg m;
	int fd;

	while (hear(s->conn, &m, &fd)) {
		gboolean ok = TRUE;
		switch (m.type) {
		case VDEC_FORMAT:
			ok = got_format(s, &m, fd);
			break;
		case VDEC_FRAME:
			if (s->pool)
				got_frame(s, &m);
			break;
		case VDEC_INPUT_FREE:
			g_mutex_lock(&s->lock);
			if (m.slot < MAX_SLOTS)
				s->in_busy[m.slot] = FALSE;
			g_cond_broadcast(&s->cond);
			g_mutex_unlock(&s->lock);
			break;
		case VDEC_FLUSHED:
		case VDEC_DRAINED:
			g_mutex_lock(&s->lock);
			s->answered = TRUE;
			g_cond_broadcast(&s->cond);
			g_mutex_unlock(&s->lock);
			break;
		default:
			ok = FALSE;
		}
		if (fd >= 0)
			close(fd);
		if (!ok)
			break;
	}
	g_mutex_lock(&s->lock);
	s->failed = TRUE;	/* also at the end, when nobody asks any more */
	g_cond_broadcast(&s->cond);
	g_mutex_unlock(&s->lock);
	return NULL;
}

/* Asks for a flush or drain and waits for the answer. Called with the stream lock. */
static gboolean ask(TantraVdec *s, guint32 type, gboolean drop)
{
	GstVideoDecoder *d = GST_VIDEO_DECODER(s);
	if (!s->thread)
		return TRUE;
	g_mutex_lock(&s->lock);
	s->answered = FALSE;
	s->flushing = drop;
	g_mutex_unlock(&s->lock);
	gboolean ok = tell(s->conn, &(struct vdec_msg){ .type = type });
	GST_VIDEO_DECODER_STREAM_UNLOCK(d);	/* the thread needs it for the last frames */
	g_mutex_lock(&s->lock);
	gint64 until = g_get_monotonic_time() + 4 * G_TIME_SPAN_SECOND;
	while (ok && !s->answered && !s->failed)
		wait_news(s, until);
	ok = ok && !s->failed;
	s->flushing = FALSE;
	g_mutex_unlock(&s->lock);
	GST_VIDEO_DECODER_STREAM_LOCK(d);
	return ok;
}

/* ---- the decoder class ---- */

static gboolean vdec_connect(TantraVdec *s)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	const char *p = g_getenv("TANTRAOS_VDEC_SOCKET");
	int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	g_strlcpy(a.sun_path, p ? p : VDEC_SOCKET, sizeof(a.sun_path));
	if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
		GST_INFO_OBJECT(s, "no hardware decoder: %s", g_strerror(errno));
		if (fd >= 0)
			close(fd);
		return FALSE;
	}
	s->conn = g_new0(Conn, 1);
	s->conn->ref = 1;
	s->conn->fd = fd;
	return TRUE;
}

static gboolean vdec_open(GstVideoDecoder *d)
{
	return vdec_connect(SELF(d));
}

static gboolean vdec_stop(GstVideoDecoder *d)
{
	TantraVdec *s = SELF(d);
	if (s->conn)
		shutdown(s->conn->fd, SHUT_RDWR);	/* ends the thread and the service */
	if (s->thread)
		g_thread_join(s->thread);
	s->thread = NULL;
	if (s->pool)
		pool_unref(s->pool);
	s->pool = NULL;
	if (s->conn)
		conn_unref(s->conn);
	s->conn = NULL;
	if (s->in_mem)
		munmap(s->in_mem, s->in_len);
	s->in_mem = NULL;
	if (s->input)
		gst_video_codec_state_unref(s->input);
	s->input = NULL;
	s->failed = FALSE;
	memset(s->in_busy, 0, sizeof(s->in_busy));
	return TRUE;
}

static void annexb(GByteArray *out, const guint8 *data, gsize len)
{
	static const guint8 code[4] = { 0, 0, 0, 1 };
	g_byte_array_append(out, code, 4);
	g_byte_array_append(out, data, len);
}

/* avcC: the length of a NAL's length, and SPS and PPS */
static gboolean read_codec_data(TantraVdec *s, GstBuffer *b)
{
	GstMapInfo m;
	gboolean ok = FALSE;
	if (!gst_buffer_map(b, &m, GST_MAP_READ))
		return FALSE;
	g_byte_array_set_size(s->headers, 0);
	if (m.size > 6) {
		gsize p = 5;
		s->nal_size = (m.data[4] & 3) + 1;
		ok = TRUE;
		for (int set = 0; set < 2 && ok; set++) {
			guint n = p < m.size ? m.data[p++] & (set ? 0xff : 0x1f) : 0;
			while (n-- && ok) {
				gsize l = p + 2 <= m.size ? GST_READ_UINT16_BE(m.data + p) : m.size;
				p += 2;
				ok = p + l <= m.size;
				if (ok)
					annexb(s->headers, m.data + p, l);
				p += l;
			}
		}
	}
	gst_buffer_unmap(b, &m);
	return ok;
}

static gboolean vdec_set_format(GstVideoDecoder *d, GstVideoCodecState *state)
{
	TantraVdec *s = SELF(d);
	gint w = GST_VIDEO_INFO_WIDTH(&state->info), h = GST_VIDEO_INFO_HEIGHT(&state->info);
	const char *sf = gst_structure_get_string(gst_caps_get_structure(state->caps, 0), "stream-format");

	if (w <= 0 || h <= 0)
		return FALSE;
	s->nal_size = 0;
	if (sf && !strcmp(sf, "avc") && (!state->codec_data || !read_codec_data(s, state->codec_data)))
		return FALSE;
	s->send_headers = s->nal_size > 0;
	if (s->input)
		gst_video_codec_state_unref(s->input);
	s->input = gst_video_codec_state_ref(state);
	if (s->thread)
		return ask(s, VDEC_DRAIN, FALSE);	/* the decoder follows a new size itself */

	struct vdec_msg m = { .type = VDEC_OPEN, .slot = VDEC_H264, .size = VDEC_VERSION, .width = w, .height = h };
	struct timeval t = { .tv_sec = 5 };
	int fd = -1;
	if (!s->conn && !vdec_connect(s))	/* stopped and started again */
		return FALSE;
	setsockopt(s->conn->fd, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof(t));
	if (!tell(s->conn, &m) || !hear(s->conn, &m, &fd) || m.type != VDEC_READY || fd < 0 || !m.slots || m.slots > MAX_SLOTS) {
		GST_ERROR_OBJECT(s, "the hardware decoder did not start");
		if (fd >= 0)
			close(fd);
		return FALSE;
	}
	t.tv_sec = 0;
	setsockopt(s->conn->fd, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof(t));
	s->in_slots = m.slots;
	s->in_size = m.size;
	s->in_len = s->in_size * m.slots;
	s->in_mem = mmap(NULL, s->in_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	close(fd);
	if (s->in_mem == MAP_FAILED) {
		s->in_mem = NULL;
		return FALSE;
	}
	s->thread = g_thread_new("tantravdec", reader, s);
	return TRUE;
}

/* Copies a picture into a slot as Annex B; 0 when it does not fit or is broken. */
static gsize write_picture(TantraVdec *s, guint8 *to, const GstMapInfo *m, gboolean key)
{
	gsize n = 0, p = 0;
	if (!s->nal_size) {
		if (m->size > s->in_size)
			return 0;
		memcpy(to, m->data, m->size);
		return m->size;
	}
	if (s->send_headers || key) {
		if (s->headers->len > s->in_size)
			return 0;
		memcpy(to, s->headers->data, s->headers->len);
		n = s->headers->len;
		s->send_headers = FALSE;
	}
	while (p + s->nal_size <= m->size) {
		gsize l = 0;
		for (guint i = 0; i < s->nal_size; i++)
			l = l << 8 | m->data[p++];
		if (l > m->size - p || n + 4 + l > s->in_size)
			return 0;
		memcpy(to + n, "\0\0\0\1", 4);
		memcpy(to + n + 4, m->data + p, l);
		n += 4 + l;
		p += l;
	}
	return n;
}

static GstFlowReturn vdec_handle_frame(GstVideoDecoder *d, GstVideoCodecFrame *frame)
{
	TantraVdec *s = SELF(d);
	guint slot = 0;
	GstMapInfo m;

	/* a free slot; the stream lock is not held while waiting, frames come out meanwhile */
	GST_VIDEO_DECODER_STREAM_UNLOCK(d);
	g_mutex_lock(&s->lock);
	gint64 until = g_get_monotonic_time() + 4 * G_TIME_SPAN_SECOND;
	while (!s->failed && !s->flushing) {
		for (slot = 0; slot < s->in_slots && s->in_busy[slot]; slot++)
			;
		if (slot < s->in_slots)
			break;
		/* the app may have paused: only a decoder that takes nothing for long while playing is stuck */
		g_cond_wait_until(&s->cond, &s->lock, until);
		until = g_get_monotonic_time() + 4 * G_TIME_SPAN_SECOND;
	}
	gboolean failed = s->failed, flushing = s->flushing;
	if (!failed && !flushing)
		s->in_busy[slot] = TRUE;
	g_mutex_unlock(&s->lock);
	GST_VIDEO_DECODER_STREAM_LOCK(d);
	if (flushing || failed) {
		gst_video_decoder_release_frame(d, frame);
		if (flushing)
			return GST_FLOW_FLUSHING;
		GST_ELEMENT_ERROR(s, STREAM, DECODE, ("The hardware decoder stopped."), (NULL));
		return GST_FLOW_ERROR;
	}

	gsize n = 0;
	if (gst_buffer_map(frame->input_buffer, &m, GST_MAP_READ)) {
		n = write_picture(s, s->in_mem + slot * s->in_size, &m, GST_VIDEO_CODEC_FRAME_IS_SYNC_POINT(frame));
		gst_buffer_unmap(frame->input_buffer, &m);
	}
	if (!n) {
		g_mutex_lock(&s->lock);
		s->in_busy[slot] = FALSE;
		g_mutex_unlock(&s->lock);
		return gst_video_decoder_drop_frame(d, frame);
	}
	tell(s->conn, &(struct vdec_msg){ .type = VDEC_INPUT, .slot = slot, .size = n, .pts = frame->pts / 1000 });
	gst_video_codec_frame_unref(frame);
	return GST_FLOW_OK;
}

static gboolean vdec_flush(GstVideoDecoder *d)
{
	SELF(d)->send_headers = SELF(d)->nal_size > 0;
	return ask(SELF(d), VDEC_FLUSH, TRUE);
}

static GstFlowReturn vdec_drain(GstVideoDecoder *d)
{
	ask(SELF(d), VDEC_DRAIN, FALSE);
	SELF(d)->send_headers = SELF(d)->nal_size > 0;
	return GST_FLOW_OK;
}

static void vdec_finalize(GObject *o)
{
	TantraVdec *s = SELF(o);
	g_byte_array_unref(s->headers);
	g_mutex_clear(&s->lock);
	g_cond_clear(&s->cond);
	G_OBJECT_CLASS(tantra_vdec_parent_class)->finalize(o);
}

static void tantra_vdec_init(TantraVdec *s)
{
	g_mutex_init(&s->lock);
	g_cond_init(&s->cond);
	s->headers = g_byte_array_new();
	gst_video_decoder_set_packetized(GST_VIDEO_DECODER(s), TRUE);
}

static void tantra_vdec_class_init(TantraVdecClass *k)
{
	GstElementClass *e = GST_ELEMENT_CLASS(k);
	GstVideoDecoderClass *v = GST_VIDEO_DECODER_CLASS(k);
	G_OBJECT_CLASS(k)->finalize = vdec_finalize;
	gst_element_class_add_static_pad_template(e, &sink_t);
	gst_element_class_add_static_pad_template(e, &src_t);
	gst_element_class_set_static_metadata(e, "TantraOS hardware video decoder", "Codec/Decoder/Video/Hardware",
					      "H.264 with the phone's own decoder", "TantraOS");
	v->open = vdec_open;
	v->close = vdec_stop;
	v->stop = vdec_stop;
	v->set_format = vdec_set_format;
	v->handle_frame = vdec_handle_frame;
	v->flush = vdec_flush;
	v->drain = vdec_drain;
	v->finish = vdec_drain;
}

static gboolean plugin_init(GstPlugin *p)
{
	GST_DEBUG_CATEGORY_INIT(tantravdec_debug, "tantravdec", 0, "TantraOS hardware video decoder");
	return gst_element_register(p, "tantravdec", GST_RANK_PRIMARY + 20, tantra_vdec_get_type());
}

#define PACKAGE "tantraos"
GST_PLUGIN_DEFINE(GST_VERSION_MAJOR, GST_VERSION_MINOR, tantravdec, "TantraOS hardware video decoder",
		  plugin_init, "1", "GPL", "TantraOS", "https://github.com/praveenpruthvi/TantraOS")
