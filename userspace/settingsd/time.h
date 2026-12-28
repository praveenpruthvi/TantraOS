/* Time zone part of tantraos-settingsd (time.c): org.tantraos.Time1. */
#pragma once
#include <systemd/sd-bus.h>
#include <systemd/sd-event.h>

int time_init(sd_bus *bus, sd_event *event);
