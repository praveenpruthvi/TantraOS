# The graphics libraries for phones with Android drivers. They go to their own folder,
# /usr/lib/gpu; a program uses them with LD_LIBRARY_PATH, all others keep drawing on the CPU.
CFLAGS ?= -O2 -g
SYSROOT ?=
INC = $(SYSROOT)/usr/include
OUT ?= .
libdir = $(DESTDIR)/usr/lib/gpu
ALL = $(CFLAGS) -std=gnu11 -Wall -Wno-unused-parameter -fvisibility=hidden -fPIC -I.
LIBS = $(OUT)/libEGL.so.1 $(OUT)/libGLESv2.so.2 $(OUT)/libgbm.so.1

all: $(LIBS) $(OUT)/tantraos-gpu-test

$(OUT)/gles-core.c: gen-gles.py
	python3 gen-gles.py core $(INC)/GLES3/gl32.h > $@
$(OUT)/gles-float.c: gen-gles.py
	python3 gen-gles.py ext $(INC)/GLES3/gl32.h $(INC)/GLES2/gl2ext.h > $@

$(OUT)/libEGL.so.1: egl.c $(OUT)/gles-float.c gpu.h
	$(CC) $(ALL) -shared -Wl,-soname,libEGL.so.1 -o $@ egl.c $(OUT)/gles-float.c $(LDFLAGS) -Wl,-z,defs -lhybris-common -lpthread
$(OUT)/libGLESv2.so.2: $(OUT)/gles-core.c $(OUT)/libEGL.so.1
	$(CC) $(ALL) -shared -Wl,-soname,libGLESv2.so.2 -o $@ $(OUT)/gles-core.c $(LDFLAGS) -Wl,-z,defs $(OUT)/libEGL.so.1
$(OUT)/libgbm.so.1: gbm.c gpu.h
	$(CC) $(ALL) -I$(INC)/libdrm -shared -Wl,-soname,libgbm.so.1 -o $@ gbm.c $(LDFLAGS) -Wl,-z,defs -ldrm

$(OUT)/tantraos-gpu-test: test.c $(LIBS)
	$(CC) $(CFLAGS) -std=gnu11 -Wall -Wno-pointer-sign -o $@ test.c $(LDFLAGS) $(LIBS) -lhybris-common -lpthread -lm

install: all
	install -d $(libdir)
	install -m 755 $(LIBS) $(libdir)
	install -d $(DESTDIR)/usr/libexec/tantraos
	install -m 755 $(OUT)/tantraos-gpu-test tantraos-gpu-check $(DESTDIR)/usr/libexec/tantraos
	install -D -m 644 60-tantraos-gpu.rules $(DESTDIR)/usr/lib/udev/rules.d/60-tantraos-gpu.rules
	install -D -m 644 tantraos-gpu-check.service $(DESTDIR)/usr/lib/systemd/system/tantraos-gpu-check.service

clean:
	rm -f $(LIBS) $(OUT)/gles-core.c $(OUT)/gles-float.c

.PHONY: all install clean
