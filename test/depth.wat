;; Calls that go down: how deep is the same in every loop and on every chip (test/depth.c). Each gives how many calls there were.
(module
  (type $p (func (param i32) (result i32)))
  (import "env" "over" (func $over (type $p)))
  (import "env" "host" (func $host (type $p)))
  (table 1 funcref)
  (elem (i32.const 0) $table)
  (func $small (export "small") (type $p)
    (if (result i32) (local.get 0) (then (i32.add (i32.const 1) (call $small (i32.sub (local.get 0) (i32.const 1))))) (else (i32.const 0))))
  ;; Values of two slots, and operands under the call.
  (func $pairs (export "pairs") (type $p) (local $a i64) (local $b f64)
    (local.set $a (i64.extend_i32_u (local.get 0)))
    (if (result i32) (i64.eqz (local.get $a))
      (then (i32.const 0))
      (else (i32.wrap_i64 (i64.add (i64.const 1) (i64.extend_i32_u (call $pairs (i32.sub (local.get 0) (i32.const 1)))))))))
  (func $ping (export "turns") (type $p)
    (if (result i32) (local.get 0) (then (i32.add (call $pong (i32.sub (local.get 0) (i32.const 1)) (i64.const 7)) (i32.const 1))) (else (i32.const 0))))
  (func $pong (param i32 i64) (result i32) (local i32 i32 i32)
    (if (result i32) (local.get 0) (then (i32.add (call $ping (i32.sub (local.get 0) (i32.const 1))) (i32.const 1))) (else (i32.const 0))))
  ;; A frame of over 250 slots.
  (func $large (export "large") (type $p) (local $n i32) (local i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64)
    (if (result i32) (local.get 0) (then (i32.add (i32.const 1) (call $large (i32.sub (local.get 0) (i32.const 1))))) (else (i32.const 0))))
  (func $table (export "table") (type $p)
    (if (result i32) (local.get 0) (then (i32.add (i32.const 1) (call_indirect (type $p) (i32.sub (local.get 0) (i32.const 1)) (i32.const 0)))) (else (i32.const 0))))
  ;; Into another instance, and out of it again.
  (func (export "over") (type $p)
    (if (result i32) (local.get 0) (then (i32.add (i32.const 1) (call $over (i32.sub (local.get 0) (i32.const 1))))) (else (i32.const 0))))
  ;; Through a function of the host's that calls back in.
  (func (export "host") (type $p)
    (if (result i32) (local.get 0) (then (i32.add (i32.const 1) (call $host (i32.sub (local.get 0) (i32.const 1))))) (else (i32.const 0)))))
