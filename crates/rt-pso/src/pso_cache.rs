// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
//! PSO cache blob deduplication, post-prewarm save coordination, and tight-RAM startup prewarm
//! bounds exposed across the `pn_pso.h` C ABI.

use std::sync::atomic::{AtomicBool, Ordering};

/// Standard 64-bit FNV-1a offset basis.
pub const FNV1A_64_OFFSET: u64 = 0xcbf2_9ce4_8422_2325;
/// Standard 64-bit FNV-1a prime.
pub const FNV1A_64_PRIME: u64 = 0x0000_0100_0000_01b3;

/// Default maximum pipelines prewarmed on startup.
pub const PN_PSO_PREWARM_CAP_DEFAULT: u32 = 8192;
/// Bounded maximum pipelines prewarmed on tight-RAM devices (`< 6 GiB`).
pub const PN_PSO_PREWARM_CAP_LOW_MEM: u32 = 4096;
/// Devices strictly below this total RAM (MiB) are treated as tight-RAM for startup prewarm.
pub const PN_PSO_PREWARM_TIGHT_RAM_MB: u64 = 6144;
/// Minimum `MemAvailable` percentage of total RAM required to continue startup prewarm.
pub const PN_PSO_PREWARM_MIN_AVAIL_PCT: u64 = 25;

static POST_PREWARM_SAVE_DUE: AtomicBool = AtomicBool::new(false);

/// Computes a deterministic, non-zero 64-bit FNV-1a hash of `bytes`.
///
/// Zero is reserved as the "no previous cache blob saved" sentinel, so a raw hash of `0` is
/// folded to `1`.
pub fn blob_hash(bytes: &[u8]) -> u64 {
    let mut h = FNV1A_64_OFFSET;
    for &b in bytes {
        h ^= b as u64;
        h = h.wrapping_mul(FNV1A_64_PRIME);
    }
    if h == 0 { 1 } else { h }
}

/// Decides whether a pipeline cache blob should be persisted to flash.
///
/// Returns `(false, prev_hash)` when `bytes` is empty or matches both a non-zero `prev_hash` and
/// `prev_len`, skipping redundant writes. Otherwise returns `(true, new_hash)`.
pub fn should_save_blob(prev_hash: u64, prev_len: usize, bytes: &[u8]) -> (bool, u64) {
    if bytes.is_empty() {
        return (false, prev_hash);
    }
    let h = blob_hash(bytes);
    if prev_hash != 0 && h == prev_hash && prev_len == bytes.len() {
        (false, prev_hash)
    } else {
        (true, h)
    }
}

/// Marks a post-prewarm pipeline cache save as due.
pub fn mark_post_prewarm_save_due() {
    POST_PREWARM_SAVE_DUE.store(true, Ordering::Release);
}

/// Consumes and returns the post-prewarm save trigger flag.
pub fn take_post_prewarm_save_due() -> bool {
    POST_PREWARM_SAVE_DUE.swap(false, Ordering::AcqRel)
}

/// Bounds the startup prewarm cap on tight-RAM devices (`< 6 GiB`) unless explicitly overridden.
pub fn prewarm_cap_for_ram(configured: u32, explicit: bool, total_ram_mb: u64) -> u32 {
    if !explicit && total_ram_mb > 0 && total_ram_mb < PN_PSO_PREWARM_TIGHT_RAM_MB {
        configured.min(PN_PSO_PREWARM_CAP_LOW_MEM)
    } else {
        configured
    }
}

/// Disables background pipeline prefetch (`0`) on tight-RAM devices (`< 6 GiB`) unless overridden.
pub fn prewarm_prefetch_mode_for_ram(configured: i32, explicit: bool, total_ram_mb: u64) -> i32 {
    if !explicit && total_ram_mb > 0 && total_ram_mb < PN_PSO_PREWARM_TIGHT_RAM_MB {
        0
    } else {
        configured
    }
}

/// Returns `true` when startup prewarm should stop because `MemAvailable` dropped below either
/// `min_avail_mb` or 25% of `total_ram_mb`. Unknown readings (`avail_mb == 0`) never trigger a stop.
pub fn prewarm_should_stop(avail_mb: u64, total_ram_mb: u64, min_avail_mb: u64) -> bool {
    if avail_mb == 0 {
        return false;
    }
    if min_avail_mb > 0 && avail_mb < min_avail_mb {
        return true;
    }
    total_ram_mb > 0
        && avail_mb.saturating_mul(100) < total_ram_mb.saturating_mul(PN_PSO_PREWARM_MIN_AVAIL_PCT)
}

/// C ABI of [`blob_hash`]: returns `0` when `data` is null or `len == 0`.
///
/// # Safety
/// `data` must be null or point to `len` readable bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_pso_cache_blob_hash(data: *const u8, len: usize) -> u64 {
    if data.is_null() || len == 0 {
        return 0;
    }
    // SAFETY: non-null with `len` readable bytes per contract.
    let bytes = unsafe { core::slice::from_raw_parts(data, len) };
    std::panic::catch_unwind(|| blob_hash(bytes)).unwrap_or(0)
}

/// C ABI of [`should_save_blob`]: returns `true` when the blob should be written and stores its
/// hash in `*out_hash` (when non-null). Requires both `prev_hash == hash` and `prev_len == len`
/// to skip a write.
///
/// # Safety
/// `data` must be null or point to `len` readable bytes; `out_hash` must be null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pn_pso_cache_should_save(
    prev_hash: u64,
    prev_len: usize,
    data: *const u8,
    len: usize,
    out_hash: *mut u64,
) -> bool {
    if data.is_null() || len == 0 {
        if !out_hash.is_null() {
            // SAFETY: non-null and writable per contract.
            unsafe { *out_hash = prev_hash };
        }
        return false;
    }
    // SAFETY: non-null with `len` readable bytes per contract.
    let bytes = unsafe { core::slice::from_raw_parts(data, len) };
    let (save, h) = std::panic::catch_unwind(|| should_save_blob(prev_hash, prev_len, bytes))
        .unwrap_or((true, 0));
    if !out_hash.is_null() {
        // SAFETY: non-null and writable per contract.
        unsafe { *out_hash = h };
    }
    save
}

/// C ABI of [`mark_post_prewarm_save_due`].
#[unsafe(no_mangle)]
pub extern "C" fn pn_pso_cache_mark_post_prewarm_save() {
    mark_post_prewarm_save_due();
}

/// C ABI of [`take_post_prewarm_save_due`].
#[unsafe(no_mangle)]
pub extern "C" fn pn_pso_cache_take_post_prewarm_save() -> bool {
    take_post_prewarm_save_due()
}

/// C ABI of [`prewarm_cap_for_ram`].
#[unsafe(no_mangle)]
pub extern "C" fn pn_pso_prewarm_cap_for_ram(
    configured: u32,
    explicit: bool,
    total_ram_mb: u64,
) -> u32 {
    prewarm_cap_for_ram(configured, explicit, total_ram_mb)
}

/// C ABI of [`prewarm_prefetch_mode_for_ram`].
#[unsafe(no_mangle)]
pub extern "C" fn pn_pso_prewarm_prefetch_mode_for_ram(
    configured: i32,
    explicit: bool,
    total_ram_mb: u64,
) -> i32 {
    prewarm_prefetch_mode_for_ram(configured, explicit, total_ram_mb)
}

/// C ABI of [`prewarm_should_stop`].
#[unsafe(no_mangle)]
pub extern "C" fn pn_pso_prewarm_should_stop(
    avail_mb: u64,
    total_ram_mb: u64,
    min_avail_mb: u64,
) -> bool {
    prewarm_should_stop(avail_mb, total_ram_mb, min_avail_mb)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn fnv1a_known_vectors_and_non_zero() {
        assert_eq!(blob_hash(b""), FNV1A_64_OFFSET);
        assert_eq!(blob_hash(b"a"), 0xaf63_dc4c_8601_ec8c);
        assert_eq!(blob_hash(b"foobar"), 0x8594_4171_f739_67e8);
    }

    #[test]
    fn empty_blob_never_saved() {
        assert_eq!(should_save_blob(0, 0, &[]), (false, 0));
        assert_eq!(should_save_blob(0x1234, 16, &[]), (false, 0x1234));
    }

    #[test]
    fn identical_bytes_skipped_and_single_bit_flip_saves() {
        let mut blob = vec![0x10u8, 0x20, 0x30, 0x40, 0x55, 0xaa];
        let (save1, h1) = should_save_blob(0, 0, &blob);
        assert!(save1);
        assert_ne!(h1, 0);

        let (save2, h2) = should_save_blob(h1, blob.len(), &blob);
        assert!(!save2);
        assert_eq!(h2, h1);

        blob[3] ^= 0x01;
        let (save3, h3) = should_save_blob(h1, blob.len(), &blob);
        assert!(save3);
        assert_ne!(h3, h1);
    }

    #[test]
    fn same_hash_different_length_still_saves() {
        let blob = b"pipeline-cache-len-check";
        let h = blob_hash(blob);
        let (save_diff_len, h_out) = should_save_blob(h, blob.len() + 1, blob);
        assert!(save_diff_len);
        assert_eq!(h_out, h);

        let (save_same_len, h_same) = should_save_blob(h, blob.len(), blob);
        assert!(!save_same_len);
        assert_eq!(h_same, h);
    }

    #[test]
    fn post_prewarm_save_flag_is_one_shot() {
        let _ = take_post_prewarm_save_due();
        assert!(!take_post_prewarm_save_due());
        mark_post_prewarm_save_due();
        assert!(take_post_prewarm_save_due());
        assert!(!take_post_prewarm_save_due());
    }

    #[test]
    fn prewarm_bounds_match_ram_tiers() {
        assert_eq!(pn_pso_prewarm_cap_for_ram(8192, false, 4096), 4096);
        assert_eq!(pn_pso_prewarm_cap_for_ram(8192, false, 6143), 4096);
        assert_eq!(pn_pso_prewarm_cap_for_ram(8192, false, 6144), 8192);
        assert_eq!(pn_pso_prewarm_cap_for_ram(8192, false, 8192), 8192);
        assert_eq!(pn_pso_prewarm_cap_for_ram(8192, false, 12288), 8192);
        assert_eq!(pn_pso_prewarm_cap_for_ram(8192, true, 4096), 8192);

        assert_eq!(pn_pso_prewarm_prefetch_mode_for_ram(1, false, 4096), 0);
        assert_eq!(pn_pso_prewarm_prefetch_mode_for_ram(1, false, 8192), 1);
        assert_eq!(pn_pso_prewarm_prefetch_mode_for_ram(1, false, 12288), 1);
        assert_eq!(pn_pso_prewarm_prefetch_mode_for_ram(1, true, 4096), 1);

        assert!(!pn_pso_prewarm_should_stop(0, 8192, 2048));
        assert!(pn_pso_prewarm_should_stop(1499, 6000, 0));
        assert!(!pn_pso_prewarm_should_stop(1500, 6000, 0));
        assert!(pn_pso_prewarm_should_stop(1999, 8000, 0));
        assert!(!pn_pso_prewarm_should_stop(2000, 8000, 0));
        assert!(pn_pso_prewarm_should_stop(1023, 12288, 1024));
        assert!(!pn_pso_prewarm_should_stop(3072, 12288, 1024));
    }

    #[test]
    fn c_abi_dedup_and_null_safety() {
        let mut h = 99u64;
        assert_eq!(unsafe { pn_pso_cache_blob_hash(core::ptr::null(), 16) }, 0);
        assert!(!unsafe { pn_pso_cache_should_save(7, 8, core::ptr::null(), 0, &mut h) });
        assert_eq!(h, 7);

        let data = b"pipeline-cache-blob-v1";
        assert!(unsafe { pn_pso_cache_should_save(0, 0, data.as_ptr(), data.len(), &mut h) });
        assert_ne!(h, 0);
        let first_h = h;
        assert!(!unsafe {
            pn_pso_cache_should_save(first_h, data.len(), data.as_ptr(), data.len(), &mut h)
        });
        assert_eq!(h, first_h);
        // Same hash but mismatched length must still trigger a save.
        assert!(unsafe {
            pn_pso_cache_should_save(first_h, data.len() - 1, data.as_ptr(), data.len(), &mut h)
        });
        assert_eq!(h, first_h);

        let mut flipped = *data;
        flipped[data.len() - 1] ^= 0x80;
        assert!(unsafe {
            pn_pso_cache_should_save(
                first_h,
                flipped.len(),
                flipped.as_ptr(),
                flipped.len(),
                &mut h,
            )
        });
        assert_ne!(h, first_h);
    }
}
