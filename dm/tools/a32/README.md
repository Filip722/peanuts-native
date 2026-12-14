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

## Output files (format 1, `module.A32_FORMAT`)

`python3 -m a32 <module> <out dir>` writes, per module, four files. All integers are little-endian u32. Guest
addresses are module offsets (module base 0); host addresses are offsets into the code blob. The loader adds both bases.

`<name>.a32code`: a 32-byte header (`A32C`, format, `code_lo`, code size, reloc count, table count, 8 zero bytes), the
code blob, then the relocation list.
- The blob starts with the 16-byte exit veneer `ldr x16, #8; br x16; .quad 0`. Every exit branches to it. The loader
  writes the host exit stub's address into the quad.
- Each relocation is the blob offset of a `movz`+`movk` pair that holds a guest address. The loader adds the module's
  load address to the 32-bit value the pair encodes (`module.rebase` is the reference).

`<name>.a32table`: a 16-byte header (`A32T`, format, `code_lo`, count), then one entry per text word from `code_lo`. An
entry is the blob offset of that word's translation, or 0 when it has none. Translated code does not read the table
today: every indirect branch exits to the host's loop (`dm/host/a32/a32_rt.c`), which looks the target up there. x26
and x27 stay reserved for an inline lookup.

`<name>.a32image`: the guest image the host maps at the module's load address. A 72-byte header (`A32I`, format,
image size, bss size, then offset and size of text, read-only data and data, then the 32-byte build ID), then text,
read-only data and data at their module offsets. bss follows the image in memory and is zero.

`<name>.a32.log`: tab-separated lines with these keys:
- `coverage`: translated text words over all text words.
- `undef` / `undef_form`: reached words with no emitter, by form. Each becomes an `Exit.UNDEF` at run time.
- `thumb`: odd targets found. They are not translated.
- `unbounded_table_jumps`: table jumps whose bound was not found. Their cases reach the host's lookup.
- `undecoded_stops`: walks that met a word no pattern takes.
- `seconds`: wall time.

## Pattern letters

A letter that appears in two separate runs of a pattern becomes one field, the runs concatenated with the most
significant first. dynarmic's own matcher splits such runs into separate arguments instead. Three patterns do this, and
their emitters split the field back: VMAX/VMIN (integer), where `m` is Vd:Vm; VLD (all lanes), where `n` is Rn:count-1;
and VRINT{A,N,P,M}/VCVT{A,N,P,M}, where `m` is rm:Vm.
