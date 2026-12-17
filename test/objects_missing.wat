;; A counter without scale, a method its kind may lack: the object's scale is NULL.
(module
  (func (export "add") (param i32) (result i32) (local.get 0))
  (func (export "total") (result i32) (i32.const 0))
  (func (export "check") (param i32) (result i32) (local.get 0)))
