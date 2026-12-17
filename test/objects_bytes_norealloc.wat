;; Buffers (decision 69): a module whose methods take buffers but that has no cabi_realloc: refused.
(module
  (memory 1)
  (func (export "sum") (param i32 i32) (result i32) (i32.const 0)))
