#!/bin/bash
set -e
A=$(cd "$1" && pwd)
B=$(cd "$2" && pwd)
mkdir -p "$3"
W=$(cd "$3" && pwd)
P=${4:-7}
N=${5:-41}
OS=$(uname -s)
ARCH=$(uname -m)
if [ "$OS" = Darwin ]; then
    HOST="-arch $ARCH -mmacosx-version-min=11.0"
elif [ "$ARCH" = x86_64 ]; then
    HOST="-march=x86-64-v2"
else
    HOST=""
fi
if [ "$ARCH" = x86_64 ]; then BACKEND=x64; else BACKEND=arm64; fi
CORE=${CORE:-11}
FLAGS="-std=c23 -O3 -flto -falign-functions=64 $HOST -DNDEBUG -pthread"
for side in a b; do
    if [ $side = a ]; then R=$A; else R=$B; fi
    make -s -C "$R" build/chibi0 build/entry.chibi > /dev/null
    if grep -q "^KINDS" "$R/Makefile"; then make -s -C "$R" build/kinds.chibi > /dev/null; KINDS="$R/build/kinds.chibi"; else KINDS=""; fi
    LIBRARY="$(ls "$R"/src/*.chibi | grep -v '/main.chibi$' | sort) $KINDS"
    "$R/build/chibi0" c --release-fast -o "$W/lib-$side.c" "$R/build/entry.chibi" $LIBRARY $(ls "$R"/src/jit/${BACKEND}_*.chibi | sort)
    sed "s/^#define RUNS 11$/#define RUNS $N/" "$R/experiments/arm64-backend/bench.c" > "$R/experiments/arm64-backend/bench-trees.c"
    clang $FLAGS -fno-lto -w -Dchibi_trap=chibi_trap_lib -Dchibi_context=chibi_context_lib -c -o "$W/lib-$side.o" "$W/lib-$side.c"
    clang $FLAGS -Wall -Wextra -Werror -o "$W/bench-$side" "$R/experiments/arm64-backend/bench-trees.c" "$W/lib-$side.o" "$R/src/gdb_jit.c" "$R"/vendor/*/*.c
    rm "$R/experiments/arm64-backend/bench-trees.c"
done
rm -rf "$W/corpus"
mkdir -p "$W/corpus"
python3 "$A/experiments/check-bodies/gen.py" 200 100 "$W/corpus" > /dev/null
python3 - "$W" "$P" "$CORE" "$W"/corpus/*.chibi <<'PY'
import os, subprocess, sys
w, pairs, core, files = sys.argv[1], int(sys.argv[2]), sys.argv[3], sys.argv[4:]
pin = ["taskset", "-c", core] if sys.platform.startswith("linux") else []
with open(f"{w}/a.txt", "w") as a_out, open(f"{w}/b.txt", "w") as b_out:
    for i in range(pairs):
        to_a = os.pipe()
        to_b = os.pipe()
        a = subprocess.Popen(pin + [f"{w}/bench-a"] + files, stdout=a_out, pass_fds=(to_a[0], to_b[1]), env=dict(os.environ, CHIBI_BENCH_LOCKSTEP=f"{to_a[0]} {to_b[1]}"))
        b = subprocess.Popen(pin + [f"{w}/bench-b"] + files, stdout=b_out, pass_fds=(to_b[0], to_a[1]), env=dict(os.environ, CHIBI_BENCH_LOCKSTEP=f"{to_b[0]} {to_a[1]}"))
        os.write(to_a[1] if i % 2 == 0 else to_b[1], b"t")
        os.close(to_a[1])
        os.close(to_b[1])
        if a.wait() or b.wait():
            sys.exit("time-trees.sh: a bench failed")
        os.close(to_a[0])
        os.close(to_b[0])
PY
python3 - "$W/a.txt" "$W/b.txt" <<'PY'
import sys, statistics
def load(path):
    rows = {}
    for line in open(path):
        line = line.strip()
        if 'cycles per line' not in line:
            continue
        name = line.split('  ')[0].strip()
        cyc = float(line.split('cycles per line')[0].split()[-1])
        ipc = float(line.rsplit('IPC', 1)[1])
        rows.setdefault(name, []).append((cyc, ipc))
    return rows
a = load(sys.argv[1]); b = load(sys.argv[2])
def runs(path):
    return [[float(x) for x in line.split()[1:]] for line in open(path) if line.startswith('run ')]
ra = runs(sys.argv[1]); rb = runs(sys.argv[2])
print(f"{'phase':12s} {'before':>8s} {'after':>8s} {'ratio':>6s} {'ins before':>10s} {'ins after':>10s}  paired cyc ratio, quartiles ({len(ra)} pairs)")
for k, name in enumerate(a):
    ma = statistics.median([x[0] for x in a[name]]); mb = statistics.median([x[0] for x in b[name]])
    ia = statistics.median([x[0] * x[1] for x in a[name]]); ib = statistics.median([x[0] * x[1] for x in b[name]])
    pc = [y[2 * k + 1] / x[2 * k + 1] for x, y in zip(ra, rb)]
    q = statistics.quantiles(pc, n=4)
    print(f"{name:12s} {ma:8.1f} {mb:8.1f} {mb / ma:6.3f} {ia:10.1f} {ib:10.1f}  {statistics.median(pc):.4f} {q[0]:.4f}-{q[2]:.4f}")
PY
