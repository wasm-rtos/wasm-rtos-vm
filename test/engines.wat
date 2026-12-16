;; A program for test/engines.c: it calls the host's env.hi, and keeps a count in its memory.
(module
  (import "env" "hi" (func $hi (result i32)))
  (memory 1)
  (func (export "run") (result i32)
    (i32.store (i32.const 0) (i32.add (i32.load (i32.const 0)) (i32.const 1)))
    (i32.add (call $hi) (i32.mul (i32.load (i32.const 0)) (i32.const 10)))))
