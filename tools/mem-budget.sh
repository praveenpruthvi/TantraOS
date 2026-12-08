#!/bin/sh
# Run inside the guest after boot settles. Fails if idle memory exceeds the budget.
# Budget (MB): kernel+userspace idle used <= BUDGET_MB (default 600), leaving >= ~1.2 GB for apps.
BUDGET_MB="${BUDGET_MB:-600}"
total=$(awk '/MemTotal/{print int($2/1024)}' /proc/meminfo)
avail=$(awk '/MemAvailable/{print int($2/1024)}' /proc/meminfo)
used=$((total - avail))
echo "total=${total}MB available=${avail}MB used=${used}MB budget=${BUDGET_MB}MB"
echo "zram: $(zramctl 2>/dev/null | tail -n +2 | tr -s ' ' | head -1)"
echo "psi memory: $(head -1 /proc/pressure/memory 2>/dev/null)"
[ "$used" -le "$BUDGET_MB" ] || { echo "FAIL: over idle budget" >&2; exit 1; }
echo OK
