;; A call short of heap for a frame (test/short.c): 64-bit accesses, which the
;; register loop does through its shared access, across every frame's end.
(module
  (memory (export "memory") 4)
  ;; At every 4 KiB step, an i64 across the frame's end.
  (func (export "fill") (param $pages i32) (result i32)
    (local $i i32) (local $end i32)
    (local.set $end (i32.mul (local.get $pages) (i32.const 65536)))
    (loop $l
      (i64.store offset=4092 (local.get $i) (i64.mul (i64.extend_i32_u (local.get $i)) (i64.const 0x9E3779B97F4A7C15)))
      (local.set $i (i32.add (local.get $i) (i32.const 4096)))
      (br_if $l (i32.lt_u (i32.add (local.get $i) (i32.const 4100)) (local.get $end))))
    (local.get $i))
  (func (export "sum") (param $pages i32) (result i32)
    (local $i i32) (local $end i32) (local $s i64)
    (local.set $end (i32.mul (local.get $pages) (i32.const 65536)))
    (loop $l
      (local.set $s (i64.add (local.get $s) (i64.load offset=4092 (local.get $i))))
      (local.set $i (i32.add (local.get $i) (i32.const 4096)))
      (br_if $l (i32.lt_u (i32.add (local.get $i) (i32.const 4100)) (local.get $end))))
    (i32.wrap_i64 (i64.xor (local.get $s) (i64.shr_u (local.get $s) (i64.const 32))))))
