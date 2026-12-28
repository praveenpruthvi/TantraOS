/*
 * The user's choice of a 12-hour or 24-hour clock (Settings > Date and time).
 *
 *   #include <tantraos/clock.h>
 *   g_date_time_format(t, tantraos_clock_24h() ? "%H:%M" : "%-I:%M %p")
 *
 * Needs only the C library. Read it each time a time is shown: it is a tiny
 * file in memory that the system keeps, and the choice may change.
 */
#pragma once
#include <stdio.h>

static inline int tantraos_clock_24h(void)
{
	int hours = 24;
	FILE *f = fopen("/run/tantraos-time/clock", "re");
	if (f) {
		if (fscanf(f, "%d", &hours) != 1)
			hours = 24;
		fclose(f);
	}
	return hours != 12;
}
