/* VPN part of tantraos-settingsd (vpn.c): org.tantraos.Vpn1. */
#pragma once
#include <stdbool.h>
#include <systemd/sd-bus.h>
#include <systemd/sd-event.h>

int vpn_init(sd_bus *bus, sd_event *event);
void vpn_stop(void);
bool vpn_active(void); /* on, or being turned on */
