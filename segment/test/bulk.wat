;; Long fills and copies, over themselves both ways: stopped in the middle by a timer.
(module (memory 1 1) (global (mut i32) (i32.const 3)) (global (mut i64) (i64.const -3))
  (func (export "run") (result i32) (local $n i32)
    (local.set $n (i32.const 60))
    (loop $again
      (memory.fill (i32.const 1) (i32.add (local.get $n) (i32.const 7)) (i32.const 30000))
      (memory.copy (i32.const 20000) (i32.const 5) (i32.const 40001))
      (memory.copy (i32.const 9) (i32.const 20003) (i32.const 40000))
      (i32.store (local.get $n) (local.get $n))
      (br_if $again (local.tee $n (i32.sub (local.get $n) (i32.const 1)))))
    (i32.add (i32.load (i32.const 40000)) (i32.load (i32.const 30)))))
