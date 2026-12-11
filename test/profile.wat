;; Decision 34: host functions made under a profile count their calls and time; wm_frames names where a call stopped,
;; wm_trace where one trapped (decision 39).
(module
  (import "host" "tick" (func $tick (param i32)))
  (func $inner (param i32)
    (local i32)
    (loop $l
      (call $tick (local.get 1))
      (local.set 1 (i32.add (local.get 1) (i32.const 1)))
      (br_if $l (i32.lt_u (local.get 1) (local.get 0)))))
  (func (export "run") (param i32) (call $inner (local.get 0)))
  (func $deep unreachable)
  (func (export "crash") (call $deep)))
