// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
//! The C ABI (`engine/include/pn_memory.h`). Every function checks its pointers and catches
//! panics; a failure answers with the safe value named on each function and never aborts the game.

use core::ffi::{c_char, c_void};
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::sync::Mutex;

use crate::lifetime::{Lifetimes, PnResHandle, ReleaseError};
use crate::shadow::{MemShadow, PnMemShadowStats};
use crate::strategy::{self, PnMemChoice, PnMemProbe};
use crate::texlimit::{self, PnEvictCand, PnTexLimitCfg, PnTexLimitIn, PsiState};

pub const PN_MEM_ABI_VERSION: u32 = 1;
pub const PN_MEM_MIB: u64 = texlimit::MIB;
pub const PN_MEM_TL_KEEP_FRAMES: u64 = texlimit::KEEP_FRAMES;
pub const PN_MEM_TL_WS_FRAMES: u64 = texlimit::WS_FRAMES;
pub const PN_MEM_TL_GPU_FRAMES: u64 = texlimit::GPU_FRAMES;
pub const PN_MEM_TL_FLOOR: u64 = texlimit::FLOOR;

fn guard<R>(fallback: R, f: impl FnOnce() -> R) -> R {
    catch_unwind(AssertUnwindSafe(f)).unwrap_or(fallback)
}

#[unsafe(no_mangle)]
pub extern "C" fn pn_mem_abi_version() -> u32 {
    PN_MEM_ABI_VERSION
}

// ---------- texture cache limit and eviction ----------

/// The switches made safe (`texlimit::cfg_check`). A null `cfg` gives the defaults.
///
/// # Safety
/// `cfg` is null or a valid pointer.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_mem_tl_cfg_check(cfg: *const PnTexLimitCfg) -> PnTexLimitCfg {
    // SAFETY: the caller passes null or a valid pointer.
    let c = unsafe { cfg.as_ref() }.copied().unwrap_or_default();
    guard(PnTexLimitCfg::default(), || texlimit::cfg_check(c))
}

/// The limit in bytes (`texlimit::limit`); the floor on a null pointer or a panic.
///
/// # Safety
/// `input` and `cfg` are null or valid pointers.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_mem_tl_limit(
    input: *const PnTexLimitIn,
    cfg: *const PnTexLimitCfg,
    pressed: bool,
) -> u64 {
    // SAFETY: the caller passes null or valid pointers.
    let (Some(i), Some(c)) = (unsafe { input.as_ref() }, unsafe { cfg.as_ref() }) else {
        return texlimit::FLOOR;
    };
    guard(texlimit::FLOOR, || texlimit::limit(i, c, pressed))
}

/// The prune's target (`texlimit::target`); `limit` on a null pointer or a panic.
///
/// # Safety
/// `cfg` is null or a valid pointer.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_mem_tl_target(
    limit: u64,
    ws_bytes: u64,
    cfg: *const PnTexLimitCfg,
    pressed: bool,
) -> u64 {
    // SAFETY: the caller passes null or a valid pointer.
    let Some(c) = (unsafe { cfg.as_ref() }) else {
        return limit;
    };
    guard(limit, || texlimit::target(limit, ws_bytes, c, pressed))
}

/// One step of the pressure hysteresis on `*pressed` (`texlimit::psi_update`); returns the new
/// state. `pressed` is a C `bool` (not the `int` of `vktl_psi`). A null pointer leaves it and
/// answers `false`.
///
/// # Safety
/// `pressed` and `cfg` are null or valid pointers.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_mem_tl_psi_update(
    pressed: *mut bool,
    cfg: *const PnTexLimitCfg,
    psi: f64,
    mem_total: u64,
    mem_avail: u64,
) -> bool {
    // SAFETY: the caller passes null or valid pointers.
    let (Some(p), Some(c)) = (unsafe { pressed.as_mut() }, unsafe { cfg.as_ref() }) else {
        return false;
    };
    let mut s = PsiState { pressed: *p };
    let now = guard(*p, || {
        texlimit::psi_update(&mut s, c, psi, mem_total, mem_avail)
    });
    *p = now;
    now
}

/// The candidates the prune may take now, in the order it takes them (`texlimit::evict_order`):
/// at most `out_cap` indices into `cands` go to `out`; returns how many. Pass `out_cap >= n`: a
/// shorter `out` cuts the list without saying so. 0 on a null pointer or a panic (nothing evicted).
///
/// # Safety
/// `cands` points to `n` candidates, `out` to `out_cap` slots, `cfg` is valid; any may be null
/// only with its count 0 (`cfg` never).
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_mem_tl_evict_order(
    cands: *const PnEvictCand,
    n: usize,
    cur_frame: u64,
    done_fence: u64,
    cfg: *const PnTexLimitCfg,
    pinned: bool,
    out: *mut u32,
    out_cap: usize,
) -> usize {
    // SAFETY: the caller passes a valid config pointer or null.
    let Some(c) = (unsafe { cfg.as_ref() }) else {
        return 0;
    };
    if (n > 0 && cands.is_null()) || (out_cap > 0 && out.is_null()) {
        return 0;
    }
    guard(0, || {
        // SAFETY: `cands` holds `n` candidates (checked non-null when n > 0).
        let cands = if n == 0 {
            &[][..]
        } else {
            unsafe { core::slice::from_raw_parts(cands, n) }
        };
        let mut order = Vec::new();
        texlimit::evict_order(cands, cur_frame, done_fence, c, pinned, &mut order);
        let k = order.len().min(out_cap);
        if k > 0 {
            // SAFETY: `out` has room for `out_cap` >= k values (checked non-null when out_cap > 0).
            unsafe { core::slice::from_raw_parts_mut(out, k) }.copy_from_slice(&order[..k]);
        }
        k
    })
}

// ---------- image and view lifetime ----------

/// The table behind a `PnLifetimes *` (payload: what C destroys, e.g. its `vka_img *` or a view).
pub struct PnLifetimes(Mutex<Lifetimes<u64>>);

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PnLtRelease {
    Ok = 0,
    Stale = 1,
    Pinned = 2,
    Failed = 3,
}

/// Runs `f` on the table under its lock. A panic inside unwinds through the lock and poisons it,
/// so a table left half-changed is refused from then on instead of used.
/// Every caller is an `unsafe extern` export whose contract makes `lt` null or a live table.
fn with<R>(lt: *mut PnLifetimes, fallback: R, f: impl FnOnce(&mut Lifetimes<u64>) -> R) -> R {
    // SAFETY: the caller passes null or a live table.
    let Some(t) = (unsafe { lt.as_ref() }) else {
        return fallback;
    };
    catch_unwind(AssertUnwindSafe(|| {
        let mut g = t.0.lock().ok()?;
        Some(f(&mut g))
    }))
    .ok()
    .flatten()
    .unwrap_or(fallback)
}

#[unsafe(no_mangle)]
pub extern "C" fn pn_mem_lt_new() -> *mut PnLifetimes {
    guard(core::ptr::null_mut(), || {
        Box::into_raw(Box::new(PnLifetimes(Mutex::new(Lifetimes::new()))))
    })
}

/// Frees the table. Payloads still live or retiring are dropped without being handed back.
///
/// # Safety
/// `lt` is null or from `pn_mem_lt_new`, and not used afterwards.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_mem_lt_free(lt: *mut PnLifetimes) {
    if !lt.is_null() {
        // SAFETY: from Box::into_raw in pn_mem_lt_new, freed once.
        drop(unsafe { Box::from_raw(lt) });
    }
}

/// A new resource (`parent`: its image for a view, null handle for an image). The null handle
/// when the parent is not live.
///
/// # Safety
/// `lt` is null or a live table.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_mem_lt_create(
    lt: *mut PnLifetimes,
    payload: u64,
    parent: PnResHandle,
) -> PnResHandle {
    with(lt, PnResHandle::NULL, |t| {
        let p = (!parent.is_null()).then_some(parent);
        t.create(payload, p).unwrap_or(PnResHandle::NULL)
    })
}

/// Whether `h` is live.
///
/// # Safety
/// `lt` is null or a live table.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_mem_lt_live(lt: *mut PnLifetimes, h: PnResHandle) -> bool {
    with(lt, false, |t| t.is_live(h))
}

/// The payload for GPU work in submission `fence` into `*payload`; `false` (nothing to bind) when
/// `h` is not live.
///
/// # Safety
/// `lt` is null or a live table; `payload` is null or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_mem_lt_use(
    lt: *mut PnLifetimes,
    h: PnResHandle,
    fence: u64,
    payload: *mut u64,
) -> bool {
    with(lt, false, |t| match t.use_at(h, fence) {
        Some(&p) => {
            // SAFETY: the caller passes null or a valid pointer.
            if let Some(out) = unsafe { payload.as_mut() } {
                *out = p;
            }
            true
        }
        None => false,
    })
}

/// # Safety
/// `lt` is null or a live table.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_mem_lt_pin(lt: *mut PnLifetimes, h: PnResHandle) -> bool {
    with(lt, false, |t| t.pin(h))
}

/// # Safety
/// `lt` is null or a live table.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_mem_lt_unpin(lt: *mut PnLifetimes, h: PnResHandle) -> bool {
    with(lt, false, |t| t.unpin(h))
}

/// Ends `h` (an image with its views); its retire fence goes to `*at` on success.
///
/// # Safety
/// `lt` is null or a live table; `at` is null or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_mem_lt_release(
    lt: *mut PnLifetimes,
    h: PnResHandle,
    recorded: u64,
    at: *mut u64,
) -> PnLtRelease {
    with(lt, PnLtRelease::Failed, |t| match t.release(h, recorded) {
        Ok(f) => {
            // SAFETY: the caller passes null or a valid pointer.
            if let Some(out) = unsafe { at.as_mut() } {
                *out = f;
            }
            PnLtRelease::Ok
        }
        Err(ReleaseError::Stale) => PnLtRelease::Stale,
        Err(ReleaseError::Pinned) => PnLtRelease::Pinned,
    })
}

/// Calls `destroy(ctx, payload)` for every retired resource whose fence `done` has reached, views
/// before their image; returns how many. The callback runs under the table's lock and must not
/// call back into it.
///
/// # Safety
/// `lt` is null or a live table; `destroy` is null or a valid function.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_mem_lt_collect(
    lt: *mut PnLifetimes,
    done: u64,
    destroy: Option<unsafe extern "C" fn(ctx: *mut c_void, payload: u64)>,
    ctx: *mut c_void,
) -> usize {
    let Some(d) = destroy else {
        return 0;
    };
    with(lt, 0, |t| {
        t.collect(done, |p| {
            // SAFETY: the caller passes a valid callback and its context.
            unsafe { d(ctx, p) }
        })
    })
}

// ---------- memory strategy ----------

/// The strategy for the probes' results; shadow buffers on a null pointer.
///
/// # Safety
/// `probe` is null or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_mem_choose(probe: *const PnMemProbe) -> PnMemChoice {
    // SAFETY: the caller passes null or a valid pointer.
    let Some(p) = (unsafe { probe.as_ref() }) else {
        return PnMemChoice::ShadowBufferPool;
    };
    guard(PnMemChoice::ShadowBufferPool, || strategy::choose(p))
}

/// Whether the AHardwareBuffer probe should run; `false` on a null pointer.
///
/// # Safety
/// `probe` is null or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_mem_ahb_probe_due(probe: *const PnMemProbe) -> bool {
    // SAFETY: the caller passes null or a valid pointer.
    unsafe { probe.as_ref() }.is_some_and(strategy::ahb_probe_due)
}

// ---------- the texture cache's shadow (DM_VK_MEM_SHADOW) ----------

static SHADOW: Mutex<Option<MemShadow>> = Mutex::new(None);

/// Runs `f` on the process's shadow, made on first use. A panic poisons it: later calls refuse.
fn shadow<R>(fallback: R, f: impl FnOnce(&mut MemShadow) -> R) -> R {
    catch_unwind(AssertUnwindSafe(|| {
        let mut g = SHADOW.lock().ok()?;
        Some(f(g.get_or_insert_with(MemShadow::new)))
    }))
    .ok()
    .flatten()
    .unwrap_or(fallback)
}

/// A view (`view`, the Vulkan handle) of the image `image` (the cache's pointer) was made.
#[unsafe(no_mangle)]
pub extern "C" fn pn_mem_sh_view(view: u64, image: u64) {
    shadow((), |s| s.view(view, image))
}

/// The view was handed out for GPU work in submission `fence`; `false` when its image was released
/// already (counted).
#[unsafe(no_mangle)]
pub extern "C" fn pn_mem_sh_use(view: u64, fence: u64) -> bool {
    shadow(true, |s| s.use_view(view, fence))
}

/// The cache let `image` go while `recorded` was being recorded, to be destroyed after `c_fence`.
#[unsafe(no_mangle)]
pub extern "C" fn pn_mem_sh_release(image: u64, recorded: u64, c_fence: u64) {
    shadow((), |s| s.release(image, recorded, c_fence))
}

/// The cache destroys `image` (and its views) now; `done` is the newest finished submission.
#[unsafe(no_mangle)]
pub extern "C" fn pn_mem_sh_destroyed(image: u64, done: u64) {
    shadow((), |s| s.destroyed(image, done))
}

/// The cache's texture limit `c_limit` for these inputs (compared with `texlimit::limit`).
///
/// # Safety
/// `input` and `cfg` are null or valid pointers (null: nothing compared).
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_mem_sh_limit(
    input: *const PnTexLimitIn,
    cfg: *const PnTexLimitCfg,
    pressed: bool,
    c_limit: u64,
) {
    // SAFETY: the caller passes null or valid pointers.
    let (Some(i), Some(c)) = (unsafe { input.as_ref() }, unsafe { cfg.as_ref() }) else {
        return;
    };
    shadow((), |s| s.limit(i, c, pressed, c_limit))
}

/// The candidates the cache's prune took, `c_order[..nc]` (indices into `cands[..n]`, in its
/// order), compared with `texlimit::evict_order`.
///
/// # Safety
/// `cands` holds `n` candidates and `c_order` `nc` indices (either may be null with its count 0);
/// `cfg` is null (nothing compared) or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_mem_sh_order(
    cands: *const PnEvictCand,
    n: usize,
    cur_frame: u64,
    done_fence: u64,
    cfg: *const PnTexLimitCfg,
    pinned: bool,
    c_order: *const u32,
    nc: usize,
) {
    // SAFETY: the caller passes null or a valid pointer.
    let Some(c) = (unsafe { cfg.as_ref() }) else {
        return;
    };
    if (n > 0 && cands.is_null()) || (nc > 0 && c_order.is_null()) {
        return;
    }
    // SAFETY: counts checked against null above; the caller guarantees the lengths.
    let cands = if n == 0 {
        &[][..]
    } else {
        unsafe { core::slice::from_raw_parts(cands, n) }
    };
    let order = if nc == 0 {
        &[][..]
    } else {
        unsafe { core::slice::from_raw_parts(c_order, nc) }
    };
    shadow((), |s| {
        s.order(cands, cur_frame, done_fence, c, pinned, order)
    })
}

/// The counts into `*out` (when not null); returns the number of differences.
///
/// # Safety
/// `out` is null or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_mem_sh_stats(out: *mut PnMemShadowStats) -> u64 {
    let st = shadow(PnMemShadowStats::default(), |s| s.stats);
    // SAFETY: the caller passes null or a valid pointer.
    if let Some(o) = unsafe { out.as_mut() } {
        *o = st;
    }
    st.differences()
}

/// The counts as one log line into `buf` (NUL-terminated, cut to `cap`); returns the number of
/// differences.
///
/// # Safety
/// `buf` is null or holds `cap` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_mem_sh_line(buf: *mut c_char, cap: usize) -> u64 {
    let (line, diff) = shadow((String::new(), 0), |s| (s.line(), s.stats.differences()));
    if !buf.is_null() && cap > 0 {
        let n = line.len().min(cap - 1);
        // SAFETY: `buf` holds `cap` > n bytes.
        unsafe {
            core::ptr::copy_nonoverlapping(line.as_ptr(), buf.cast::<u8>(), n);
            *buf.add(n) = 0;
        }
    }
    diff
}

/// The views of image `from` went to image `to`, which holds its old storage and is destroyed
/// later (a swap in place).
#[unsafe(no_mangle)]
pub extern "C" fn pn_mem_sh_move(from: u64, to: u64) {
    shadow((), |s| s.move_views(from, to))
}

/// Once per texture limit update, whether the switch is on or not. Off: the shadow forgets
/// everything (made again when next on). On: `true` every 30th call, when the cache logs the line.
#[unsafe(no_mangle)]
pub extern "C" fn pn_mem_sh_tick(on: bool) -> bool {
    catch_unwind(AssertUnwindSafe(|| {
        let mut g = SHADOW.lock().ok()?;
        if !on {
            *g = None;
            return Some(false);
        }
        Some(g.get_or_insert_with(MemShadow::new).tick(true))
    }))
    .ok()
    .flatten()
    .unwrap_or(false)
}

/// Forgets everything the shadow followed and its counts (the switch was turned off).
#[unsafe(no_mangle)]
pub extern "C" fn pn_mem_sh_reset() {
    shadow((), |s| *s = MemShadow::new())
}
