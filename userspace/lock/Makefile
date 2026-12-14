# Builds tantraos-pin. Buildroot passes CC, CFLAGS and LDFLAGS.
CFLAGS ?= -O2

all: tantraos-pin

tantraos-pin: tantraos-pin.c storage.c storage.h
	$(CC) $(CFLAGS) -Wall -Wextra -o $@ tantraos-pin.c storage.c $(LDFLAGS) -largon2

clean:
	rm -f tantraos-pin

.PHONY: all clean
