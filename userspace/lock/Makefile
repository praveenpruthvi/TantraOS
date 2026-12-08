# Builds tantraos-pin. Buildroot passes CC, CFLAGS and LDFLAGS.
CFLAGS ?= -O2

all: tantraos-pin

tantraos-pin: tantraos-pin.c
	$(CC) $(CFLAGS) -Wall -Wextra -o $@ $< $(LDFLAGS) -largon2

clean:
	rm -f tantraos-pin

.PHONY: all clean
