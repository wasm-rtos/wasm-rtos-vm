;; wm_module_stack_need: exports whose calls have a bound (straight calls, a
;; host function, calls through a table the module alone fills) and two
;; without one (a function calling itself, two calling each other).
(module
  (import "env" "h" (func $h (param i32 i32 i32) (result i32)))
  (type $t (func (param i32) (result i32)))
  (table 2 funcref)
  (elem (i32.const 0) $leaf $mid)
  (func $leaf (param i32) (result i32) (local i32 i32 i32)
    local.get 0 local.get 0 local.get 0 local.get 0 i32.add i32.add i32.add)
  (func $mid (param i32) (result i32) (local i32)
    i32.const 1 i32.const 2 i32.const 3
    (call $leaf (local.get 0))
    i32.add i32.add i32.add)
  (func $top (param i32) (result i32)
    i32.const 7 i32.const 8
    (call $mid (local.get 0))
    i32.add i32.add)
  (func (export "deep") (param i32) (result i32)
    i32.const 5 (call $top (local.get 0)) i32.add)
  (func (export "host") (param i32) (result i32)
    i32.const 9 (call $h (local.get 0) (i32.const 1) (i32.const 2)) i32.add)
  (func (export "ind") (param i32) (result i32)
    i32.const 4 (call_indirect (type $t) (local.get 0) (i32.const 1)) i32.add)
  (func (export "leaf") (param i32) (result i32) (call $leaf (local.get 0)))
  (func $r (export "rec") (param i32) (result i32)
    (if (result i32) (local.get 0) (then (call $r (i32.sub (local.get 0) (i32.const 1)))) (else (i32.const 0))))
  (func $a (param i32) (result i32) (call $b (local.get 0)))
  (func $b (param i32) (result i32) (if (result i32) (local.get 0) (then (call $a (i32.const 0))) (else (i32.const 1))))
  (func (export "pair") (param i32) (result i32) (call $a (local.get 0))))
