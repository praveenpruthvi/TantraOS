# Builds tantraos-confine. Buildroot passes CC, CFLAGS and LDFLAGS.
CFLAGS ?= -O2

all: tantraos-confine

tantraos-confine: tantraos-confine.c
	$(CC) $(CFLAGS) -Wall -Wextra -o $@ $< $(LDFLAGS)

clean:
	rm -f tantraos-confine

.PHONY: all clean
