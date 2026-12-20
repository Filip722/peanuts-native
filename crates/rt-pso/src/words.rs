// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
//! Word-level facts about SPIR-V instructions that several rewrites share (`spv_op_literal` and
//! `spv_switch_words` in `engine/gfx/vk_android/vka_spvpatch.c`).

/// A zeroed table of `n` entries, or `None` when it cannot be had (C: a failed `calloc`).
pub(crate) fn table<T: Clone + Default>(n: usize) -> Option<Vec<T>> {
    let mut v = Vec::new();
    v.try_reserve_exact(n).ok()?;
    v.resize(n, T::default());
    Some(v)
}

const OP_UNDEF: u32 = 1;
const OP_LINE: u32 = 8;
const OP_EXT_INST: u32 = 12;
const OP_CONSTANT: u32 = 43;
const OP_CONSTANT_NULL: u32 = 46;
const OP_SPEC_CONSTANT: u32 = 50;
const OP_SPEC_CONSTANT_OP: u32 = 52;
const OP_FUNCTION: u32 = 54;
const OP_VARIABLE: u32 = 59;
const OP_LOAD: u32 = 61;
pub(crate) const OP_SWITCH: u32 = 251;

/// Words per case literal of an OpSwitch on selector `sel`: 2 when it is a 64-bit integer (`t_u64` / `t_i64`, 0
/// when the module has none), 1 otherwise. Looked up among the function bodies (from `first_fn`) and the global
/// undefs and constants.
pub(crate) fn switch_words(w: &[u32], first_fn: usize, sel: u32, t_u64: u32, t_i64: u32) -> u32 {
    if t_u64 == 0 && t_i64 == 0 {
        return 1;
    }
    let mut j = 5;
    while j < w.len() {
        let (op, len) = (w[j] & 0xffff, (w[j] >> 16) as usize);
        if len == 0 || j + len > w.len() {
            break;
        }
        if (j >= first_fn
            || matches!(
                op,
                OP_UNDEF | OP_CONSTANT | OP_CONSTANT_NULL | OP_SPEC_CONSTANT | OP_SPEC_CONSTANT_OP
            ))
            && op != OP_FUNCTION
            && op != OP_VARIABLE
            && len >= 3
            && w[j + 2] == sel
            && (w[j + 1] == t_u64 || w[j + 1] == t_i64)
        {
            return 2;
        }
        j += len;
    }
    1
}

/// Whether operand word `k` (1..len-1) of the function-body instruction `ins` (opcode `op`) is a pure literal
/// rather than an id; `sw` is [`switch_words`] for an OpSwitch.
pub(crate) fn op_literal(op: u32, k: usize, ins: &[u32], sw: u32) -> bool {
    let sw = sw as usize;
    match op {
        OP_LINE => k >= 2,
        OP_EXT_INST => k == 4,
        OP_FUNCTION => k == 3,
        OP_LOAD => k == 4 || (k == 5 && ins[4] & 2 != 0),
        62 | 63 => k == 3 || (k == 4 && ins[3] & 2 != 0), // OpStore, OpCopyMemory: memory operands [, Aligned]
        79 => k >= 5,                                     // OpVectorShuffle component indices
        81 => k >= 4,                                     // OpCompositeExtract indices
        82 => k >= 5,                                     // OpCompositeInsert indices
        87 | 88 | 91 | 92 | 95 | 98 => k == 5,            // sample, fetch, read: image operands
        89 | 90 | 93 | 94 | 96 | 97 => k == 6,            // Dref samples, gathers: image operands
        99 => k == 4,                                     // OpImageWrite image operands
        246 => k >= 3,                                    // OpLoopMerge control and parameters
        247 => k == 2,                                    // OpSelectionMerge control
        250 => k >= 4,                                    // OpBranchConditional weights
        OP_SWITCH => k >= 3 && (k - 3) % (sw + 1) < sw,   // case literals, sw words each
        _ => false,
    }
}
