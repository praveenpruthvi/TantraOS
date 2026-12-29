/*
 * The phone's volume: ALSA's "softvol" control that /etc/asound.conf puts
 * between every app and the sound card. The first app to play would create the
 * control, at full volume, so it is made here first. The kernel keeps it until
 * the next start.
 */
#include <alsa/asoundlib.h>
#include <stdio.h>
#include "volume.h"

#define CARD "hw:0"
#define CONTROL "TantraOS Playback Volume"
/* softvol's own scale: 0 is silence, 1..255 is -51 to 0 dB in equal steps */
#define SOFTVOL_MAX 255
/* The quietest steps cannot be heard from a phone's speaker: start above them. */
#define SOFTVOL_LOW 77

#define TRIES 20	/* for a sound card that appears after the service */
#define TRY_USEC 1000000

static uint32_t wanted;
static int tries_left;
static sd_event_source *timer;

static int set_control(uint32_t percent)
{
	snd_ctl_t *ctl;
	snd_ctl_elem_id_t *id;
	snd_ctl_elem_info_t *info;
	snd_ctl_elem_value_t *val;
	long v = percent ? SOFTVOL_LOW + (long)(SOFTVOL_MAX - SOFTVOL_LOW) * percent / 100 : 0;
	int r;

	if ((r = snd_ctl_open(&ctl, CARD, 0)) < 0)
		return r;
	snd_ctl_elem_id_alloca(&id);
	snd_ctl_elem_info_alloca(&info);
	snd_ctl_elem_value_alloca(&val);
	snd_ctl_elem_id_set_interface(id, SND_CTL_ELEM_IFACE_MIXER);
	snd_ctl_elem_id_set_name(id, CONTROL);
	snd_ctl_elem_info_set_id(info, id);
	r = snd_ctl_elem_info(ctl, info);
	if (r == -ENOENT) {
		snd_ctl_elem_info_set_id(info, id);
		r = snd_ctl_add_integer_elem_set(ctl, info, 1, 2, 0, SOFTVOL_MAX, 0);
		/* its scale, as softvol writes it: it makes a control without one
		 * again, at full volume, when the next app plays */
		unsigned int tlv[4] = { SND_CTL_TLVT_DB_SCALE, 2 * sizeof(int), (unsigned int)-5100,
					5100 / SOFTVOL_MAX };
		if (r >= 0)
			r = snd_ctl_elem_tlv_write(ctl, id, tlv);
	}
	if (r >= 0) {
		snd_ctl_elem_value_set_id(val, id);
		snd_ctl_elem_value_set_integer(val, 0, v);
		snd_ctl_elem_value_set_integer(val, 1, v);
		r = snd_ctl_elem_write(ctl, val);
	}
	snd_ctl_close(ctl);
	return r;
}

static int try_again(sd_event_source *s, uint64_t usec, void *data)
{
	int r = set_control(wanted);

	(void)data;
	if (r >= 0)
		return 0;
	if (--tries_left <= 0) {
		fprintf(stderr, "tantraos-settingsd: no volume control: %s\n", snd_strerror(r));
		return 0;
	}
	sd_event_source_set_time(s, usec + TRY_USEC);
	sd_event_source_set_enabled(s, SD_EVENT_ONESHOT);
	return 0;
}

static void quiet(const char *file, int line, const char *function, int err, const char *fmt, ...)
{
	(void)file; (void)line; (void)function; (void)err; (void)fmt;
}

void volume_apply(sd_event *event, uint32_t percent)
{
	uint64_t now;

	snd_lib_error_set_handler(quiet); /* a phone without a card is not an error */
	wanted = percent;
	if (set_control(percent) >= 0)
		return;
	tries_left = TRIES;
	sd_event_now(event, CLOCK_MONOTONIC, &now);
	if (!timer) {
		if (sd_event_add_time(event, &timer, CLOCK_MONOTONIC, now + TRY_USEC, 0, try_again, NULL) < 0)
			return;
	} else {
		sd_event_source_set_time(timer, now + TRY_USEC);
	}
	sd_event_source_set_enabled(timer, SD_EVENT_ONESHOT);
}
