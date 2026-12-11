;; wm_module_stack_need: a table the host sees can hold any function, so a
;; call through it, or a call reaching one, has no bound; a direct call
;; beside it still has one.
(module
  (type $t (func (param i32) (result i32)))
  (table (export "table") 1 funcref)
  (elem (i32.const 0) $leaf)
  (func $leaf (param i32) (result i32) local.get 0)
  (func $ind (export "ind") (param i32) (result i32) (call_indirect (type $t) (local.get 0) (i32.const 0)))
  (func (export "via") (param i32) (result i32) (call $ind (local.get 0)))
  (func (export "direct") (param i32) (result i32) (call $leaf (local.get 0))))
