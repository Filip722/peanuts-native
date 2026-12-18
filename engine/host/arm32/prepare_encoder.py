"""Prepare the pinned nxnative instruction encoder in a private build directory."""
from hashlib import sha1
from pathlib import Path
import sys

# Return ring: a call records {guest return, translated return} for its thread and calls with bl/blr; the dispatcher
# sends a return to the newest record straight back with ret, which the CPU predicts. The translator converts one word
# at a time, so a translated return is always the translation of its guest return: a hit gives the lookup's own answer,
# and anything else (switch tables, unwinding, recursion deeper than the ring) falls through to the lookup.
# x22 and x24 point at the ring's host and guest halves, w23 is the byte index of the newest entry.
RING_HEADER = [
    ("#define ARM32_CTX_CALL_LR_OFF    0x198\n",
     "#define ARM32_CTX_CALL_LR_OFF    0x198\n"
     "#define ARM32_CTX_RING_TOP_OFF   0x1A0\n"
     "#define ARM32_CTX_RING_HOST_OFF  0x1A8\n"
     "#define ARM32_CTX_RING_GUEST_OFF 0x3A8\n"
     "#define ARM32_RING_MASK          0x1F8   // 64 entries of 8 bytes\n"),
    ("    uint64_t call_lr;          // +0x198\n",
     "    uint64_t call_lr;          // +0x198\n"
     "    uint32_t ring_top;         // +0x1A0: byte index of the newest ring entry\n"
     "    uint32_t ring_pad;         // +0x1A4\n"
     "    uint64_t ring_host[64];    // +0x1A8: translated return addresses (0: empty)\n"
     "    uint64_t ring_guest[64];   // +0x3A8: guest return addresses\n"),
    ('_Static_assert(offsetof(arm32_ctx_t, host_sp_save) == ARM32_CTX_HOST_SP_OFF, "host_sp_save");\n',
     '_Static_assert(offsetof(arm32_ctx_t, host_sp_save) == ARM32_CTX_HOST_SP_OFF, "host_sp_save");\n'
     '_Static_assert(offsetof(arm32_ctx_t, ring_top) == ARM32_CTX_RING_TOP_OFF, "ring_top");\n'
     '_Static_assert(offsetof(arm32_ctx_t, ring_host) == ARM32_CTX_RING_HOST_OFF, "ring_host");\n'
     '_Static_assert(offsetof(arm32_ctx_t, ring_guest) == ARM32_CTX_RING_GUEST_OFF, "ring_guest");\n'),
]
RING_ENTRY = [
    ("    str w21,      [x19, #ARM32_CTX_QGE_OFF]\n",
     "    str w21,      [x19, #ARM32_CTX_QGE_OFF]\n"
     "    str w23,      [x19, #ARM32_CTX_RING_TOP_OFF]\n"),
    ("    ldr w21,      [x19, #ARM32_CTX_QGE_OFF]\n",
     "    ldr w21,      [x19, #ARM32_CTX_QGE_OFF]\n"
     "    ldr w23,      [x19, #ARM32_CTX_RING_TOP_OFF]\n"
     "    add x22, x19, #ARM32_CTX_RING_HOST_OFF\n"
     "    add x24, x19, #ARM32_CTX_RING_GUEST_OFF\n"),
    ("_arm32_dispatch_indirect:\n    mrs x25, nzcv\n",
     "_arm32_dispatch_indirect:\n"
     "    // A return to the newest recorded call goes straight back. No flags change on this path.\n"
     "    ldr x16, [x24, x23]\n"
     "    sub x16, x16, x17\n"
     "    cbnz x16, .Lring_miss\n"
     "    ldr x16, [x22, x23]\n"
     "    cbz x16, .Lring_miss\n"
     "    sub w23, w23, #8\n"
     "    and w23, w23, #ARM32_RING_MASK\n"
     "    ret x16\n"
     ".Lring_miss:\n"
     "    mrs x25, nzcv\n"),
]
RING_ENCODER = [
    ("static void emit_fallback(emit_t *e, uint32_t raw_word) {\n",
     "// Record {w14, the address after the following bl/blr} as the newest ring entry. Flags untouched.\n"
     "static void emit_ring_push(emit_t *e) {\n"
     "    emit(e, a64_add_imm(0, 0, 23, 23, 8, 0));                          // add w23, w23, #8\n"
     "    emit(e, 0x12000000u | (29u << 16) | (5u << 10) | (23u << 5) | 23u); // and w23, w23, #0x1f8\n"
     "    emit(e, 0xF8206800u | (23u << 16) | (24u << 5) | 14u);             // str x14, [x24, x23]\n"
     "    emit(e, 0x10000070u);                                              // adr x16, #12: past str and the call\n"
     "    emit(e, 0xF8206800u | (23u << 16) | (22u << 5) | 16u);             // str x16, [x22, x23]\n"
     "}\n\n"
     "static void emit_fallback(emit_t *e, uint32_t raw_word) {\n"),
    ("        if (link) emit_load_guest_pc(e, 14, e->cur_off + 4, REG_X15);\n"
     "        if (target >= 0 && target < (int64_t)e->text_size && (target & 3) == 0) {\n"
     "            add_fixup(e, (uint32_t)e->len, (uint32_t)target);\n"
     "            emit(e, a64_b(0));\n"
     "        } else {\n"
     "            emit_load_guest_pc(e, REG_X17, (uint32_t)target, REG_X15);\n"
     "            emit(e, a64_br(REG_DISP));\n"
     "        }\n",
     "        int near = target >= 0 && target < (int64_t)e->text_size && (target & 3) == 0;\n"
     "        if (link) emit_load_guest_pc(e, 14, e->cur_off + 4, REG_X15);\n"
     "        if (!near) emit_load_guest_pc(e, REG_X17, (uint32_t)target, REG_X15);\n"
     "        if (link) emit_ring_push(e);\n"
     "        if (near) {\n"
     "            add_fixup(e, (uint32_t)e->len, (uint32_t)target);\n"
     "            emit(e, link ? 0x94000000u : a64_b(0)); // the fixup keeps bl or b\n"
     "        } else {\n"
     "            emit(e, link ? a64_blr(REG_DISP) : a64_br(REG_DISP));\n"
     "        }\n"),
    ("                emit_load_guest_pc(e, 14, e->cur_off + 4, REG_X15);\n"
     "                emit_indirect_branch(e, REG_X17);\n"
     "                ok = 1;\n"
     "            } else if (op == 3 && op2 == 1) { // CLZ Rd, Rm\n",
     "                emit_load_guest_pc(e, 14, e->cur_off + 4, REG_X15);\n"
     "                emit_ring_push(e);\n"
     "                emit(e, a64_blr(REG_DISP));\n"
     "                ok = 1;\n"
     "            } else if (op == 3 && op2 == 1) { // CLZ Rd, Rm\n"),
]


def patch(text, changes):
    # Each change must match exactly once, so a moved pin fails here instead of building something else.
    for old, new in changes:
        if text.count(old) != 1:
            raise ValueError('PN change does not match the pinned nxnative source: ' + old.strip().splitlines()[0])
        text = text.replace(old, new)
    return text


# seedds/nxnative 3886f9fb13ee4eefca904d7d52aa7b17dc6380bf, MIT.
# Also accepts the unmodified source subset with LICENSE-nxnative.
def prepare(source, out):
    def read(path, blob):
        data = (source / path).read_bytes()
        if sha1(b'blob %d\0' % len(data) + data).hexdigest() != blob:
            raise ValueError(f'Unexpected nxnative revision in {path}')
        return data.decode('utf-8')

    license_path = 'LICENSE-nxnative' if (source / 'LICENSE-nxnative').is_file() else 'LICENSE'
    license_text = read(license_path, 'ed93689ad6ab59c679f8f92bc05ccf50f4352adc')
    header = patch(read('dm/host/arm32.h', 'a56054f3aabe83612667f299169729941a3c26fc'), RING_HEADER)
    entry = patch(read('dm/host/arm32_entry.S', 'fca40be58f3e915fa96629b0a1c4187d025885f0'), RING_ENTRY)
    src = read('dm/tools/arm32_xlate.c', '0a87afd421f3333ca7a4215f399b22b21e99e2de')
    # Keep the encoder and decoder together. PN owns all storage, fixups and I/O.
    regs = src[src.index('#define REG_SP'):src.index('// ---- Dynamic code buffer')]
    enc = patch(src[src.index('// ---- AArch64 encoders'):src.index('// ---- Minimal LZ4')], RING_ENCODER)
    # A backward ARM branch has a negative displacement. Shifting it is undefined in C.
    enc = enc.replace('((int64_t)imm24 << 2)', '((int64_t)imm24 * 4)')
    out.mkdir(parents=True, exist_ok=True)
    (out / 'LICENSE-nxnative').write_text(license_text)
    (out / 'arm32.h').write_text(header)
    (out / 'arm32_entry.S').write_text(entry)
    (out / 'a32_encoder.inc').write_text('/*\n' + license_text + '*/\n' + regs + enc)


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit('usage: prepare_encoder.py <nxnative source root> <build directory>')
    prepare(Path(sys.argv[1]), Path(sys.argv[2]))
