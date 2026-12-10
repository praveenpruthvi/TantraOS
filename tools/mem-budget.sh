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
# Where it goes (docs/memory-budget.md): kernel items, then each cgroup's memory
# (anonymous + page cache charged to it), largest services first.
mi() { awk -v k="$1:" '$1==k{print int($2/1024)}' /proc/meminfo; }
echo "kernel: slab=$(($(mi SReclaimable) + $(mi SUnreclaim)))MB stacks=$(mi KernelStack)MB pagetables=$(mi PageTables)MB vmalloc=$(mi VmallocUsed)MB"
echo "page cache: $(mi Cached)MB (shmem $(mi Shmem)MB), anonymous: $(mi AnonPages)MB"
cg() { if [ -r "/sys/fs/cgroup/$1/memory.current" ]; then echo $(($(cat "/sys/fs/cgroup/$1/memory.current") / 1048576)); else echo 0; fi; }
echo "cgroups: init.scope=$(cg init.scope)MB system.slice=$(cg system.slice)MB apps.slice=$(cg apps.slice)MB user.slice=$(cg user.slice)MB"
for d in /sys/fs/cgroup/system.slice/*.service; do
	[ -r "$d/memory.current" ] && echo "$(($(cat "$d/memory.current") / 1048576)) ${d##*/}"
done | sort -rn | head -8 | awk '{printf "  %s=%sMB", $2, $1} END {print ""}'
[ "$used" -le "$BUDGET_MB" ] || { echo "FAIL: over idle budget" >&2; exit 1; }
echo OK
