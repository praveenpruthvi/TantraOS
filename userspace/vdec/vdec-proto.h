/* The hardware video decoder's protocol: messages over a SOCK_SEQPACKET unix
 * socket, one connection (and one tantraos-vdecd process) per video. Video data
 * goes through shared memory whose file descriptors come with READY and FORMAT.
 *
 *   app -> service                      service -> app
 *   OPEN  codec, width, height          READY  slots, size; fd: input slots
 *   INPUT slot, size, pts               INPUT_FREE slot
 *   FRAME_FREE slot, pool               FORMAT width.. slots, size, pool; fd: frames
 *   FLUSH                               FRAME  slot, pool, pts
 *   DRAIN                               FLUSHED, DRAINED, ERROR
 *
 * Input is one H.264 access unit (Annex B) per slot; frames are I420. */
#ifndef TANTRAOS_VDEC_PROTO_H
#define TANTRAOS_VDEC_PROTO_H
#include <stdint.h>

#define VDEC_SOCKET "/run/tantraos-vdec.sock"
#define VDEC_VERSION 1
#define VDEC_MAX_W 1920
#define VDEC_MAX_H 1088

enum { VDEC_OPEN = 1, VDEC_INPUT, VDEC_FRAME_FREE, VDEC_FLUSH, VDEC_DRAIN,
       VDEC_READY = 100, VDEC_INPUT_FREE, VDEC_FORMAT, VDEC_FRAME, VDEC_FLUSHED, VDEC_DRAINED, VDEC_ERROR };
enum { VDEC_H264 = 1 };

struct vdec_msg {
	uint32_t type;
	uint32_t slot, size, pool;	/* OPEN: slot = codec, size = VDEC_VERSION */
	uint32_t width, height, stride, slice, slots;
	uint32_t pad;
	int64_t pts;			/* microseconds */
};
#endif
