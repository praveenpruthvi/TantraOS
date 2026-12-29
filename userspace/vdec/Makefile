# The hardware video decoder's service and GStreamer plugin (README.md).
PKG_CONFIG ?= pkg-config
CFLAGS     ?= -O2
OPENMAX    ?= openmax
GST_CFLAGS  = $(shell $(PKG_CONFIG) --cflags gstreamer-video-1.0)
GST_LIBS    = $(shell $(PKG_CONFIG) --libs gstreamer-video-1.0)

all: tantraos-vdecd libgsttantravdec.so

tantraos-vdecd: vdecd.c vdec-proto.h
	$(CC) $(CFLAGS) -Wall -Wextra -I$(OPENMAX) -o $@ $< $(LDFLAGS) -lhybris-common -lpthread

libgsttantravdec.so: gsttantravdec.c vdec-proto.h
	$(CC) $(CFLAGS) -Wall -Wextra -Wno-missing-field-initializers -fPIC -shared $(GST_CFLAGS) -o $@ $< $(LDFLAGS) $(GST_LIBS)

clean:
	rm -f tantraos-vdecd libgsttantravdec.so

.PHONY: all clean
