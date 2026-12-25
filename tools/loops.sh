#!/usr/bin/env bash
# loops.sh LOOP [flags...]: the spec suite and the engine's own tests in one loop (tape or place) or with modules in both (mixed), under ASan and UBSan.
#   SPEC: the suite as JSON; OUT: where to build
set -uo pipefail
cd "$(dirname "$0")/.."
case "${1:?usage: tools/loops.sh tape|place|mixed [flags...]}" in mixed) loop=test_mixed;; *) loop="wm_loop_$1";; esac; shift
SPEC="${SPEC:-$HOME/wasm-rtos/third-party/spec-2.0/json}"; OUT="${OUT:-build/loops-$loop}"
mkdir -p "$OUT/o" build
CF="-std=gnu11 -O1 -g -w -fsanitize=address,undefined -DWM_CHECKS=1 -DLOOP=$loop -Iinclude -Isource -Ibuild $*"
rm -f "$OUT"/o/*.o
for f in source/*.c test/loop.c; do cc $CF -c "$f" -o "$OUT/o/$(basename "$f" .c).o" & done; wait
cc $CF tools/wm-spec.c "$OUT"/o/*.o -lm -o "$OUT/spec" || exit 1
timeout 600 python3 tools/spec.py "$OUT/spec" "$SPEC" > "$OUT/spec.txt" 2>&1; tail -1 "$OUT/spec.txt"
ok=
for f in test/*.c; do t=$(basename "$f" .c); case $t in loop|sort) continue;; esac
  cc $CF "$f" "$OUT"/o/*.o -lm -o "$OUT/$t" 2> "$OUT/$t.err" || { echo "$t: does not build: $(grep -m1 error "$OUT/$t.err")"; continue; }
  timeout 120 "$OUT/$t" > "$OUT/$t.txt" 2>&1; r=$?
  [ $r = 0 ] && ok="$ok $t" || echo "$t: $r $(grep -hE 'FAIL|ERROR|runtime error' "$OUT/$t.txt" | head -3 | cut -c1-170 | tr '\n' ' ')"
done; echo "ok:$ok"
