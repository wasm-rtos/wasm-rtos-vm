(module
  (import "env" "add" (func $add (param i32 i32) (result i32)))
  (import "extra" "twice" (func $twice (param i32) (result i32)))
  (func (export "run") (param $n i32) (result i32)
    (call $twice (call $add (local.get $n) (i32.const 1)))))
