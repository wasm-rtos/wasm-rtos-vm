;; Handles (decision 70): code images (wm_code_images) as a .wasm module. It keeps, by the number each module is
;; given, the size of the bytes it was loaded from and their first byte, and forgets it when the module is freed.
(module
  (memory (export "memory") 1)
  (global $top (mut i32) (i32.const 1024))
  (global $live (mut i32) (i32.const 0))
  (func (export "cabi_realloc") (param $old i32) (param $old_size i32) (param $align i32) (param $size i32)
        (result i32) (local $at i32)
    (local.set $at (global.get $top))
    (global.set $top (i32.add (global.get $top) (local.get $size)))
    (local.get $at))
  ;; loaded(module, bytes): 8 bytes at module * 8, the size and the first byte.
  (func (export "loaded") (param $module i32) (param $at i32) (param $size i32)
    (i32.store (i32.mul (local.get $module) (i32.const 8)) (local.get $size))
    (i32.store offset=4 (i32.mul (local.get $module) (i32.const 8)) (i32.load8_u (local.get $at)))
    (global.set $live (i32.add (global.get $live) (i32.const 1))))
  (func (export "freed") (param $module i32)
    (i64.store (i32.mul (local.get $module) (i32.const 8)) (i64.const 0))
    (global.set $live (i32.sub (global.get $live) (i32.const 1))))
  ;; For the test: what it keeps for a number, and how many it keeps.
  (func (export "size") (param $module i32) (result i32) (i32.load (i32.mul (local.get $module) (i32.const 8))))
  (func (export "live") (result i32) (global.get $live)))
