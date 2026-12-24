# The segment loop (experiment)

One interpreter meant to replace both loops of the engine: as fast as the
register loop, stopped and moved as easily as the loop in place. It is not
used by the engine yet and changes nothing in it. What was measured and what
was rejected on the way is in
[docs/experiments.md](../docs/experiments.md#a-tape-of-segments).

A module is checked and translated once, at installation, into a tape. The
tape is made of segments: at most `CV_SEGMENT` (32) WebAssembly instructions
in a row with one way in. **Between two segments the machine is exactly
WebAssembly's.** A segment's first word holds its cost in fuel and the
instruction it begins with.

| Need | How |
|---|---|
| Fuel | counted per instruction, paid per segment; short of a segment, exactly the operations that fit run |
| A timer | sets `CvFiber.requested`; the loop stops at the next segment |
| Coroutines | a `CvFiber` and its slots; no C stack is kept |
| Snapshots, moving | `cv_save`, `cv_restore`: places in the `.wasm`, slots, fuel; no addresses |
| Long operations | `memory.fill`, `copy`, `init` go in pieces, what is left in their operands' slots; paid once |
| Drivers | an import may wait half way the same way |
| Code from anywhere | the tape in addressed memory, or by lines of 72 bytes from a store |

`segment/check.sh` runs everything: the spec suite in slices of fuel, with the
tape in a store and memory in pages; random programs against the loop in
place, every slot compared at every segment; moves at every stop; a timer on
another thread.

## Open

- **An Uno**: 36,978 bytes of flash with imports, 32,256 there are. Until it
  fits, the loop in place cannot go.
- **Boards**: the speeds are an emulator's estimate; boards were 1.09 to 1.20
  times slower than it for other loops.
- `memory.grow`, tables in bulk, zeroing a call's locals and installation are
  not bounded in time; the length of a segment in time is not known either,
  only in instructions.
- `cv_save` across instances is written but not tested; a call of a host's
  function through a table has no place until it returns.
- A function of over 256 KB is refused.
- The engine's API, its paging, profiles and snapshots (`WMS1`) are not joined.
