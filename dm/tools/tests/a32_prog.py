"""A tiny label assembler and the fixture program for the a32 discovery and module tests: fib, a jump table (both A32
forms), setjmp/longjmp emulated through lr, a function reached only through a data pointer. No game code."""
import struct

from a32_diff import asm

MAGIC_LR = 0xFFF00000     # the initial lr: returning to it ends a run


def regs(*r): return sum(1 << x for x in r)


class Prog:
    """items: ('label', name) | ('word', fn(addr, labels) -> int); assembled at a base address"""

    def __init__(self): self.items = []

    def label(self, name): self.items.append(('label', name)); return self

    def w(self, word_or_fn): self.items.append(('word', word_or_fn if callable(word_or_fn) else (lambda a, L, v=word_or_fn: v))); return self

    def b(self, name, c='al', link=False):
        return self.w(lambda a, L: asm('arm_BL' if link else 'arm_B', c=c, v=((L[name] - a - 8) >> 2) & 0xFFFFFF))

    def addr_of(self, name): return self.w(lambda a, L: L[name])   # an absolute address word (needs R_ARM_RELATIVE)

    def assemble(self, base, extra=None):
        labels, a = dict(extra or {}), base
        for kind, x in self.items:
            if kind == 'label': labels[x] = a
            else: a += 4
        out, a = [], base
        for kind, x in self.items:
            if kind == 'word':
                out.append(x(a, labels) & 0xFFFFFFFF)
                a += 4
        return out, labels


def program():
    """main(r0 = n) -> fib(n) put through the jump table with index n & 3, then through the setjmp/longjmp pair, then
    added to the result of the function reached only through the data pointer at 'fptr'. Returns the Prog and the names
    whose words need R_ARM_RELATIVE (as (label of the word, its index offset)). The caller places 'buf' and 'fptr'."""
    p = Prog()
    p.label('main')
    p.w(asm('arm_STMDB', n=13, w=1, x=regs(4, 5, 14)))
    p.w(asm('arm_MOV_reg', d=4, m=0))
    p.b('fib', link=True)
    p.w(asm('arm_MOV_reg', d=1, m=0))
    p.w(asm('arm_AND_imm', d=0, n=4, v=3))
    p.b('sw', link=True)
    p.b('jmpdemo', link=True)
    p.w(asm('arm_MOV_reg', d=5, m=0))
    p.w(lambda a, L: asm('arm_LDR_lit', u=1, t=1, v=L['lit_fptr'] - a - 8))
    p.w(asm('arm_LDR_imm', p=1, u=1, n=1, t=1, v=0))      # r1 = *fptr
    p.w(asm('arm_MOV_reg', d=0, m=4))
    p.w(asm('arm_BLX_reg', m=1))
    p.w(asm('arm_ADD_reg', d=0, n=0, m=5))
    p.w(asm('arm_LDM', n=13, w=1, x=regs(4, 5, 15)))
    p.label('lit_fptr').addr_of('fptr')

    p.label('fib')
    p.w(asm('arm_CMP_imm', n=0, v=2))
    p.w(asm('arm_BX', c='cc', m=14))
    p.w(asm('arm_STMDB', n=13, w=1, x=regs(4, 5, 14)))
    p.w(asm('arm_MOV_reg', d=4, m=0))
    p.w(asm('arm_SUB_imm', d=0, n=4, v=1))
    p.b('fib', link=True)
    p.w(asm('arm_MOV_reg', d=5, m=0))
    p.w(asm('arm_SUB_imm', d=0, n=4, v=2))
    p.b('fib', link=True)
    p.w(asm('arm_ADD_reg', d=0, n=0, m=5))
    p.w(asm('arm_LDM', n=13, w=1, x=regs(4, 5, 15)))

    p.label('sw')   # ldr pc, [pc, r0, lsl #2] form: a table of addresses
    p.w(asm('arm_CMP_imm', n=0, v=2))
    p.w(asm('arm_LDR_reg', c='ls', p=1, u=1, n=15, t=15, m=0, v=2))
    p.b('sw_default')
    p.label('sw_table').addr_of('sw0').addr_of('sw1').addr_of('sw2')
    p.label('sw0').w(asm('arm_ADD_imm', d=0, n=1, v=1)).w(asm('arm_BX', m=14))
    p.label('sw1').w(asm('arm_ADD_reg', d=0, n=1, m=1)).w(asm('arm_B', v=0xFFFFFF)).w(asm('arm_BX', m=14))   # b to the next word: the bx
    p.label('sw2').w(asm('arm_EOR_imm', d=0, n=1, v=0x55)).b('sw_add')
    p.label('sw_default').w(asm('arm_MOV_reg', d=0, m=1)).w(asm('arm_BX', m=14))
    p.label('sw_add')   # add pc, pc, r2, lsl #2 form: a table of branches; adds 10 * (r0 & 1)
    p.w(asm('arm_AND_imm', d=2, n=0, v=1))
    p.w(asm('arm_CMP_imm', n=2, v=1))
    p.w(asm('arm_ADD_reg', c='ls', d=15, n=15, m=2, v=2))
    p.b('sw_default')
    p.label('sa_table').b('sa0').b('sa1')
    p.label('sa0').w(asm('arm_BX', m=14))
    p.label('sa1').w(asm('arm_ADD_imm', d=0, n=0, v=10)).w(asm('arm_BX', m=14))

    p.label('jmpdemo')
    p.w(asm('arm_STMDB', n=13, w=1, x=regs(4, 14)))
    p.w(asm('arm_MOV_reg', d=4, m=0))
    p.b('setjmp_like', link=True)
    p.w(asm('arm_CMP_imm', n=0, v=0))
    p.b('after', c='ne')
    p.w(asm('arm_ADD_imm', d=4, n=4, v=7))
    p.b('longjmp_like', link=True)
    p.w(asm('arm_UDF'))
    p.label('after')
    p.w(asm('arm_ADD_reg', d=0, n=4, m=0))
    p.w(asm('arm_LDM', n=13, w=1, x=regs(4, 15)))
    p.label('setjmp_like')
    p.w(lambda a, L: asm('arm_LDR_lit', u=1, t=1, v=L['lit_buf'] - a - 8))
    p.w(asm('arm_STR_imm', p=1, u=1, n=1, t=14, v=0))
    p.w(asm('arm_STR_imm', p=1, u=1, n=1, t=13, v=4))
    p.w(asm('arm_MOV_imm', d=0, v=0))
    p.w(asm('arm_BX', m=14))
    p.label('longjmp_like')
    p.w(lambda a, L: asm('arm_LDR_lit', u=1, t=1, v=L['lit_buf'] - a - 8))
    p.w(asm('arm_LDR_imm', p=1, u=1, n=1, t=13, v=4))
    p.w(asm('arm_MOV_imm', d=0, v=1))
    p.w(asm('arm_LDR_imm', p=1, u=1, n=1, t=15, v=0))
    p.label('lit_buf').addr_of('buf')

    p.label('hidden')   # reached only through the data pointer at fptr: r0 * 3
    p.w(asm('arm_ADD_reg', d=0, n=0, m=0, v=1))
    p.w(asm('arm_BX', m=14))
    p.label('call_via')   # r0 = (r1)(r0) + 1: a call through a register (the runtime test points r1 at a bridge address)
    p.w(asm('arm_STMDB', n=13, w=1, x=regs(4, 14)))
    p.w(asm('arm_BLX_reg', m=1))
    p.w(asm('arm_ADD_imm', d=0, n=0, v=1))
    p.w(asm('arm_LDM', n=13, w=1, x=regs(4, 15)))
    p.label('call_svc')   # svc #0x27 (OutputDebugString) then return r0
    p.w(asm('arm_SVC', v=0x27))
    p.w(asm('arm_BX', m=14))
    p.label('junk').w(0xE7F000F0).w(0x12345678)   # after the last return: never reached
    return p


def reference(n):
    """the program's result computed in Python (the tests check both runs against it too)"""
    def fib(k): return k if k < 2 else fib(k - 1) + fib(k - 2)
    v = fib(n)
    i = n & 3
    if i == 0: v = v + 1
    elif i == 1: v = v + v
    elif i == 2:
        v ^= 0x55
        v += 10 * (v & 1)
    v = v + 7 + 1   # jmpdemo: +7 before the longjmp, + the 1 setjmp returns the second time
    return (v + n * 3) & 0xFFFFFFFF
