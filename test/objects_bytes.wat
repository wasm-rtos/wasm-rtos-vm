;; Buffers (decision 69): the bytes kind of test/objects.c as a .wasm module. Its cabi_realloc hands out the
;; memory after the bytes it handed before (old bytes copied), as the Component Model's realloc does.
(module
  (memory (export "memory") 1)
  (global $top (mut i32) (i32.const 1024))
  (func (export "cabi_realloc") (param $old i32) (param $old_size i32) (param $align i32) (param $size i32)
        (result i32) (local $at i32)
    (local.set $at (global.get $top))
    (global.set $top (i32.add (global.get $top) (local.get $size)))
    (memory.copy (local.get $at) (local.get $old) (local.get $old_size))
    (local.get $at))
  ;; sum(data): the sum of data's bytes.
  (func (export "sum") (param $at i32) (param $n i32) (result i32) (local $s i32)
    (block $done (loop $next
      (br_if $done (i32.eqz (local.get $n)))
      (local.set $s (i32.add (local.get $s) (i32.load8_u (local.get $at))))
      (local.set $at (i32.add (local.get $at) (i32.const 1)))
      (local.set $n (i32.sub (local.get $n) (i32.const 1)))
      (br $next)))
    (local.get $s))
  ;; fill(out, value): out's bytes all value; how many.
  (func (export "fill") (param $at i32) (param $n i32) (param $value i32) (result i32)
    (memory.fill (local.get $at) (local.get $value) (local.get $n))
    (local.get $n))
  ;; copy(from, to): from's bytes into to, reversed; how many.
  (func (export "copy") (param $from i32) (param $n i32) (param $to i32) (param $m i32) (result i32) (local $i i32)
    (if (i32.gt_u (local.get $n) (local.get $m)) (then (return (i32.const -7))))
    (block $done (loop $next
      (br_if $done (i32.ge_u (local.get $i) (local.get $n)))
      (i32.store8 (i32.add (local.get $to) (local.get $i))
        (i32.load8_u (i32.add (local.get $from) (i32.sub (i32.sub (local.get $n) (local.get $i)) (i32.const 1)))))
      (local.set $i (i32.add (local.get $i) (i32.const 1)))
      (br $next)))
    (local.get $n)))
