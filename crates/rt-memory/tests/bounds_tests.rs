// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
// Unit, contention, and C-ABI tests for the Tier-1 leaf-locked buffer bounds table.

use std::sync::Arc;
use std::sync::Barrier;
use std::thread;

use rt_memory::bounds::{BoundsTable, PN_MEM_BIG_POOL_MIN, should_chunk_pool};
use rt_memory::*;

#[test]
fn insert_narrow_and_remove_basic() {
    let mut t = BoundsTable::with_capacity(64);
    assert!(t.is_empty());
    assert!(!t.insert(0, 0x1000, 0x100, 0, 1), "handle 0 rejected");
    assert!(!t.insert(1, 0x1000, 0, 0, 1), "len 0 rejected");
    assert!(
        !t.insert(1, u64::MAX - 8, 16, 0, 1),
        "address overflow rejected"
    );

    assert!(t.insert(10, 0x4000_0000, 0x2000, 0x4000_0000, 1));
    assert_eq!(t.len(), 1);

    let hit = t.narrow_lookup_counted(0x4000_0400, 0, 1).expect("hit");
    assert_eq!(hit.lo, 0x4000_0000);
    assert_eq!(hit.hi, 0x4000_2000);
    assert_eq!(hit.remaining, 0x1c00);
    assert_eq!(hit.handle, 10);
    assert_eq!(hit.generation, 1);

    // max_len clamps but never widens
    let clamped = t.narrow_lookup_counted(0x4000_0400, 0x200, 1).expect("hit");
    assert_eq!(clamped.hi, 0x4000_0600);
    assert_eq!(clamped.remaining, 0x200);

    let wide = t
        .narrow_lookup_counted(0x4000_0400, 0x9000, 1)
        .expect("hit");
    assert_eq!(wide.hi, 0x4000_2000);
    assert_eq!(wide.remaining, 0x1c00);

    assert!(t.narrow_lookup_counted(0x4000_2000, 0, 1).is_none());
    assert_eq!((t.hits(), t.misses()), (3, 1));

    assert!(t.remove(10));
    assert!(!t.remove(10));
    assert!(t.is_empty());
}

#[test]
fn overlapping_ranges_pick_tightest_and_newest() {
    let mut t = BoundsTable::with_capacity(64);
    assert!(t.insert(1, 0x1000, 0x4000, 0x1000, 1)); // [0x1000, 0x5000)
    assert!(t.insert(2, 0x2000, 0x1000, 0x1000, 1)); // [0x2000, 0x3000) tighter
    assert!(t.insert(3, 0x2000, 0x1000, 0x1000, 2)); // same span, newer

    let hit = t.narrow_lookup(0x2400, 0, 1).expect("tightest hit");
    assert_eq!(hit.handle, 3);
    assert_eq!(hit.remaining, 0x0c00);

    // Outside inner range falls back to outer buffer.
    let outer = t.narrow_lookup(0x1200, 0, 1).expect("outer hit");
    assert_eq!(outer.handle, 1);

    // Removing tighter entry exposes older entry with same span.
    assert!(t.remove(3));
    assert_eq!(t.narrow_lookup(0x2400, 0, 1).expect("next").handle, 2);

    // Replace handle 2 with a new range and verify old range is gone.
    assert!(t.insert(2, 0x8000, 0x400, 0x8000, 3));
    assert_eq!(t.narrow_lookup(0x2400, 0, 1).expect("outer").handle, 1);
    assert_eq!(t.narrow_lookup(0x8100, 0, 3).expect("moved").handle, 2);
}

#[test]
fn stale_generation_rejected_and_range_removal_works() {
    let mut t = BoundsTable::with_capacity(64);
    assert!(t.insert(1, 0x10_0000, 0x1000, 0x10_0000, 1));
    assert!(t.insert(2, 0x10_0800, 0x1000, 0x10_0000, 5));
    assert!(t.insert(3, 0x20_0000, 0x1000, 0x20_0000, 5));

    // Reject stale handle 1 when min_gen is 3; falls back to handle 2 if it covers addr.
    assert!(t.narrow_lookup(0x10_0100, 0, 3).is_none());
    assert_eq!(t.narrow_lookup(0x10_0900, 0, 3).expect("fresh").handle, 2);

    // Remove overlapping [0x10_0000, 0x10_2000) drops handles 1 and 2, keeps 3.
    assert_eq!(t.remove_range(0x10_0000, 0x10_2000), 2);
    assert_eq!(t.len(), 1);
    assert_eq!(t.narrow_lookup(0x20_0100, 0, 1).expect("kept").handle, 3);
    assert_eq!(t.remove_range(0x5000, 0x4000), 0);
}

#[test]
fn bounded_capacity_evicts_oldest_entries() {
    let mut t = BoundsTable::with_capacity(4);
    for i in 1..=10u64 {
        assert!(t.insert(i, i * 0x1000, 0x100, 0, i));
    }
    assert_eq!(t.len(), 4);
    assert_eq!(t.evictions(), 6);
    assert!(t.narrow_lookup(1 * 0x1000, 0, 0).is_none());
    assert!(t.narrow_lookup(6 * 0x1000, 0, 0).is_none());
    assert_eq!(t.narrow_lookup(7 * 0x1000, 0, 0).expect("kept").handle, 7);
    assert_eq!(t.narrow_lookup(10 * 0x1000, 0, 0).expect("kept").handle, 10);

    t.clear();
    assert!(t.is_empty());
    assert_eq!(t.evictions(), 6);
}

#[test]
fn should_chunk_pool_rules() {
    assert!(!should_chunk_pool(0, 1 << 20, PN_MEM_BIG_POOL_MIN));
    assert!(!should_chunk_pool(8 << 20, 64 << 20, PN_MEM_BIG_POOL_MIN));
    assert!(should_chunk_pool(16 << 20, 64 << 20, PN_MEM_BIG_POOL_MIN));
    assert!(should_chunk_pool(4 << 20, 2 << 20, 64 << 20));
    assert!(should_chunk_pool(16 << 20, 0, 0));
}

#[test]
fn multithreaded_contention_through_c_abi() {
    pn_mem_bounds_clear();
    let threads = 6usize;
    let iters = 300u64;
    let barrier = Arc::new(Barrier::new(threads));
    let mut handles = Vec::new();

    for tid in 0..threads as u64 {
        let b = Arc::clone(&barrier);
        handles.push(thread::spawn(move || {
            b.wait();
            let base = (tid + 1) * 0x1000_0000;
            for i in 0..iters {
                let h = (tid + 1) * 10_000 + i + 1;
                let addr = base + i * 0x1000;
                assert!(pn_mem_bounds_insert(h, addr, 0x800, base, i + 1));
                let mut hit = PnBoundHit::default();
                let found = unsafe { pn_mem_bounds_narrow(addr + 0x100, 0, 1, &mut hit) };
                if found {
                    assert!(hit.lo <= addr + 0x100 && hit.hi > addr + 0x100);
                }
                if i % 3 == 0 {
                    pn_mem_bounds_remove(h);
                }
            }
        }));
    }
    for h in handles {
        h.join().expect("thread finished cleanly");
    }

    // Null out pointer is safe.
    let any_found = unsafe { pn_mem_bounds_narrow(0x1000_0100, 0, 0, core::ptr::null_mut()) };
    let _ = any_found;
    assert!(pn_mem_bounds_should_chunk(32 << 20, 64 << 20, 16 << 20));
    assert!(pn_mem_bounds_len() <= PN_MEM_BOUNDS_DEFAULT_CAP);
    pn_mem_bounds_clear();
    assert_eq!(pn_mem_bounds_len(), 0);
}
