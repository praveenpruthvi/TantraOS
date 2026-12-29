#ifndef TANTRAOS_VOLUME_H
#define TANTRAOS_VOLUME_H
#include <stdint.h>
#include <systemd/sd-event.h>

/* Sets the phone's volume, 0..100 %. */
void volume_apply(sd_event *event, uint32_t percent);
#endif
