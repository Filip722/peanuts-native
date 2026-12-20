// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
// Unit and C-ABI tests for sparse module .bss flash file-backing and aged hole-punch tracking.

use rt_memory::bss_fileback::{
    HolePunchSweep, PN_MEM_BSS_DISK_RESERVE, PN_MEM_BSS_MIN_BYTES, PN_MEM_BSS_PAGE,
    PN_MEM_BSS_PUNCH_AGE_MS, PN_MEM_BSS_RAM_CEIL_MB, evaluate_bss_fileback, should_fileback_bss,
};
use rt_memory::*;

#[test]
fn bss_decision_threshold_and_headroom_edges() {
    let min = PN_MEM_BSS_MIN_BYTES;
    let res = PN_MEM_BSS_DISK_RESERVE;

    // Below minimum size is rejected.
    assert_eq!(
        evaluate_bss_fileback(min - PN_MEM_BSS_PAGE, 4096, 10 << 30, 0),
        PnBssDecision::TooSmall
    );
    assert!(!should_fileback_bss(min - 1, 4096, 10 << 30, 0));

    // At or above RAM ceiling is rejected (unknown RAM 0 allowed if disk OK).
    assert_eq!(
        evaluate_bss_fileback(min, PN_MEM_BSS_RAM_CEIL_MB, 10 << 30, 0),
        PnBssDecision::HighRam
    );
    assert_eq!(
        evaluate_bss_fileback(min, 0, res + min, 0),
        PnBssDecision::Allow
    );

    // Unknown free flash always fails closed to avoid SIGBUS.
    assert_eq!(
        evaluate_bss_fileback(min, 4096, 0, 0),
        PnBssDecision::DiskUnknown
    );
    assert!(!should_fileback_bss(min, 4096, 0, 0));

    // Exact headroom passes; 1 byte short or extra dirty_est fails.
    let dirty = 64 << 20;
    assert!(should_fileback_bss(min, 5500, res + dirty + min, dirty));
    assert_eq!(
        evaluate_bss_fileback(min, 5500, res + dirty + min - 1, dirty),
        PnBssDecision::LowDisk
    );
    assert_eq!(
        evaluate_bss_fileback(min, 5500, res + min, dirty),
        PnBssDecision::LowDisk
    );

    // Huge dirty estimate saturates to zero without wrapping.
    assert_eq!(
        evaluate_bss_fileback(min, 4096, 10 << 30, u64::MAX),
        PnBssDecision::LowDisk
    );
}

#[test]
fn aged_sweep_respects_10s_boundary() {
    let mut s = HolePunchSweep::default();
    assert_eq!(s.age_ms(), PN_MEM_BSS_PUNCH_AGE_MS);
    assert!(s.record_unmap(0, 64 << 10, 1_000));

    let mut out = Vec::new();
    assert_eq!(
        s.drain_aged(1_000 + PN_MEM_BSS_PUNCH_AGE_MS - 1, &mut out),
        0
    );
    assert!(out.is_empty());
    assert_eq!(s.pending_bytes(), 64 << 10);

    assert_eq!(s.drain_aged(1_000 + PN_MEM_BSS_PUNCH_AGE_MS, &mut out), 1);
    assert_eq!(
        out,
        vec![PnPunchRange {
            off: 0,
            len: 64 << 10
        }]
    );
    assert_eq!(s.pending_len(), 0);
    assert_eq!(s.total_punched_bytes(), 64 << 10);
}

#[test]
fn rapid_unmap_remap_coalesces_and_splits_without_punch() {
    let mut s = HolePunchSweep::new(10_000, 16);
    assert!(s.record_unmap(4096, 4096, 100));
    assert!(s.record_unmap(8192, 4096, 500)); // touching: coalesces and refreshes timestamp
    assert_eq!(s.pending_len(), 1);
    assert_eq!(s.pending_bytes(), 8192);

    // Refresh resets idle window: 100 + 10_000 is too early now.
    let mut out = Vec::new();
    assert_eq!(s.drain_aged(10_100, &mut out), 0);

    // Remap middle of a wider coalesced hole: splits cleanly.
    assert!(s.record_unmap(0, 16384, 2_000));
    assert_eq!(s.pending_len(), 1);
    assert_eq!(s.cancel_remap(4096, 4096), 4096);
    assert_eq!(s.pending_len(), 2);
    assert_eq!(s.pending_bytes(), 12288);
    assert_eq!(s.total_cancelled_bytes(), 4096);

    // Full cancel removes both halves before aging expires.
    assert_eq!(s.cancel_remap(0, 32768), 12288);
    assert_eq!(s.pending_len(), 0);
    assert_eq!(s.drain_aged(50_000, &mut out), 0);
    assert_eq!(s.total_punched_bytes(), 0);
}

#[test]
fn wrap_around_safe_timestamps_and_bounded_capacity() {
    let mut s = HolePunchSweep::new(10_000, 2);
    let t0 = u64::MAX - 4_000;
    assert!(s.record_unmap(0, 4096, t0));
    assert!(s.record_unmap(16384, 4096, t0));
    // Third disjoint entry exceeds cap and is safely dropped.
    assert!(!s.record_unmap(32768, 4096, t0));
    assert_eq!(s.dropped(), 1);
    // Invalid inputs rejected.
    assert!(!s.record_unmap(0, 0, t0));
    assert!(!s.record_unmap(u64::MAX - 4, 16, t0));

    // Slightly in the past relative to t0 (clock jitter): must NOT punch.
    let mut out = Vec::new();
    assert_eq!(s.drain_aged(t0.wrapping_sub(50), &mut out), 0);

    // Wrap across u64::MAX by 5_999 ms (total elapsed 9_999 ms): still pending.
    let t_before = t0.wrapping_add(9_999);
    assert_eq!(s.drain_aged(t_before, &mut out), 0);

    // Wrap across u64::MAX by 6_000 ms (total elapsed 10_000 ms): drained cleanly.
    let t_after = t0.wrapping_add(10_000);
    assert_eq!(s.drain_aged(t_after, &mut out), 2);
    assert_eq!(out.len(), 2);
    assert_eq!(s.pending_len(), 0);
}

#[test]
fn c_abi_requeues_overflow_and_handles_null() {
    // Clean any global state from other tests.
    let mut sink = [PnPunchRange::default(); 8];
    unsafe {
        let _ = pn_mem_bss_drain_aged(u64::MAX / 4, sink.as_mut_ptr(), sink.len());
    }
    pn_mem_bss_set_age_ms(10_000);

    assert_eq!(
        pn_mem_bss_eval(PN_MEM_BSS_MIN_BYTES, 4096, 10 << 30, 0),
        PnBssDecision::Allow
    );
    assert!(pn_mem_bss_should_fileback(
        PN_MEM_BSS_MIN_BYTES,
        4096,
        10 << 30,
        0
    ));

    assert!(pn_mem_bss_record_unmap(0, 4096, 0));
    assert!(pn_mem_bss_record_unmap(16384, 4096, 0));
    assert_eq!(pn_mem_bss_pending_bytes(), 8192);

    // Null output pointer is safe and leaves entries pending.
    assert_eq!(
        unsafe { pn_mem_bss_drain_aged(20_000, core::ptr::null_mut(), 4) },
        0
    );
    assert_eq!(pn_mem_bss_pending_bytes(), 8192);

    // Capacity 1 drains one and keeps the second immediately eligible.
    let mut one = [PnPunchRange::default(); 1];
    assert_eq!(
        unsafe { pn_mem_bss_drain_aged(20_000, one.as_mut_ptr(), 1) },
        1
    );
    assert_eq!(pn_mem_bss_pending_bytes(), 4096);
    assert_eq!(
        unsafe { pn_mem_bss_drain_aged(20_000, one.as_mut_ptr(), 1) },
        1
    );
    assert_eq!(pn_mem_bss_pending_bytes(), 0);
}
