# a32: ahead-of-time translation of 32-bit (AArch32) Switch code

32-bit Switch games cannot run the way Peanuts Native runs 64-bit ones (the code patched a little and executed
directly): the instruction set differs and every pointer is 4 bytes. This package translates a 32-bit module's ARM-mode
code into AArch64 machine code ahead of time, during the app's own Prepare step on the phone, so the game runs as native
code with no JIT and no PC step. It is standard-library Python so that it runs in the phone's Python; tests use Unicorn
and Capstone on a PC and skip without them.

- `arm_table.py`: the A32, VFP and ASIMD instruction patterns, ported from dynarmic (0BSD, `DYNARMIC-LICENSE.txt`); the
  upstream commit is in the file's header. Not edited by hand.
- `decode.py`: the decoder, with dynarmic's matching order.

Thumb code is not translated: a Thumb entry is reported as an error naming its address.

## Decoder coverage

Against Capstone on 100,000 random words, every word Capstone takes that this decoder does not is either a compare with
nonzero bits in its should-be-zero destination field, a privileged LDM/STM with `^`, or another encoding with nonzero
should-be-zero (or zero should-be-one) bits. dynarmic rejects those by design and compilers do not emit them; the bar is
zero undecoded words in the code a game actually reaches.
