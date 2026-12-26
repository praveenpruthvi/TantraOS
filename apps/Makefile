# Builds every app package: make -C apps SDK=<TantraOS build output>
# (the top-level "make apps" runs this in the build container).
# Each app is its own project; see README.md.
APPS ?= clock files notes calendar gallery calculator weather music browser

all: $(APPS)

$(APPS):
	$(MAKE) -C $@

clean:
	for a in $(APPS); do $(MAKE) -C $$a clean || exit 1; done

.PHONY: all clean $(APPS)
