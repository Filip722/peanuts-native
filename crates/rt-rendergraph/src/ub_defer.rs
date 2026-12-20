// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
// Deferred inline uniform buffer updates: coalescing, overlap test, CPU shadow apply, and the
// per-pass shadow memo (ported from engine/gfx/vk_android/vka_ub_defer.h).

use std::alloc::{Layout, alloc, dealloc, realloc};

use crate::ubtrk::{PnRgUbEntry, PnRgUbRange};

pub const PN_RG_UB_MAX: usize = 256;
pub const PN_RG_UBM_N: usize = 512;
pub const PN_RG_UBM_SCAN: usize = 8;
pub const PN_RG_UBL_N: usize = 128;

/// One shadow memo slot tracking a reconstructed uniform buffer range `[addr, addr + size)`.
#[repr(C)]
#[derive(Copy, Clone, Debug, Default, PartialEq, Eq)]
pub struct PnRgUbMemoSlot {
    pub addr: u64,
    pub size: u64,
    pub seq: u64,
    pub other: u64,
    pub valid: u64,
    pub clean: i32,
}

/// Queue of coalesced inline uniform buffer updates and its shadow memo table.
#[repr(C)]
pub struct PnRgUbQueue {
    pub n: i32,
    pub lo: u64,
    pub hi: u64,
    pub seq: u64,
    pub log: [PnRgUbRange; PN_RG_UBL_N],
    pub m: [PnRgUbMemoSlot; PN_RG_UBM_N],
    pub m_next: i32,
    pub m_hash: i32,
    pub m_epoch: u64,
    pub e: [PnRgUbEntry; PN_RG_UB_MAX],
}

#[inline]
fn memo_slot(addr: u64, size: u64, other: u64) -> usize {
    let h = (addr ^ size.rotate_left(24) ^ other.rotate_left(48)).wrapping_mul(0x9E3779B97F4A7C15);
    (h >> 55) as usize
}

#[inline]
fn end_sat(addr: u64, size: u64) -> u64 {
    if size <= u64::MAX - addr {
        addr + size
    } else {
        u64::MAX
    }
}

/// Grow `e`'s heap buffer to hold at least `need` bytes (minimum 256, doubling).
///
/// # Safety
/// `e.data` must be null (when `e.cap == 0`) or allocated with `Layout::from_size_align(e.cap, 1)`.
unsafe fn grow_entry(e: &mut PnRgUbEntry, need: u64) -> bool {
    if need <= e.cap {
        return true;
    }
    let nc_u64 = if need < 256 {
        256
    } else {
        need.saturating_mul(2)
    };
    let Ok(nc) = usize::try_from(nc_u64) else {
        return false;
    };
    let Ok(new_layout) = Layout::from_size_align(nc, 1) else {
        return false;
    };
    let p = if e.data.is_null() {
        // SAFETY: `new_layout` has non-zero size (`nc >= 256`).
        unsafe { alloc(new_layout) }
    } else {
        let Ok(old_cap) = usize::try_from(e.cap) else {
            return false;
        };
        let Ok(old_layout) = Layout::from_size_align(old_cap, 1) else {
            return false;
        };
        // SAFETY: `e.data` was allocated with `old_layout` and `nc > old_cap > 0`.
        unsafe { realloc(e.data, old_layout, nc) }
    };
    if p.is_null() {
        return false;
    }
    e.data = p;
    e.cap = nc_u64;
    true
}

/// Invalidate all shadow memo slots by advancing the epoch.
///
/// # Safety
/// `q` must be null or a valid, exclusively borrowed `PnRgUbQueue`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_rg_ub_memo_clear(q: *mut PnRgUbQueue) {
    if q.is_null() {
        return;
    }
    // SAFETY: caller guarantees `q` is valid and unaliased.
    unsafe { (*q).m_epoch = (*q).m_epoch.wrapping_add(1) };
}

/// Compute the hash-mode memo slot index for `(addr, size, other)`.
#[unsafe(no_mangle)]
pub extern "C" fn pn_rg_ub_memo_slot(addr: u64, size: u64, other: u64) -> i32 {
    memo_slot(addr, size, other) as i32
}

/// Reset the pending queue and invalidate all memo slots (preserving the update log clock `seq`).
///
/// # Safety
/// `q` must be null or a valid, exclusively borrowed `PnRgUbQueue`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_rg_ub_reset(q: *mut PnRgUbQueue) {
    if q.is_null() {
        return;
    }
    // SAFETY: caller guarantees `q` is valid and unaliased.
    let q = unsafe { &mut *q };
    q.n = 0;
    q.lo = 0;
    q.hi = 0;
    q.m_epoch = q.m_epoch.wrapping_add(1);
}

/// Return true if any changed update after sequence `since` touched `[addr, addr + size)`.
/// Returns true if more than `PN_RG_UBL_N` updates occurred since `since`.
///
/// # Safety
/// `q` must be null or a valid `PnRgUbQueue`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_rg_ub_touched_since(
    q: *const PnRgUbQueue,
    since: u64,
    addr: u64,
    size: u64,
) -> bool {
    if q.is_null() {
        return true;
    }
    // SAFETY: caller guarantees `q` is valid.
    let q = unsafe { &*q };
    if q.seq.wrapping_sub(since) > PN_RG_UBL_N as u64 {
        return true;
    }
    let b = end_sat(addr, size);
    let mut s = since.wrapping_add(1);
    while s <= q.seq {
        let ent = q.log[(s as usize) % PN_RG_UBL_N];
        if ent.lo < b && addr < ent.hi {
            return true;
        }
        s = s.wrapping_add(1);
    }
    false
}

/// Return the memo slot holding a current shadow of `[addr, addr + size)` for `other`, or -1.
///
/// # Safety
/// `q` must be null or a valid `PnRgUbQueue`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_rg_ub_memo_find(
    q: *const PnRgUbQueue,
    addr: u64,
    size: u64,
    other: u64,
) -> i32 {
    if q.is_null() {
        return -1;
    }
    // SAFETY: caller guarantees `q` is valid.
    let q = unsafe { &*q };
    let (i0, n) = if q.m_hash != 0 {
        (memo_slot(addr, size, other), 1)
    } else {
        (0, PN_RG_UBM_SCAN)
    };
    let cur = q.m_epoch.wrapping_add(1);
    for i in i0..i0 + n {
        let m = &q.m[i];
        // SAFETY: `q` is valid.
        if m.valid == cur
            && m.addr == addr
            && m.size == size
            && m.other == other
            && !unsafe { pn_rg_ub_touched_since(q, m.seq, addr, size) }
        {
            return i as i32;
        }
    }
    -1
}

/// Allocate and mark current a memo slot for `(addr, size, other)`, returning its index.
///
/// # Safety
/// `q` must be null or a valid, exclusively borrowed `PnRgUbQueue`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_rg_ub_memo_put(
    q: *mut PnRgUbQueue,
    addr: u64,
    size: u64,
    other: u64,
) -> i32 {
    if q.is_null() {
        return -1;
    }
    // SAFETY: caller guarantees `q` is valid and unaliased.
    let q = unsafe { &mut *q };
    let i = if q.m_hash != 0 {
        memo_slot(addr, size, other)
    } else {
        let idx = (q.m_next as usize) % PN_RG_UBM_SCAN;
        q.m_next = ((idx + 1) % PN_RG_UBM_SCAN) as i32;
        idx
    };
    q.m[i] = PnRgUbMemoSlot {
        addr,
        size,
        seq: q.seq,
        other,
        valid: q.m_epoch.wrapping_add(1),
        clean: 0,
    };
    i as i32
}

/// Return the newest clean memo slot for `[addr, addr + size)` with matching `other`, or -1.
///
/// # Safety
/// `q` must be null or a valid `PnRgUbQueue`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_rg_ub_memo_prev(
    q: *const PnRgUbQueue,
    addr: u64,
    size: u64,
    other: u64,
) -> i32 {
    if q.is_null() {
        return -1;
    }
    // SAFETY: caller guarantees `q` is valid.
    let q = unsafe { &*q };
    let (i0, n) = if q.m_hash != 0 {
        (memo_slot(addr, size, other), 1)
    } else {
        (0, PN_RG_UBM_SCAN)
    };
    let cur = q.m_epoch.wrapping_add(1);
    let mut best: i32 = -1;
    for i in i0..i0 + n {
        let m = &q.m[i];
        if m.valid != cur || m.clean == 0 || m.addr != addr || m.size != size || m.other != other {
            continue;
        }
        if best < 0 || m.seq > q.m[best as usize].seq {
            best = i as i32;
        }
    }
    best
}

/// Release all heap buffers owned by `q` and zero `q`.
///
/// # Safety
/// `q` must be null or a valid, exclusively borrowed `PnRgUbQueue` whose entries were populated
/// by `pn_rg_ub_defer`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_rg_ub_free(q: *mut PnRgUbQueue) {
    if q.is_null() {
        return;
    }
    // SAFETY: caller guarantees `q` is valid and unaliased.
    {
        let qr = unsafe { &mut *q };
        for e in &mut qr.e {
            if !e.data.is_null() && e.cap > 0 {
                let Ok(cap) = usize::try_from(e.cap) else {
                    continue;
                };
                if let Ok(layout) = Layout::from_size_align(cap, 1) {
                    // SAFETY: allocated with `Layout::from_size_align(cap, 1)`.
                    unsafe { dealloc(e.data, layout) };
                }
            }
        }
    }
    // SAFETY: caller guarantees `q` is valid and writable.
    unsafe { std::ptr::write_bytes(q, 0, 1) };
}

/// Return true if any queued update overlaps `[addr, addr + size)`.
///
/// # Safety
/// `q` must be null or a valid `PnRgUbQueue`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_rg_ub_overlaps(q: *const PnRgUbQueue, addr: u64, size: u64) -> bool {
    if q.is_null() {
        return false;
    }
    // SAFETY: caller guarantees `q` is valid.
    let q = unsafe { &*q };
    let b = end_sat(addr, size);
    if q.n <= 0 || size == 0 || b <= q.lo || addr >= q.hi {
        return false;
    }
    let count = (q.n as usize).min(PN_RG_UB_MAX);
    for e in &q.e[..count] {
        let e_hi = e.dst.saturating_add(e.n);
        if e.dst < b && addr < e_hi {
            return true;
        }
    }
    false
}

/// Overlay all queued updates intersecting `[addr, addr + size)` onto `out`.
///
/// # Safety
/// `q` must be null or a valid `PnRgUbQueue`; `out` must be writable for `size` bytes when `size > 0`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_rg_ub_apply(
    q: *const PnRgUbQueue,
    addr: u64,
    out: *mut u8,
    size: usize,
) {
    if q.is_null() || out.is_null() || size == 0 {
        return;
    }
    // SAFETY: caller guarantees `q` is valid.
    let q = unsafe { &*q };
    let b = end_sat(addr, size as u64);
    if q.n <= 0 || b <= q.lo || addr >= q.hi {
        return;
    }
    let count = (q.n as usize).min(PN_RG_UB_MAX);
    for e in &q.e[..count] {
        let e_hi = e.dst.saturating_add(e.n);
        let lo = e.dst.max(addr);
        let hi = e_hi.min(b);
        if lo < hi && !e.data.is_null() {
            let len = (hi - lo) as usize;
            // SAFETY: ranges lie inside `out[0..size]` and `e.data[0..e.n]`.
            unsafe {
                std::ptr::copy_nonoverlapping(
                    e.data.add((lo - e.dst) as usize),
                    out.add((lo - addr) as usize),
                    len,
                );
            }
        }
    }
}

/// Coalesce an inline update `[dst, dst + n)` into `q`, preserving write order.
/// Returns true if kept (setting `*changed` to true if bytes or bounds changed, false if an
/// identical repeat was skipped), or false if `q` is full, inputs are invalid, or allocation failed.
///
/// # Safety
/// `q` must be null or a valid, exclusively borrowed `PnRgUbQueue`; `data` must be readable for
/// `n` bytes when `n > 0`; `changed` must be null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_rg_ub_defer(
    q: *mut PnRgUbQueue,
    dst: u64,
    n: u64,
    data: *const u8,
    changed: *mut bool,
) -> bool {
    if !changed.is_null() {
        // SAFETY: caller guarantees `changed` is valid.
        unsafe { *changed = false };
    }
    if q.is_null() || data.is_null() || n == 0 || dst > u64::MAX - n {
        return false;
    }
    let Ok(n_usize) = usize::try_from(n) else {
        return false;
    };
    // SAFETY: caller guarantees `q` is valid and unaliased.
    let q = unsafe { &mut *q };
    let end = dst + n;
    let count = (q.n.max(0) as usize).min(PN_RG_UB_MAX);
    let mut slot: Option<usize> = None;
    for i in (0..count).rev() {
        let lo = q.e[i].dst;
        let hi = lo.saturating_add(q.e[i].n);
        if lo <= dst && end <= hi {
            // SAFETY: `q.e[i].data` holds `q.e[i].n` initialized bytes and `data` holds `n_usize`.
            let cur_slice = unsafe {
                std::slice::from_raw_parts(q.e[i].data.add((dst - lo) as usize), n_usize)
            };
            let new_slice = unsafe { std::slice::from_raw_parts(data, n_usize) };
            if cur_slice == new_slice {
                return true;
            }
            slot = Some(i);
            break;
        }
        if lo <= end && dst <= hi {
            slot = Some(i);
            break;
        }
    }
    if let Some(idx) = slot {
        let lo = q.e[idx].dst;
        let hi = lo.saturating_add(q.e[idx].n);
        let new_lo = dst.min(lo);
        let new_hi = end.max(hi);
        let need = new_hi - new_lo;
        // SAFETY: `q.e[idx]` was allocated by `grow_entry`.
        if !unsafe { grow_entry(&mut q.e[idx], need) } {
            return false;
        }
        if new_lo < lo {
            // SAFETY: `q.e[idx].data` has capacity `>= need = new_hi - new_lo >= (lo - new_lo) + (hi - lo)`.
            unsafe {
                std::ptr::copy(
                    q.e[idx].data,
                    q.e[idx].data.add((lo - new_lo) as usize),
                    (hi - lo) as usize,
                );
            }
        }
        q.e[idx].dst = new_lo;
        // SAFETY: destination and source ranges are valid and non-overlapping.
        unsafe {
            std::ptr::copy_nonoverlapping(
                data,
                q.e[idx].data.add((dst - new_lo) as usize),
                n_usize,
            );
        }
        q.e[idx].n = need;
        if new_lo < q.lo {
            q.lo = new_lo;
        }
        if new_hi > q.hi {
            q.hi = new_hi;
        }
    } else {
        if q.n < 0 || q.n as usize >= PN_RG_UB_MAX {
            return false;
        }
        let i = q.n as usize;
        // SAFETY: `q.e[i]` was allocated by `grow_entry` or is null with `cap == 0`.
        if !unsafe { grow_entry(&mut q.e[i], n) } {
            return false;
        }
        // SAFETY: destination and source ranges are valid and non-overlapping.
        unsafe { std::ptr::copy_nonoverlapping(data, q.e[i].data, n_usize) };
        q.e[i].dst = dst;
        q.e[i].n = n;
        if q.n == 0 {
            q.lo = dst;
            q.hi = end;
        } else {
            if dst < q.lo {
                q.lo = dst;
            }
            if end > q.hi {
                q.hi = end;
            }
        }
        q.n += 1;
    }
    q.seq = q.seq.wrapping_add(1);
    let slot_idx = (q.seq as usize) % PN_RG_UBL_N;
    q.log[slot_idx] = PnRgUbRange { lo: dst, hi: end };
    if !changed.is_null() {
        // SAFETY: caller guarantees `changed` is valid.
        unsafe { *changed = true };
    }
    true
}

#[cfg(test)]
mod tests {
    use super::*;

    struct OwnedQueue(Box<PnRgUbQueue>);

    impl OwnedQueue {
        fn new() -> Self {
            // SAFETY: all-zero bit pattern is valid for `PnRgUbQueue`.
            let q = unsafe { std::mem::zeroed::<PnRgUbQueue>() };
            Self(Box::new(q))
        }

        fn as_mut_ptr(&mut self) -> *mut PnRgUbQueue {
            &mut *self.0
        }

        fn as_ptr(&self) -> *const PnRgUbQueue {
            &*self.0
        }
    }

    impl Drop for OwnedQueue {
        fn drop(&mut self) {
            unsafe { pn_rg_ub_free(&mut *self.0) };
        }
    }

    fn apply_ref(ref_buf: &mut [u8], base: u64, dst: u64, data: &[u8]) {
        let off = (dst - base) as usize;
        ref_buf[off..off + data.len()].copy_from_slice(data);
    }

    fn check_matches(q: &OwnedQueue, ref_buf: &[u8], base: u64) {
        let mut applied = vec![0xA5u8; ref_buf.len()];
        unsafe { pn_rg_ub_apply(q.as_ptr(), base, applied.as_mut_ptr(), applied.len()) };
        assert_eq!(applied, ref_buf);
    }

    #[test]
    fn downward_extension_and_repeat_skip() {
        const BASE: u64 = 1000;
        const LEN: usize = 256;
        let mut q = OwnedQueue::new();
        let mut ref_buf = [0xA5u8; LEN];
        let mut ch = false;

        let a1: [u8; 16] = std::array::from_fn(|i| 0x10 + i as u8);
        assert!(unsafe { pn_rg_ub_defer(q.as_mut_ptr(), BASE + 100, 16, a1.as_ptr(), &mut ch) });
        assert!(ch);
        apply_ref(&mut ref_buf, BASE, BASE + 100, &a1);
        assert_eq!((q.0.n, q.0.e[0].dst, q.0.e[0].n), (1, BASE + 100, 16));
        check_matches(&q, &ref_buf, BASE);

        // Exact repeat of a sub-slice inside E0 is skipped.
        assert!(unsafe {
            pn_rg_ub_defer(q.as_mut_ptr(), BASE + 104, 8, a1[4..].as_ptr(), &mut ch)
        });
        assert!(!ch);
        assert_eq!((q.0.n, q.0.e[0].dst, q.0.e[0].n), (1, BASE + 100, 16));
        check_matches(&q, &ref_buf, BASE);

        // Extend E0 downward with overlap.
        let a2: [u8; 12] = std::array::from_fn(|i| 0x40 + i as u8);
        assert!(unsafe { pn_rg_ub_defer(q.as_mut_ptr(), BASE + 92, 12, a2.as_ptr(), &mut ch) });
        assert!(ch);
        apply_ref(&mut ref_buf, BASE, BASE + 92, &a2);
        assert_eq!(
            (q.0.n, q.0.e[0].dst, q.0.e[0].n, q.0.lo, q.0.hi),
            (1, BASE + 92, 24, BASE + 92, BASE + 116)
        );
        check_matches(&q, &ref_buf, BASE);

        // Extend E0 downward head-adjacent.
        let a3: [u8; 12] = std::array::from_fn(|i| 0x60 + i as u8);
        assert!(unsafe { pn_rg_ub_defer(q.as_mut_ptr(), BASE + 80, 12, a3.as_ptr(), &mut ch) });
        assert!(ch);
        apply_ref(&mut ref_buf, BASE, BASE + 80, &a3);
        assert_eq!(
            (q.0.n, q.0.e[0].dst, q.0.e[0].n, q.0.lo, q.0.hi),
            (1, BASE + 80, 36, BASE + 80, BASE + 116)
        );
        check_matches(&q, &ref_buf, BASE);

        // Grow past initial 256-byte capacity while extending downward.
        let big1 = [0x33u8; 128];
        let big2 = [0x77u8; 128];
        unsafe { pn_rg_ub_reset(q.as_mut_ptr()) };
        ref_buf.fill(0xA5);
        assert!(unsafe { pn_rg_ub_defer(q.as_mut_ptr(), BASE + 128, 128, big1.as_ptr(), &mut ch) });
        assert!(ch);
        apply_ref(&mut ref_buf, BASE, BASE + 128, &big1);
        assert!(unsafe { pn_rg_ub_defer(q.as_mut_ptr(), BASE, 128, big2.as_ptr(), &mut ch) });
        assert!(ch);
        apply_ref(&mut ref_buf, BASE, BASE, &big2);
        assert_eq!((q.0.n, q.0.e[0].dst, q.0.e[0].n), (1, BASE, 256));
        check_matches(&q, &ref_buf, BASE);

        let big3 = [0x99u8; 32];
        let mut ref2 = [0xA5u8; 272];
        ref2[16..272].copy_from_slice(&ref_buf);
        ref2[..32].copy_from_slice(&big3);
        assert!(unsafe { pn_rg_ub_defer(q.as_mut_ptr(), BASE - 16, 32, big3.as_ptr(), &mut ch) });
        assert!(ch);
        assert_eq!((q.0.n, q.0.e[0].dst, q.0.e[0].n), (1, BASE - 16, 272));
        check_matches(&q, &ref2, BASE - 16);
    }

    #[test]
    fn overlap_with_newer_entry_and_bounds() {
        const BASE: u64 = 1000;
        const LEN: usize = 256;
        let mut q = OwnedQueue::new();
        let mut ref_buf = [0xA5u8; LEN];
        let mut ch = false;

        let e0: [u8; 20] = std::array::from_fn(|i| 0x20 + i as u8);
        let e1: [u8; 20] = std::array::from_fn(|i| 0x80 + i as u8);
        let e2: [u8; 40] = std::array::from_fn(|i| 0xC0 + i as u8);
        let e3: [u8; 10] = std::array::from_fn(|i| 0xE0 + i as u8);

        assert!(unsafe { pn_rg_ub_defer(q.as_mut_ptr(), BASE + 10, 20, e0.as_ptr(), &mut ch) });
        assert!(ch);
        apply_ref(&mut ref_buf, BASE, BASE + 10, &e0);
        assert!(unsafe { pn_rg_ub_defer(q.as_mut_ptr(), BASE + 50, 20, e1.as_ptr(), &mut ch) });
        assert!(ch);
        apply_ref(&mut ref_buf, BASE, BASE + 50, &e1);
        assert_eq!(q.0.n, 2);

        // Disjoint-from-E1 write matching E0 is skipped.
        assert!(unsafe { pn_rg_ub_defer(q.as_mut_ptr(), BASE + 12, 6, e0[2..].as_ptr(), &mut ch) });
        assert!(!ch);
        assert_eq!(q.0.n, 2);

        // Write overlapping both E0 and E1 merges into E1.
        assert!(unsafe { pn_rg_ub_defer(q.as_mut_ptr(), BASE + 20, 40, e2.as_ptr(), &mut ch) });
        assert!(ch);
        apply_ref(&mut ref_buf, BASE, BASE + 20, &e2);
        assert_eq!(
            (q.0.n, q.0.e[0].dst, q.0.e[0].n, q.0.e[1].dst, q.0.e[1].n),
            (2, BASE + 10, 20, BASE + 20, 50)
        );
        check_matches(&q, &ref_buf, BASE);

        // Write inside E0 touching E1 merges into E1.
        assert!(unsafe { pn_rg_ub_defer(q.as_mut_ptr(), BASE + 15, 10, e3.as_ptr(), &mut ch) });
        assert!(ch);
        apply_ref(&mut ref_buf, BASE, BASE + 15, &e3);
        assert_eq!((q.0.n, q.0.e[1].dst, q.0.e[1].n), (2, BASE + 15, 55));
        check_matches(&q, &ref_buf, BASE);

        // Update matching E0's old bytes is compared against E1 (newer) and updates E1.
        assert!(unsafe {
            pn_rg_ub_defer(q.as_mut_ptr(), BASE + 15, 10, e0[5..].as_ptr(), &mut ch)
        });
        assert!(ch);
        apply_ref(&mut ref_buf, BASE, BASE + 15, &e0[5..15]);
        check_matches(&q, &ref_buf, BASE);

        // Overlap test & bounded range check.
        assert!(!unsafe { pn_rg_ub_overlaps(q.as_ptr(), BASE + 5, 5) });
        assert!(unsafe { pn_rg_ub_overlaps(q.as_ptr(), BASE + 5, 6) });
        assert!(!unsafe { pn_rg_ub_overlaps(q.as_ptr(), BASE + 70, 10) });
        assert!(unsafe { pn_rg_ub_overlaps(q.as_ptr(), BASE + 69, u64::MAX - (BASE + 69) + 1) });

        // Queue capacity limit.
        unsafe { pn_rg_ub_reset(q.as_mut_ptr()) };
        let byte = 0x55u8;
        for i in 0..PN_RG_UB_MAX {
            assert!(unsafe {
                pn_rg_ub_defer(q.as_mut_ptr(), BASE + (i as u64) * 4, 1, &byte, &mut ch)
            });
            assert!(ch);
        }
        assert_eq!(q.0.n, PN_RG_UB_MAX as i32);
        assert!(!unsafe {
            pn_rg_ub_defer(
                q.as_mut_ptr(),
                BASE + (PN_RG_UB_MAX as u64) * 4,
                1,
                &byte,
                &mut ch,
            )
        });
    }

    #[test]
    fn differential_fuzz_matches_reference() {
        const BASE: u64 = 1000;
        const LEN: usize = 256;
        let mut q = OwnedQueue::new();
        let mut ref_buf = [0xA5u8; LEN];
        let mut buf = [0u8; LEN];
        let mut rng: u32 = 0x1234_5678;
        let mut ch = false;
        for _trial in 0..200 {
            unsafe { pn_rg_ub_reset(q.as_mut_ptr()) };
            ref_buf.fill(0xA5);
            for _step in 0..64 {
                rng = rng.wrapping_mul(1_664_525).wrapping_add(1_013_904_223);
                let off = ((rng >> 16) as usize) % (LEN - 1);
                rng = rng.wrapping_mul(1_664_525).wrapping_add(1_013_904_223);
                let sz = 1 + (((rng >> 16) as usize) % (LEN - off));
                for b in &mut buf[..sz] {
                    rng = rng.wrapping_mul(1_664_525).wrapping_add(1_013_904_223);
                    *b = (rng >> 24) as u8;
                }
                if unsafe {
                    pn_rg_ub_defer(
                        q.as_mut_ptr(),
                        BASE + off as u64,
                        sz as u64,
                        buf.as_ptr(),
                        &mut ch,
                    )
                } {
                    apply_ref(&mut ref_buf, BASE, BASE + off as u64, &buf[..sz]);
                    check_matches(&q, &ref_buf, BASE);
                }
            }
        }
    }

    #[test]
    fn shadow_memo_and_incremental_shadows() {
        const BASE: u64 = 1000;
        let mut q = OwnedQueue::new();
        let mut ch = false;
        let mut w4 = [1u8, 2, 3, 4];

        assert!(unsafe { pn_rg_ub_defer(q.as_mut_ptr(), BASE, 4, w4.as_ptr(), &mut ch) });
        assert!(ch);
        assert!(unsafe { pn_rg_ub_memo_find(q.as_ptr(), BASE, 64, 7) } < 0);
        let ma = unsafe { pn_rg_ub_memo_put(q.as_mut_ptr(), BASE, 64, 7) };
        assert_eq!(unsafe { pn_rg_ub_memo_find(q.as_ptr(), BASE, 64, 7) }, ma);
        assert!(unsafe { pn_rg_ub_memo_find(q.as_ptr(), BASE, 32, 7) } < 0);
        assert!(unsafe { pn_rg_ub_memo_find(q.as_ptr(), BASE, 64, 8) } < 0);

        assert!(unsafe { pn_rg_ub_defer(q.as_mut_ptr(), BASE + 200, 4, w4.as_ptr(), &mut ch) });
        assert!(ch);
        assert_eq!(unsafe { pn_rg_ub_memo_find(q.as_ptr(), BASE, 64, 7) }, ma);
        let mb = unsafe { pn_rg_ub_memo_put(q.as_mut_ptr(), BASE + 128, 64, 7) };
        assert_ne!(mb, ma);
        assert_eq!(
            unsafe { pn_rg_ub_memo_find(q.as_ptr(), BASE + 128, 64, 7) },
            mb
        );

        w4[0] = 9;
        assert!(unsafe { pn_rg_ub_defer(q.as_mut_ptr(), BASE + 60, 4, w4.as_ptr(), &mut ch) });
        assert!(ch);
        assert!(unsafe { pn_rg_ub_memo_find(q.as_ptr(), BASE, 64, 7) } < 0);
        assert_eq!(
            unsafe { pn_rg_ub_memo_find(q.as_ptr(), BASE + 128, 64, 7) },
            mb
        );
        assert!(unsafe { pn_rg_ub_defer(q.as_mut_ptr(), BASE + 60, 4, w4.as_ptr(), &mut ch) });
        assert!(!ch);
        assert_eq!(
            unsafe { pn_rg_ub_memo_find(q.as_ptr(), BASE + 128, 64, 7) },
            mb
        );
        assert!(unsafe { pn_rg_ub_defer(q.as_mut_ptr(), BASE + 127, 2, w4.as_ptr(), &mut ch) });
        assert!(ch);
        assert!(unsafe { pn_rg_ub_memo_find(q.as_ptr(), BASE + 128, 64, 7) } < 0);

        // Log wrap invalidates slots.
        let mc = unsafe { pn_rg_ub_memo_put(q.as_mut_ptr(), BASE, 8, 7) };
        assert!(mc >= 0);
        for i in 0..(PN_RG_UBL_N + 5) {
            w4[1] = i as u8;
            assert!(unsafe { pn_rg_ub_defer(q.as_mut_ptr(), BASE + 240, 4, w4.as_ptr(), &mut ch) });
        }
        assert!(unsafe { pn_rg_ub_memo_find(q.as_ptr(), BASE, 8, 7) } < 0);

        // Reset invalidates slots while keeping seq monotonic.
        unsafe { pn_rg_ub_memo_put(q.as_mut_ptr(), BASE, 8, 7) };
        let seq0 = q.0.seq;
        unsafe { pn_rg_ub_reset(q.as_mut_ptr()) };
        assert!(unsafe { pn_rg_ub_memo_find(q.as_ptr(), BASE, 8, 7) } < 0);
        assert_eq!(q.0.seq, seq0);

        // Oldest-first scan reuse.
        for i in 0..(PN_RG_UBM_SCAN + 1) {
            unsafe { pn_rg_ub_memo_put(q.as_mut_ptr(), BASE + (i as u64) * 16, 16, 7) };
        }
        assert!(unsafe { pn_rg_ub_memo_find(q.as_ptr(), BASE, 16, 7) } < 0);
        assert!(unsafe { pn_rg_ub_memo_find(q.as_ptr(), BASE + 16, 16, 7) } >= 0);

        // Hashed slots.
        q.0.m_hash = 1;
        let mh = unsafe { pn_rg_ub_memo_put(q.as_mut_ptr(), BASE + 4096, 64, 7) };
        assert_eq!(mh, pn_rg_ub_memo_slot(BASE + 4096, 64, 7));
        assert!((0..PN_RG_UBM_N as i32).contains(&mh));
        assert_eq!(
            unsafe { pn_rg_ub_memo_find(q.as_ptr(), BASE + 4096, 64, 7) },
            mh
        );
        assert!(unsafe { pn_rg_ub_memo_find(q.as_ptr(), BASE + 4096, 64, 8) } < 0);
        w4[0] = 3;
        assert!(unsafe { pn_rg_ub_defer(q.as_mut_ptr(), BASE + 4100, 4, w4.as_ptr(), &mut ch) });
        assert!(ch);
        assert!(unsafe { pn_rg_ub_memo_find(q.as_ptr(), BASE + 4096, 64, 7) } < 0);
        unsafe { pn_rg_ub_memo_put(q.as_mut_ptr(), BASE + 4096, 64, 7) };
        unsafe { pn_rg_ub_reset(q.as_mut_ptr()) };
        assert!(unsafe { pn_rg_ub_memo_find(q.as_ptr(), BASE + 4096, 64, 7) } < 0);

        let mut seen = [false; PN_RG_UBM_N];
        for i in 0..(4 * PN_RG_UBM_N as u64) {
            seen[pn_rg_ub_memo_slot(BASE + i * 256, 256, 7) as usize] = true;
        }
        assert!(seen.iter().filter(|&&b| b).count() > PN_RG_UBM_N / 2);

        // Incremental shadows.
        unsafe { pn_rg_ub_reset(q.as_mut_ptr()) };
        let mem: [u8; 64] = std::array::from_fn(|i| 100 + i as u8);
        let mut a4 = [1u8, 2, 3, 4];
        let b4 = [5u8, 6, 7, 8];
        assert!(unsafe { pn_rg_ub_defer(q.as_mut_ptr(), BASE + 8, 4, a4.as_ptr(), &mut ch) });
        let mut sh1 = mem;
        unsafe { pn_rg_ub_apply(q.as_ptr(), BASE, sh1.as_mut_ptr(), 64) };
        let m1 = unsafe { pn_rg_ub_memo_put(q.as_mut_ptr(), BASE, 64, 7) };
        assert!(unsafe { pn_rg_ub_memo_prev(q.as_ptr(), BASE, 64, 7) } < 0);
        q.0.m[m1 as usize].clean = 1;
        assert_eq!(unsafe { pn_rg_ub_memo_prev(q.as_ptr(), BASE, 64, 7) }, m1);
        assert!(unsafe { pn_rg_ub_memo_prev(q.as_ptr(), BASE, 64, 8) } < 0);
        assert!(unsafe { pn_rg_ub_memo_prev(q.as_ptr(), BASE, 32, 7) } < 0);
        assert!(unsafe { pn_rg_ub_memo_prev(q.as_ptr(), BASE + 4, 64, 7) } < 0);

        assert!(unsafe { pn_rg_ub_defer(q.as_mut_ptr(), BASE + 40, 4, b4.as_ptr(), &mut ch) });
        assert!(unsafe { pn_rg_ub_memo_find(q.as_ptr(), BASE, 64, 7) } < 0);
        assert_eq!(unsafe { pn_rg_ub_memo_prev(q.as_ptr(), BASE, 64, 7) }, m1);
        let mut sh2 = sh1;
        unsafe { pn_rg_ub_apply(q.as_ptr(), BASE, sh2.as_mut_ptr(), 64) };
        let mut full = mem;
        unsafe { pn_rg_ub_apply(q.as_ptr(), BASE, full.as_mut_ptr(), 64) };
        assert_eq!(sh2, full);

        a4[0] = 42;
        assert!(unsafe { pn_rg_ub_defer(q.as_mut_ptr(), BASE + 8, 4, a4.as_ptr(), &mut ch) });
        let m2 = unsafe { pn_rg_ub_memo_put(q.as_mut_ptr(), BASE, 64, 7) };
        q.0.m[m2 as usize].clean = 1;
        assert_eq!(unsafe { pn_rg_ub_memo_prev(q.as_ptr(), BASE, 64, 7) }, m2);
        let mut sh3 = sh2;
        unsafe { pn_rg_ub_apply(q.as_ptr(), BASE, sh3.as_mut_ptr(), 64) };
        full = mem;
        unsafe { pn_rg_ub_apply(q.as_ptr(), BASE, full.as_mut_ptr(), 64) };
        assert_eq!(sh3, full);
        assert_eq!((sh3[8], sh3[40]), (42, 5));

        unsafe { pn_rg_ub_reset(q.as_mut_ptr()) };
        assert!(unsafe { pn_rg_ub_memo_prev(q.as_ptr(), BASE, 64, 7) } < 0);
    }

    #[test]
    fn edge_cases_nulls_overflow_memo_clear_log_wrap_and_free() {
        let mut ch = true;
        let byte = 0x5Au8;
        let mut out = [0xA5u8; 16];

        // Null pointer guards across entry points.
        unsafe {
            pn_rg_ub_memo_clear(std::ptr::null_mut());
            pn_rg_ub_reset(std::ptr::null_mut());
            pn_rg_ub_free(std::ptr::null_mut());
            pn_rg_ub_apply(std::ptr::null(), 0, out.as_mut_ptr(), out.len());
            assert!(pn_rg_ub_touched_since(std::ptr::null(), 0, 0, 4));
            assert_eq!(pn_rg_ub_memo_find(std::ptr::null(), 0, 4, 0), -1);
            assert_eq!(pn_rg_ub_memo_put(std::ptr::null_mut(), 0, 4, 0), -1);
            assert_eq!(pn_rg_ub_memo_prev(std::ptr::null(), 0, 4, 0), -1);
            assert!(!pn_rg_ub_overlaps(std::ptr::null(), 0, 4));
            assert!(!pn_rg_ub_defer(
                std::ptr::null_mut(),
                100,
                1,
                &byte,
                &mut ch
            ));
            assert!(!ch);
        }

        let mut q = OwnedQueue::new();
        // Zeroed free and double free are safe no-ops.
        unsafe {
            pn_rg_ub_free(q.as_mut_ptr());
            pn_rg_ub_free(q.as_mut_ptr());
        }

        // Invalid defer calls: null data, n == 0, dst + n overflow, null changed output.
        unsafe {
            ch = true;
            assert!(!pn_rg_ub_defer(
                q.as_mut_ptr(),
                100,
                4,
                std::ptr::null(),
                &mut ch
            ));
            assert!(!ch);
            ch = true;
            assert!(!pn_rg_ub_defer(q.as_mut_ptr(), 100, 0, &byte, &mut ch));
            assert!(!ch);
            ch = true;
            assert!(!pn_rg_ub_defer(
                q.as_mut_ptr(),
                u64::MAX - 3,
                8,
                &byte,
                &mut ch
            ));
            assert!(!ch);
            assert!(pn_rg_ub_defer(
                q.as_mut_ptr(),
                100,
                1,
                &byte,
                std::ptr::null_mut()
            ));
        }

        // pn_rg_ub_apply: null out, size == 0, disjoint, partial overlaps at start/end.
        let patch = [1u8, 2, 3, 4, 5, 6, 7, 8];
        unsafe {
            pn_rg_ub_reset(q.as_mut_ptr());
            assert!(pn_rg_ub_defer(
                q.as_mut_ptr(),
                104,
                8,
                patch.as_ptr(),
                &mut ch
            ));
            pn_rg_ub_apply(q.as_ptr(), 100, std::ptr::null_mut(), 16);
            out.fill(0xA5);
            pn_rg_ub_apply(q.as_ptr(), 100, out.as_mut_ptr(), 0);
            assert_eq!(out, [0xA5u8; 16]);
            // Disjoint before and after.
            pn_rg_ub_apply(q.as_ptr(), 80, out.as_mut_ptr(), 16);
            pn_rg_ub_apply(q.as_ptr(), 120, out.as_mut_ptr(), 16);
            assert_eq!(out, [0xA5u8; 16]);
            // Partial overlap covering [108, 112) (tail of entry) at out[0..4].
            out.fill(0xA5);
            pn_rg_ub_apply(q.as_ptr(), 108, out.as_mut_ptr(), 8);
            assert_eq!(&out[..4], &[5, 6, 7, 8]);
            assert_eq!(&out[4..8], &[0xA5u8; 4]);
            // Partial overlap covering [104, 108) (head of entry) at out[4..8].
            out.fill(0xA5);
            pn_rg_ub_apply(q.as_ptr(), 100, out.as_mut_ptr(), 8);
            assert_eq!(&out[..4], &[0xA5u8; 4]);
            assert_eq!(&out[4..8], &[1, 2, 3, 4]);
        }

        // pn_rg_ub_memo_clear invalidates slots while keeping queued updates intact.
        unsafe {
            let slot = pn_rg_ub_memo_put(q.as_mut_ptr(), 104, 8, 9);
            assert_eq!(pn_rg_ub_memo_find(q.as_ptr(), 104, 8, 9), slot);
            pn_rg_ub_memo_clear(q.as_mut_ptr());
            assert_eq!(pn_rg_ub_memo_find(q.as_ptr(), 104, 8, 9), -1);
            assert_eq!(q.0.n, 1);
        }

        // Exact log-wrap boundary: seq - since == PN_RG_UBL_N (128) stays exact; 129 forces stale.
        unsafe {
            pn_rg_ub_reset(q.as_mut_ptr());
            let since = q.0.seq;
            for i in 0..PN_RG_UBL_N {
                let v = i as u8;
                assert!(pn_rg_ub_defer(q.as_mut_ptr(), 500, 1, &v, &mut ch));
            }
            assert_eq!(q.0.seq - since, PN_RG_UBL_N as u64);
            assert!(!pn_rg_ub_touched_since(q.as_ptr(), since, 100, 16));
            assert!(pn_rg_ub_touched_since(q.as_ptr(), since, 500, 1));
            let v = 0xEEu8;
            assert!(pn_rg_ub_defer(q.as_mut_ptr(), 500, 1, &v, &mut ch));
            assert_eq!(q.0.seq - since, (PN_RG_UBL_N + 1) as u64);
            assert!(pn_rg_ub_touched_since(q.as_ptr(), since, 100, 16));
        }

        // Repeated free on populated queue.
        unsafe {
            pn_rg_ub_free(q.as_mut_ptr());
            pn_rg_ub_free(q.as_mut_ptr());
        }
    }
}
