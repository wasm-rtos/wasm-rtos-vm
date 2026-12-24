#!/usr/bin/env bash
# The segment loop's checks. SPEC: the spec suite's JSON (tools/check.sh says how); COUNT: random programs.
set -euo pipefail
cd "$(dirname "$0")/.."
SPEC="${SPEC:-$HOME/wasm-rtos/third-party/spec-2.0/json}" COUNT="${COUNT:-2000}" B="${B:-build/segment}"
mkdir -p "$B"; rm -rf "$B/programs"
export UBSAN_OPTIONS=halt_on_error=1 ASAN_OPTIONS=detect_leaks=0
C="${CC:-cc} -std=c11 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Wno-initializer-overrides -Isegment/source"
# Standard C alone, each form of the loop.
for form in 0 1; do
    for f in segment/source/cv_*.c; do ${CC:-cc} -std=c11 -pedantic-errors -Wall -Wextra -Werror -DCV_LABELS=0 -DCV_UNROLL=$form -c "$f" -o "$B/std.o"; done
done
$C segment/test/spec.c segment/source/cv_*.c -lm -o "$B/spec"
$C -DCV_UNROLL=0 segment/test/spec.c segment/source/cv_*.c -lm -o "$B/spec-small"
suite() { printf '%-44s' "spec $*"; env "${@:2}" python3 tools/spec.py "$B/$1" "$SPEC" | grep '^total'; }
suite spec CV_Q=0
suite spec-small CV_Q=1
suite spec CV_Q=40 CV_STORE=2
suite spec-small CV_Q=5 CV_STORE=4 CV_PAGES=2
# Against the loop in place.
states() { $C -DWM_PREDECODE=0 "${@:2}" -Iinclude -Isource segment/test/states.c segment/source/cv_*.c source/wm_*.c -lm -lpthread -o "$B/$1"; }
states states
python3 segment/test/programs.py "$B/programs" "$COUNT" "${SEED:-1}"
both() { printf '%-44s' "states $*"; find "$B/programs" -name '*.wasm' -print0 | env "$@" xargs -0 -n 100000 "$B/states" | tail -1; }
both GRANT=0
both GRANT=1 MOVE=1
both GRANT=37 MOVE=1
both GRANT=100000 MOVE=1 TIMER=1
GRANT=100000 MOVE=1 TIMER=1 "$B/states" segment/test/bulk.wasm
# Broken on purpose: values left out of their slots.
states states-open -DSEG_STATE=0
if find "$B/programs" -name '*.wasm' -print0 | xargs -0 -n 100000 "$B/states-open" >/dev/null; then echo "a broken rule passed"; exit 1; fi
echo "segment: ok"
