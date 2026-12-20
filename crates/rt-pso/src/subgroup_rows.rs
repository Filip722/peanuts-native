// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
//! Whether a module reads the subgroup's row of its workgroup (formerly `vka_spv_subgroup_rows` in
//! `engine/gfx/vk_android/vka_spvpatch.c`): a `BuiltIn NumSubgroups` or `BuiltIn SubgroupId` decoration before the first
//! function. Walked as the C function walks it.

const OP_FUNCTION: u32 = 54;
const OP_DECORATE: u32 = 71;
const DEC_BUILTIN: u32 = 11;
const BI_NUM_SUBGROUPS: u32 = 38;
const BI_SUBGROUP_ID: u32 = 40;

/// True when the module reads `NumSubgroups` or `SubgroupId`; false otherwise and for words that are not a module.
pub fn subgroup_rows(w: &[u32]) -> bool {
    if w.len() < 5 || w[0] != 0x0723_0203 {
        return false;
    }
    let mut i = 5;
    while i < w.len() {
        let (op, len) = (w[i] & 0xffff, (w[i] >> 16) as usize);
        if len == 0 || i + len > w.len() {
            return false;
        }
        if op == OP_DECORATE
            && len >= 4
            && w[i + 2] == DEC_BUILTIN
            && (w[i + 3] == BI_NUM_SUBGROUPS || w[i + 3] == BI_SUBGROUP_ID)
        {
            return true;
        }
        if op == OP_FUNCTION {
            return false; // decorations come before the functions
        }
        i += len;
    }
    false
}

/// C ABI of [`subgroup_rows`]: 1 or 0 (also for a null `w` or a panic).
///
/// # Safety
/// `w` must be null or point to `nw` readable words.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_pso_subgroup_rows(w: *const u32, nw: usize) -> i32 {
    if w.is_null() {
        return 0;
    }
    // SAFETY: non-null, and `nw` readable words per contract.
    let words = unsafe { core::slice::from_raw_parts(w, nw) };
    std::panic::catch_unwind(|| i32::from(subgroup_rows(words))).unwrap_or(0)
}
