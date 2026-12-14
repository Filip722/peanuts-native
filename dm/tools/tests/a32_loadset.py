"""Writes a synthetic two-module set for the device loader test (dm/host/a32/test/a32_load_test.c): files a.* and b.*
as the a32 CLI writes them. Module a defines a function a_get (returns 7) and data a_val (1234, then 66). Module b's
b_main imports both and host_fn, through each relocation type a 32-bit game uses, and returns
a_val + *(&a_val + 4) + a_get() + host_fn() + its own relocated word (5): 2312 when host_fn returns 1000."""
import os, sys, tempfile
sys.path[:0] = [os.path.dirname(__file__), os.path.join(os.path.dirname(__file__), '..')]
import nso   # noqa: E402
import a32_fixture as fx   # noqa: E402
from a32_diff import asm   # noqa: E402
from a32_prog import Prog, regs   # noqa: E402
from a32.module import translate_module, write, write_image   # noqa: E402
from a32.nso32 import read_module32   # noqa: E402


def module_a():
    p = Prog().label('a_get').w(asm('arm_MOV_imm', d=0, v=7)).w(asm('arm_BX', m=14))
    words, L = p.assemble(fx.CODE)
    _, data_at = fx.module(words, data_words=[1234, 66])
    raw, _ = fx.module(words, symbols=[('a_get', L['a_get'], True), ('a_val', data_at, False)], data_words=[1234, 66])
    return raw


def module_b():
    def lit(name): return lambda a, L: asm('arm_LDR_lit', u=1, t=1 if name != 'lit_get' and name != 'lit_host' else 2, v=L[name] - a - 8)
    p = Prog().label('b_main')
    p.w(asm('arm_STMDB', n=13, w=1, x=regs(4, 14)))
    p.w(lit('lit_val')).w(asm('arm_LDR_imm', p=1, u=1, n=1, t=4, v=0))             # r4 = a_val (GLOB_DAT)
    p.w(lit('lit_abs')).w(asm('arm_LDR_imm', p=1, u=1, n=1, t=1, v=0))             # r1 = *(&a_val + 4) (ABS32, addend 4)
    p.w(asm('arm_ADD_reg', d=4, n=4, m=1))
    p.w(lit('lit_get')).w(asm('arm_BLX_reg', m=2)).w(asm('arm_ADD_reg', d=4, n=4, m=0))    # + a_get() (JUMP_SLOT)
    p.w(lit('lit_host')).w(asm('arm_BLX_reg', m=2)).w(asm('arm_ADD_reg', d=4, n=4, m=0))   # + host_fn() (bound by the host)
    p.w(lit('lit_rel')).w(asm('arm_LDR_imm', p=1, u=1, n=1, t=1, v=0))             # + 5 through a RELATIVE word
    p.w(asm('arm_ADD_reg', d=0, n=4, m=1))
    p.w(asm('arm_LDM', n=13, w=1, x=regs(4, 15)))
    for k in ('lit_val', 'lit_abs', 'lit_get', 'lit_host', 'lit_opt'): p.label(k).w(4 if k == 'lit_abs' else 0)
    p.label('lit_rel').addr_of('b_data')
    syms = lambda L: [('b_main', L['b_main'], True), ('a_val', 0, False), ('a_get', 0, True), ('host_fn', 0, True),
                      ('opt_fn', 0, True, True)]   # a weak import nothing defines
    words, L = p.assemble(fx.CODE, {'b_data': 0})
    _, data_at = fx.module(words, symbols=syms(L), data_words=[5])
    words, L = p.assemble(fx.CODE, {'b_data': data_at})
    rel = [(L['lit_val'], fx.R_ARM_GLOB_DAT, 2), (L['lit_abs'], fx.R_ARM_ABS32, 2), (L['lit_get'], fx.R_ARM_JUMP_SLOT, 3),
           (L['lit_host'], fx.R_ARM_JUMP_SLOT, 4), (L['lit_rel'], fx.R_ARM_RELATIVE, 0), (L['lit_opt'], fx.R_ARM_GLOB_DAT, 5)]
    raw, _ = fx.module(words, symbols=syms(L), relocs=rel, data_words=[5])
    return raw


def write_set(out):
    os.makedirs(out, exist_ok=True)
    for name, raw in (('a', module_a()), ('b', module_b())):
        m = nso.load(raw, name)
        img = bytes(m.image)
        tr = translate_module(img, m.segments, read_module32(img))
        write(tr, os.path.join(out, name + '.a32code'), os.path.join(out, name + '.a32table'))
        write_image(m, os.path.join(out, name + '.a32image'))


if __name__ == '__main__':
    write_set(sys.argv[1] if len(sys.argv) > 1 else tempfile.mkdtemp())
