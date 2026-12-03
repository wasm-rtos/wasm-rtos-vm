;; Decision 33: a call within the instance needs no object; a function has one
;; object in an instance, made the first time it is a value, whichever way.
(module
  (type $v (func (result i32)))
  (table (export "table") 1 funcref)
  (elem (i32.const 0) $b)
  (elem declare func $c)
  ;; a calls c within the instance
  (func $a (export "a") (result i32) (i32.add (call $c) (i32.const 1)))
  (func $b (result i32) (i32.const 7))
  (func $c (result i32) (i32.const 41))
  (func (export "b_through_table") (result i32) (call_indirect (type $v) (i32.const 0)))
  (func (export "ref_b") (result funcref) (ref.func $b))
  (func (export "ref_c") (result funcref) (ref.func $c)))
