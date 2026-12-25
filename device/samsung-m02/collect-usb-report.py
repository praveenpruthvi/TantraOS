"""Collects the report the M02 test boot puts in its USB strings (1d6b:0104):
usage: collect-usb-report.py [seconds] > report.txt (no root needed)."""
import glob, os, re, sys, time
pages, total, end = {}, None, time.time() + float(sys.argv[1] if len(sys.argv) > 1 else 600)
def rd(d, f):
    try: return open(os.path.join(d, f)).read().rstrip("\n")
    except OSError: return None
while time.time() < end:
    for d in glob.glob("/sys/bus/usb/devices/*"):
        if rd(d, "idVendor") != "1d6b" or rd(d, "idProduct") != "0104": continue
        m = re.fullmatch(r"(\d+)/(\d+)", rd(d, "manufacturer") or "")
        if not m: continue
        i, total = int(m.group(1)), int(m.group(2))
        if i not in pages:
            p, s = rd(d, "product") or "", rd(d, "serial") or ""
            pages[i] = (p if p != "." else "") + (s if s != "." else "")
            print("page %d/%d" % (i + 1, total), file=sys.stderr, flush=True)
    if total and len(pages) >= total: break
    time.sleep(0.25)
text = "".join(pages.get(i, "[page %d missing]" % i) for i in range(total or 0))
print(text.replace("|", "\n"))
