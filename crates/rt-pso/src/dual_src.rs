// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
//! A dual-source fragment module made from a base module when the library has no dual-source one
//! (formerly `vka_spv_dual_src` in `engine/gfx/vk_android/vka_spvpatch.c`): the one Output variable at Location 1, with no
//! Index decoration, moves to Location 0, Index 1. The words are walked as the C function walks them, so a module
//! is refused with the same text.

const OP_FUNCTION: u32 = 54;
const OP_VARIABLE: u32 = 59;
const OP_DECORATE: u32 = 71;
const DEC_LOCATION: u32 = 30;
const DEC_INDEX: u32 = 32;
const SC_OUTPUT: u32 = 3;

/// The rewritten module (4 words longer than `w`), or why it was refused.
pub fn dual_src(w: &[u32]) -> Result<Vec<u32>, String> {
    let nw = w.len();
    if nw < 5 || w[0] != 0x0723_0203 {
        return Err("not SPIR-V".into());
    }
    let bound = w[3] as usize;
    if bound == 0 {
        return Err("empty id bound".into());
    }
    let mut loc = crate::words::table(bound).ok_or("out of memory")?;
    loc.fill(u32::MAX);
    let mut has_idx = crate::words::table(bound).ok_or("out of memory")?;
    let mut idx_one = crate::words::table(bound).ok_or("out of memory")?;
    let mut first_fn = nw;
    let mut i = 5;
    while i < nw {
        let (op, len) = (w[i] & 0xffff, (w[i] >> 16) as usize);
        if len == 0 || i + len > nw {
            return Err(format!("bad instruction at word {i}"));
        }
        if op == OP_DECORATE && len == 4 && (w[i + 1] as usize) < bound {
            let id = w[i + 1] as usize;
            if w[i + 2] == DEC_LOCATION {
                loc[id] = w[i + 3];
            } else if w[i + 2] == DEC_INDEX {
                has_idx[id] = true;
                idx_one[id] = w[i + 3] != 0;
            }
        } else if op == OP_FUNCTION && first_fn == nw {
            first_fn = i;
        }
        i += len;
    }
    let (mut out0, mut out1, mut n_out1, mut any_idx1) = (0usize, 0usize, 0, false);
    let mut i = 5;
    while i < first_fn {
        let (op, len) = (w[i] & 0xffff, (w[i] >> 16) as usize);
        if op == OP_VARIABLE && len >= 4 && w[i + 3] == SC_OUTPUT && (w[i + 2] as usize) < bound {
            let id = w[i + 2] as usize;
            any_idx1 |= has_idx[id] && idx_one[id];
            if loc[id] == 0 && !has_idx[id] {
                out0 = id;
            } else if loc[id] == 1 {
                out1 = id;
                n_out1 += 1;
            }
        }
        i += len;
    }
    if any_idx1 {
        return Err("already has Index 1 output".into());
    }
    if out0 == 0 {
        return Err("no Location 0 output".into());
    }
    if out1 == 0 || n_out1 != 1 {
        return Err(format!(
            "requires unique Location 1 output (found {n_out1})"
        ));
    }
    if has_idx[out1] {
        return Err("Location 1 output already has Index decoration".into());
    }
    let out1 = out1 as u32;
    let mut o = Vec::new();
    o.try_reserve_exact(nw + 4).map_err(|_| "out of memory")?;
    o.extend_from_slice(&w[..5]);
    let mut rewritten = false;
    let mut i = 5;
    while i < nw {
        let (op, len) = (w[i] & 0xffff, (w[i] >> 16) as usize);
        let x = &w[i..i + len];
        if !rewritten
            && i < first_fn
            && op == OP_DECORATE
            && len == 4
            && x[1] == out1
            && x[2] == DEC_LOCATION
            && x[3] == 1
        {
            o.extend_from_slice(&[(4 << 16) | OP_DECORATE, out1, DEC_LOCATION, 0]);
            o.extend_from_slice(&[(4 << 16) | OP_DECORATE, out1, DEC_INDEX, 1]);
            rewritten = true;
        } else {
            o.extend_from_slice(x);
        }
        i += len;
    }
    if !rewritten {
        return Err("Location 1 decoration not rewritten".into());
    }
    Ok(o)
}

/// C ABI of [`dual_src`]. Writes the rewritten module into `out` (room for `out_cap` words: `nw + 4` is always
/// enough) and its length into `*out_nw`; on a refusal its reason into `err` (`errn` bytes, NUL-terminated and cut to
/// fit, as `snprintf`). Returns 1 when rewritten, 0 when refused, -1 on a null pointer, too little room or a panic.
///
/// # Safety
/// `w` must point to `nw` readable words, `out` to `out_cap` writable words, `out_nw` to a writable `usize`, and
/// `err` be null or point to `errn` writable bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_pso_dual_src(
    w: *const u32,
    nw: usize,
    out: *mut u32,
    out_cap: usize,
    out_nw: *mut usize,
    err: *mut core::ffi::c_char,
    errn: usize,
) -> i32 {
    if w.is_null() || out.is_null() || out_nw.is_null() {
        return -1;
    }
    // SAFETY: non-null, and `nw` readable words per contract.
    let words = unsafe { core::slice::from_raw_parts(w, nw) };
    match std::panic::catch_unwind(|| dual_src(words)) {
        Ok(Ok(o)) if o.len() <= out_cap => {
            // SAFETY: `out` has room for `out_cap` >= `o.len()` words and does not overlap `o`.
            unsafe {
                core::ptr::copy_nonoverlapping(o.as_ptr(), out, o.len());
                *out_nw = o.len();
            }
            1
        }
        Ok(Err(why)) => {
            if !err.is_null() && errn > 0 {
                let n = why.len().min(errn - 1);
                // SAFETY: `err` has room for `errn` > `n` bytes.
                unsafe {
                    core::ptr::copy_nonoverlapping(why.as_ptr(), err.cast::<u8>(), n);
                    *err.add(n) = 0;
                }
            }
            0
        }
        _ => -1,
    }
}
