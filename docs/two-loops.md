# The way to two loops

The engine has two loops that run programs: a tape of register code, and one
that runs WebAssembly in place. A program can go from one to the other while
it runs. This is how it came to that, from 23 to 25 December 2026: what we
wanted, what we tried, what failed, what the checks found and what is still
missing.

What was decided, with what is better and worse than before, is in
[decisions 72 and 73](decisions.md#73-two-loops-each-a-part). The numbers of
what was tried and dropped are in
[experiments.md](experiments.md#from-one-tape-to-two-loops). How it works now
is in [internals.md](internals.md#the-tape).

## What we wanted

- A program that can be stopped at any time and quickly, also from an
  interrupt.
- A program that moves while it runs: stopped on one device, it goes on on
  another, with another processor.
- One `.wasm` for all, from an Uno to a computer, from any compiler, with no
  tool to run on it first and no engine tuned to one board.
- The speed of the fastest interpreters, in little RAM. And it has to fit an
  Uno.

Loops may differ in speed and size, but there are things none of them may do
in its own way. We wrote them down once and tested every loop against them:

1. It runs the standard's `.wasm` as it is.
2. A stop leaves the state in WebAssembly's terms, so another loop on another
   device can go on from it.
3. There can be many programs at once. Switching keeps nothing on C's stack.
4. A request to stop is seen after at most 32 instructions.
5. Fuel is exact in total, however a run is cut into slices.
6. An access to paged memory may wait for its page. It is done once, never
   twice.
7. Bounds, traps and the depth of calls are checked. A program that fails
   does not take the system with it.
8. A host function that has to wait stops the program, not the system.
9. Short of RAM, the engine waits or refuses. It does not kill.
10. Several engines at once, on two cores, share nothing.
11. It is plain C11, with a `switch` where there is no computed goto, and any
    alignment a chip asks for.
12. Results are the same to the bit, NaN included, and so are the fuel used
    and the depth at which recursion traps.

## Where we started

There were two loops already. The register loop translated a function at its
first call and kept the result in a cache. The loop in place ran the module's
bytes, and took over when the register loop was stopped in the middle of a
segment or had no memory for its records.

The register loop was fast, and it stopped badly. On a Black Pill, one run of
CoreMark took 129 M cycles in one go and 2,012 M when it was stopped after
every 37 instructions. A slice of 1,000 instructions took up to 21.5 ms if its
code was not made yet. And the two loops had to agree in fuel, stops and
snapshots, so every change was made twice.

## The way

### 1. One loop for every board

The first idea was to replace both by one: translate a module once, as it
loads, into a tape of register code, and run that everywhere. The prototypes
ran all of WebAssembly 2.0 but SIMD, and they were fast. With ports to devices
they were too large for an Uno.

### 2. Why not plain WebAssembly?

If the bytes themselves could run fast enough, there would be nothing to
translate and nothing to keep. A model said it could be done: 181 M
instructions for CoreMark where our loop took 313. Built whole, it took 284,
and on the board it was 1% faster than the loop we had. A place where a
program may stop has to have its state written out, and that is where the
model's gain went.

### 3. The tape in pieces

A tape takes RAM, so we tried to keep only some of it: pieces made when they
are reached, dropped when there is no room. With 8 KB, CoreMark took 411 M
cycles where the whole tape takes 127, and a request to stop could wait 2.4 ms
for a piece to be made.

### 4. The tape made as it runs

The same with nothing kept but marks to begin from. With 16 KB it took 347 M
cycles, where the whole tape needs 123 M and 15.4 KB. Dropped too.

### 5. Segments

Everything else stands on this one. The tape is cut into segments of at most 32
instructions with one way in. Inside a segment values are folded and moves
disappear. Between two segments the state is exactly WebAssembly's, with every
local and every operand in its slot.

We expected to pay for that in speed. It cost nothing we could measure. And it
made stopping, saving and moving simple: the state is always there, and nothing
has to be translated back.

### 6. One byte changed

Another way to need no tape: the loader changes a single byte at the start of a
common run of instructions, and the loop then does the whole run at once. The
state stays WebAssembly's at every instruction. It reached about half the
tape's speed for the same flash, and on an AVR it took 93 KB.

### 7. The tape alone

So the engine was moved to the tape, and both old loops were taken out
([decision 72](decisions.md#72-one-loop-a-tape-of-segments)). It was fast and
predictable. But CoreMark's code needed 15 KB of RAM, programs could no longer
run from flash, and on an Uno the engine would have taken 47 KB of the 32 there
are. We had one loop, but not for every board.

### 8. Bytes, over the program

The tape was an array of 32-bit words. Written as bytes, it turned out shorter
than the WebAssembly it is made from, in every real program we tried. So it can
be written over the program while the program is read. CoreMark then needs
2.9 KB of heap besides its memory, where the register loop took 35.9, and it
runs faster as well.

### 9. An optimizer that is WebAssembly itself

If the translator does not fit a firmware, could it be a program? We built it as
a module and ran it in the loop in place. By the count of its instructions it
would take 2.2 s on a Cortex-M4 to translate CoreMark, and 67 s on an Uno. And
nobody checks the code it writes.

### 10. Two loops, one state

No loop did everything everywhere. The fast one needs a translator of 22.7 KB
on an AVR. The small one is four to five times slower. But the segments had
shown that a loop does not have to be the only one, as long as the state
between them is WebAssembly's.

So we stopped looking for one loop. There are two, each a part. A firmware lists
the one it needs, and a program stopped in one goes on in the other.

Before building it we tried it with two programs that shared no code, only a
file with the state. Nine test programs made 90 journeys with about 2,970 moves
between them, and every one ended with the right result, memory and fuel.

### 11. One engine

Then both went into one engine. Calls, fuel, traps, memory, numbers, host
functions and snapshots are written once, and a loop adds only what is its own
(`WmLoop`). Modules of both can run in one engine and call each other.

### 12. The kernel and the boards

The kernel lost its stores of translated code, as there is no such code any
more, and stopped keeping places in a program's stack. All its tests pass on
each loop.

Then we moved a whole running system, four programs that work, wait and talk to
each other, between an ESP32, a Black Pill and a computer, each with one loop
or the other: 36 journeys, 1,908 moves, and every result was that of a run
without moves.

### 13. Tasks share a module

The tape translates a whole module, also when only one function of it runs. So
fewer small programs fitted into RAM than before: 10 on a Black Pill where 11
did, 20 on an ESP32 where 24 did. Now tasks made from the same bytes share one
module, and 16 and 33 fit.

### 14. The same depth

The two old loops went equally deep into calls. The new ones did not: in 4 KB
of stack a small function could call itself 575 times on the tape and 383 times
in place. A program could work on one board and run out of stack on the next.
Now both loops lay the stack out alike, on every chip.

### 15. Programs of any size

All tests passed, and still something was wrong. We took the 51 large programs
the old engine could load, 300 KB to 26 MB each: compilers, language runtimes,
parsers. The tape refused 23 of them, and the loop in place 7. A return address
had 20 bits for its place, and a jump on the tape had 16. Now all 51 load in
both loops, and what one loop takes the other takes. CoreMark on the Black Pill
went from 12.25 to 12.00 with it. The frequent operations are the same code,
but it lies elsewhere in flash, and we do not tune for that.

### 16. A compiler as a test

The last check was a C compiler of 24 MB, with its assembler, linker and object
copier, all built as WebAssembly. They run in both loops and write the same
files as in another runtime, byte for byte, also when the compiler moves from
loop to loop 60 times on the way.

## What came out of it

- **Segments** of at most 32 instructions, with WebAssembly's exact state
  between them.
- **Code over its own source.** The tape lies where the program was. When a
  function's bytes are needed again, they are read from where the program came
  from.
- **A place is a function and an offset in its bytes.** Nothing of a loop is
  in a snapshot.
- **A function made again.** If one loop stopped a program where the other has
  no segment, that one function is translated once more with a segment there.
- **Stopping for free.** A request to stop exchanges the table the tape finds
  its operations by. A program that nobody stops pays nothing for it.
- **Fuel in bites.** The loop in place takes 32 units at a time and looks for a
  request to stop between two bites.
- **`WM_MORE`**: a host function that takes long does a piece a call.
  **`wm_answer`**: the engine knows where an answer that comes late has to go,
  in either loop and after a move.
- **One NaN** on every chip, so results are the same to the bit.

## What the checks found

| What was wrong | What found it |
|---|---|
| A stop asked for just as a run began left a wrong place and a wrong count | engines in four threads, with a fifth that asks for stops |
| On an ESP32 every number the tape read was a call of `memcpy`, 520 of them in the loop | builds for chips that cannot read a word at any address |
| NaN had other bits in 18 of 30 operations, depending on chip and loop | the same operations in 16 builds |
| After a move, the answer to a wait went into another variable, in functions of over 250 slots | the kernel's test that moves a whole system from loop to loop |
| Out of memory was reported as "function too large" or "not a snapshot of this module". The kernel would have ended the program where it could have made room and tried again | a test that refuses every request for memory in turn |
| 9.6 of the 11.4 KB that CoreMark's module takes were charged to nobody | counting what a task takes on the kernel |
| A host function that called back in 256 levels deep got a wrong answer without a word | the test of depth |
| In a program with over 1 MB of code, a call returned to a wrong place | laying the stack out anew |
| A memory page that could not be read back was saved as zeros. The old engine did that too | reading the code that saves paged memory |
| Saving paged memory went byte by byte | a time limit on the test server. It is ten times faster now |

## What it gave and what it cost

CoreMark under the kernel went from 14.57 to 19.44 on an ESP32 and from 11.00
to 12.00 on a Black Pill, with half the RAM. Stopping it after every 37
instructions made it 15 times slower before, and twice on the first form of the
tape. Against the fastest of the other interpreters on our bench, the tape was
1.19 times as fast on an ESP32, with 6 KB of heap where that one takes 15 to 21
(eight programs, the tape still a prototype).

The price: a tape has to be in RAM, a module is translated whole, and old
snapshots cannot be read. The loop in place is about as fast as it was. An Uno
has room for that loop, but not for snapshots with it, so programs do not move
to or from an Uno. The full list is in
[decision 73](decisions.md#73-two-loops-each-a-part).

## What we learned

- **Measure on a board.** On an emulator the plain loop of step 2 was 9% faster
  than the old one, on the board 1 to 3%.
- **One benchmark misleads.** The loop with one byte changed looked good on
  CoreMark and was slow on seven of eight other programs.
- **Tests do not have what nobody thought of.** Neither the standard's test
  suite nor our own nor the fuzzer had a program of over 1 MB.
- **Run a new test on the old code.** One of ours passed there too: it tested
  nothing, and was written again.
- **A limit in instructions is not a limit in time.** 32 instructions are a few
  microseconds, but 185 if all of them are divisions and roots of doubles on a
  chip that has none.

## What is missing

- A stop inside `memory.grow`, inside the table instructions, and while a large
  frame is zeroed.
- Segments cut by the time their instructions take.
- A tape that stays in flash.
- Native functions that can stop in their middle and go on later. We looked at
  ways to do it. Nothing is built.
- Quick snapshots of very large programs on the tape: a place is found by
  walking over all functions before it.
