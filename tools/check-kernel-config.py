#!/usr/bin/env python3
"""Report kernel options requested in config fragments that are not in the final .config.

Kconfig silently drops an option whose dependencies are not met, so a fragment can
ask for something the kernel never gets. Run after a kernel build.
usage: check-kernel-config.py <kernel .config> <fragment>...   exit 1 if any differ
"""
import re
import sys


def parse(path):
    opts = {}
    for line in open(path):
        line = line.strip()
        m = re.match(r"(CONFIG_\w+)=(.*)", line)
        if m:
            opts[m.group(1)] = m.group(2)
        m = re.match(r"# (CONFIG_\w+) is not set", line)
        if m:
            opts[m.group(1)] = "n"
    return opts


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    final = parse(sys.argv[1])
    bad = 0
    for frag in sys.argv[2:]:
        for key, want in parse(frag).items():
            got = final.get(key, "n")
            if got != want:
                print("%s: %s wanted %s, got %s" % (frag, key, want, got))
                bad += 1
    print("%d fragment option(s) not applied" % bad if bad else "all fragment options applied")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
