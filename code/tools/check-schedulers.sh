#!/bin/sh
# Run extra scheduling checks in a disposable copy of the kernel.
set -eu
src=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
tar -C "$src" --exclude=./obj --exclude=./bin -cf - . | tar -C "$work" -xf -
cd "$work"
cp tools/scheduler_edges.c kern/schedule/
python3 - <<'PY'
from pathlib import Path
init = Path("kern/init/init.c")
source = init.read_text()
anchor = "    proc_init();"
if source.count(anchor) != 1:
    raise SystemExit("Cannot locate proc_init() in kern_init()")
init.write_text(source.replace(anchor, "    extern void sched_edge_cases(void);\n"
                                      "    sched_edge_cases();\n" + anchor))
PY
make -s -j4
timeout 20s make -s qemu > serial.log
sed -n '/^RR_scheduler: empty queue/,$p' serial.log
grep -qF 'Scheduler edge checks passed.' serial.log
