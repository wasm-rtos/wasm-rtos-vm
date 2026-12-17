;; A counter whose scale takes i32s: of another type than the kind's method.
(module
  (func (export "add") (param i32) (result i32) (local.get 0))
  (func (export "total") (result i32) (i32.const 0))
  (func (export "scale") (param i32 i32) (result i32) (local.get 0))
  (func (export "check") (param i32) (result i32) (local.get 0)))
