;; Objects (decision 68): a counter as a .wasm module, the same kind the test makes natively, and modules that do not fit it.
(module
  (import "env" "pause" (func $pause))
  (global $total (mut i32) (i32.const 0))
  ;; add(n): the total after adding n; a negative n is refused with -2, the kind's error.
  (func (export "add") (param $n i32) (result i32)
    (if (i32.lt_s (local.get $n) (i32.const 0)) (then (return (i32.const -2))))
    (global.set $total (i32.add (global.get $total) (local.get $n)))
    (global.get $total))
  ;; total(): what was added so far, after a pause the host makes a stop of (wm_yield).
  (func (export "total") (result i32)
    (call $pause)
    (global.get $total))
  ;; scale(x, k): x times k, in two slots each way.
  (func (export "scale") (param $x i64) (param $k i32) (result i64)
    (i64.mul (local.get $x) (i64.extend_i32_s (local.get $k))))
  ;; check(n): traps for 0.
  (func (export "check") (param $n i32) (result i32)
    (if (i32.eqz (local.get $n)) (then (unreachable)))
    (local.get $n)))
