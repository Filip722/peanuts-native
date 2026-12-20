// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
// Unit and C-ABI tests for the 3-level (9+9+9) gmem_map radix page table.

use rt_memory::gmem_radix::{
    GmemRadix, PN_MEM_RADIX_ENTRIES, PN_MEM_RADIX_PAGE_SIZE, PN_MEM_RADIX_VA_BITS,
    PN_MEM_RADIX_VA_LIMIT, PnRadixRun, PnRadixStats,
};
use rt_memory::*;

const SINK: u64 = 0xDEAD_BEEF_0000;
const PAGE: u64 = PN_MEM_RADIX_PAGE_SIZE;
const TWO_MIB: u64 = 2 << 20;
const ONE_GIB: u64 = 1 << 30;

#[test]
fn geometry_matches_39_bit_va_space() {
    assert_eq!(PN_MEM_RADIX_PAGE_SIZE, 4096);
    assert_eq!(PN_MEM_RADIX_ENTRIES, 512);
    assert_eq!(PN_MEM_RADIX_VA_BITS, 39);
    assert_eq!(PN_MEM_RADIX_VA_LIMIT, 512 * ONE_GIB);
}

#[test]
fn map_lookup_unmap_and_table_pruning() {
    let mut rt = GmemRadix::new(SINK);
    let empty = rt.stats();
    assert_eq!(empty.mapped_pages, 0);
    assert_eq!(empty.mid_tables, 0);
    assert_eq!(empty.leaf_tables, 0);
    assert!(empty.memory_bytes > 0);
    assert_eq!(rt.lookup(0), None);
    assert_eq!(rt.lookup_or_sink(0), SINK);

    let guest_base = 0x10_0000;
    let bda_base = 0x8_0000_0000;
    assert!(rt.map_range(guest_base, guest_base + 4 * PAGE, bda_base));

    let st = rt.stats();
    assert_eq!(st.mapped_pages, 4);
    assert_eq!(st.mid_tables, 1);
    assert_eq!(st.leaf_tables, 1);
    assert!(st.memory_bytes > empty.memory_bytes);

    for i in 0..4u64 {
        let g = guest_base + i * PAGE;
        let expected = bda_base + i * PAGE;
        assert_eq!(rt.lookup(g), Some(expected));
        assert_eq!(rt.lookup_or_sink(g), expected);
        assert_eq!(rt.lookup_byte(g + 0x123), Some(expected + 0x123));
        assert_eq!(rt.lookup_byte_or_sink(g + 0x123), expected + 0x123);
    }

    // Misaligned lookup returns None / sink; adjacent unmapped page returns None / sink.
    assert_eq!(rt.lookup(guest_base + 4), None);
    assert_eq!(rt.lookup_or_sink(guest_base + 4), SINK);
    assert_eq!(rt.lookup(guest_base + 4 * PAGE), None);
    assert_eq!(rt.lookup_or_sink(guest_base + 4 * PAGE), SINK);

    // Partial unmap leaves tables alive with accurate counts.
    assert_eq!(rt.unmap_range(guest_base, guest_base + 2 * PAGE), 2);
    let mid = rt.stats();
    assert_eq!(
        (mid.mapped_pages, mid.mid_tables, mid.leaf_tables),
        (2, 1, 1)
    );
    assert_eq!(rt.lookup(guest_base), None);
    assert_eq!(rt.lookup(guest_base + 2 * PAGE), Some(bda_base + 2 * PAGE));

    // Unmapping remaining pages prunes both leaf and mid tables completely.
    assert_eq!(
        rt.unmap_range(guest_base + 2 * PAGE, guest_base + 4 * PAGE),
        2
    );
    let pruned = rt.stats();
    assert_eq!(
        (pruned.mapped_pages, pruned.mid_tables, pruned.leaf_tables),
        (0, 0, 0)
    );
    assert_eq!(pruned.memory_bytes, empty.memory_bytes);
}

#[test]
fn rejects_malformed_out_of_range_and_40bit_addresses() {
    let mut rt = GmemRadix::new(SINK);

    // Empty, inverted, misaligned, zero BDA, misaligned BDA, BDA overflow, >= 39-bit VA.
    assert!(!rt.map_range(0x1000, 0x1000, 0x9_0000_0000));
    assert!(!rt.map_range(0x2000, 0x1000, 0x9_0000_0000));
    assert!(!rt.map_range(0x1001, 0x2000, 0x9_0000_0000));
    assert!(!rt.map_range(0x1000, 0x2001, 0x9_0000_0000));
    assert!(!rt.map_range(0x1000, 0x2000, 0));
    assert!(!rt.map_range(0x1000, 0x2000, 0x9_0000_0010));
    assert!(!rt.map_range(0, 2 * PAGE, u64::MAX - PAGE + 1));
    assert!(!rt.map_range(
        PN_MEM_RADIX_VA_LIMIT - PAGE,
        PN_MEM_RADIX_VA_LIMIT + PAGE,
        0x9_0000_0000
    ));
    assert!(!rt.map_range(1u64 << 40, (1u64 << 40) + PAGE, 0x9_0000_0000));

    assert_eq!(rt.stats().mapped_pages, 0);
    assert_eq!(rt.stats().mid_tables, 0);

    // Invalid unmaps return 0 cleanly.
    assert_eq!(rt.unmap_range(0x2000, 0x1000), 0);
    assert_eq!(rt.unmap_range(0x1001, 0x2000), 0);
    assert_eq!(rt.unmap_range(0, PN_MEM_RADIX_VA_LIMIT + PAGE), 0);

    // Lookups at and beyond 39-bit boundary return None / sink.
    assert_eq!(rt.lookup(PN_MEM_RADIX_VA_LIMIT), None);
    assert_eq!(rt.lookup_or_sink(PN_MEM_RADIX_VA_LIMIT), SINK);
    assert_eq!(rt.lookup_byte(PN_MEM_RADIX_VA_LIMIT), None);
    assert_eq!(rt.lookup_byte_or_sink(1u64 << 42), SINK);
    assert_eq!(rt.lookup_or_sink(u64::MAX), SINK);

    // Last valid page inside 39-bit VA space works.
    let last_page = PN_MEM_RADIX_VA_LIMIT - PAGE;
    assert!(rt.map_range(last_page, PN_MEM_RADIX_VA_LIMIT, 0xA_0000_0000));
    assert_eq!(rt.lookup(last_page), Some(0xA_0000_0000));
    assert_eq!(
        rt.lookup_byte(PN_MEM_RADIX_VA_LIMIT - 1),
        Some(0xA_0000_0FFF)
    );
}

#[test]
fn overlapping_remap_hole_split_and_flat_run_export() {
    let mut rt = GmemRadix::new(SINK);

    // Map across a 2 MiB leaf boundary and a 1 GiB mid boundary.
    let cross_leaf = TWO_MIB - 2 * PAGE;
    assert!(rt.map_range(cross_leaf, cross_leaf + 4 * PAGE, 0x1_0000_0000));
    assert_eq!(rt.stats().leaf_tables, 2);
    assert_eq!(rt.stats().mid_tables, 1);
    assert_eq!(rt.stats().mapped_pages, 4);

    // Overlapping remap overwrites the middle 2 pages with a discontinuous BDA.
    assert!(rt.map_range(cross_leaf + PAGE, cross_leaf + 3 * PAGE, 0x2_0000_0000));
    assert_eq!(rt.stats().mapped_pages, 4, "no double counting on remap");

    let mut runs = Vec::new();
    let n = rt.export_flat_runs(&mut runs);
    assert_eq!(n, 3);
    assert_eq!(
        runs,
        vec![
            PnRadixRun {
                guest_lo: cross_leaf,
                guest_hi: cross_leaf + PAGE,
                bda_base: 0x1_0000_0000,
            },
            PnRadixRun {
                guest_lo: cross_leaf + PAGE,
                guest_hi: cross_leaf + 3 * PAGE,
                bda_base: 0x2_0000_0000,
            },
            PnRadixRun {
                guest_lo: cross_leaf + 3 * PAGE,
                guest_hi: cross_leaf + 4 * PAGE,
                bda_base: 0x1_0000_3000,
            },
        ]
    );

    // Punch a hole inside a linear run crossing 1 GiB mid boundary.
    rt.clear();
    assert_eq!(rt.stats().mapped_pages, 0);
    let cross_mid = ONE_GIB - 2 * PAGE;
    assert!(rt.map_range(cross_mid, cross_mid + 5 * PAGE, 0x5_0000_0000));
    assert_eq!(rt.stats().mid_tables, 2);
    assert_eq!(rt.stats().leaf_tables, 2);
    assert_eq!(
        rt.unmap_range(cross_mid + 2 * PAGE, cross_mid + 3 * PAGE),
        1
    );

    runs.clear();
    assert_eq!(rt.export_flat_runs(&mut runs), 2);
    assert_eq!(
        runs,
        vec![
            PnRadixRun {
                guest_lo: cross_mid,
                guest_hi: cross_mid + 2 * PAGE,
                bda_base: 0x5_0000_0000,
            },
            PnRadixRun {
                guest_lo: cross_mid + 3 * PAGE,
                guest_hi: cross_mid + 5 * PAGE,
                bda_base: 0x5_0000_3000,
            },
        ]
    );
}

#[test]
fn unmap_spanning_unallocated_gaps_prunes_allocated_tables() {
    let mut rt = GmemRadix::new(SINK);
    assert!(rt.map_range(ONE_GIB + PAGE, ONE_GIB + 2 * PAGE, 0x3_0000_0000));
    assert!(rt.map_range(4 * ONE_GIB, 4 * ONE_GIB + 2 * PAGE, 0x4_0000_0000));
    assert_eq!(rt.stats().mapped_pages, 3);
    assert_eq!(rt.stats().mid_tables, 2);

    // Unmap sweeping across unallocated L0/L1 gaps removes all 3 pages and prunes everything.
    let removed = rt.unmap_range(0, 6 * ONE_GIB);
    assert_eq!(removed, 3);
    assert_eq!(
        (
            rt.stats().mapped_pages,
            rt.stats().mid_tables,
            rt.stats().leaf_tables
        ),
        (0, 0, 0)
    );
}

#[test]
fn c_abi_handles_nulls_and_roundtrips() {
    unsafe {
        // Null handle safety.
        assert_eq!(pn_mem_radix_sink(core::ptr::null()), 0);
        pn_mem_radix_set_sink(core::ptr::null_mut(), SINK);
        assert!(!pn_mem_radix_map(core::ptr::null_mut(), 0, PAGE, 0x1000));
        assert_eq!(pn_mem_radix_unmap(core::ptr::null_mut(), 0, PAGE), 0);
        let mut out_bda = 123u64;
        assert!(!pn_mem_radix_lookup(core::ptr::null(), 0, &mut out_bda));
        assert_eq!(pn_mem_radix_lookup_or_sink(core::ptr::null(), 0), 0);
        assert!(!pn_mem_radix_lookup_byte(
            core::ptr::null(),
            0,
            &mut out_bda
        ));
        assert_eq!(pn_mem_radix_lookup_byte_or_sink(core::ptr::null(), 0), 0);
        assert!(!pn_mem_radix_stats(
            core::ptr::null(),
            core::ptr::null_mut()
        ));
        pn_mem_radix_clear(core::ptr::null_mut());
        pn_mem_radix_free(core::ptr::null_mut());

        let r = pn_mem_radix_new(SINK);
        assert!(!r.is_null());
        assert_eq!(pn_mem_radix_sink(r), SINK);
        assert!(pn_mem_radix_map(r, 0x4000, 0x6000, 0x7_0000_0000));
        assert!(pn_mem_radix_map(r, 0x8000, 0x9000, 0x7_1000_0000));

        assert!(pn_mem_radix_lookup(r, 0x4000, &mut out_bda));
        assert_eq!(out_bda, 0x7_0000_0000);
        assert!(pn_mem_radix_lookup_byte(r, 0x5040, &mut out_bda));
        assert_eq!(out_bda, 0x7_0000_1040);
        assert_eq!(pn_mem_radix_lookup_or_sink(r, 0x4004), SINK);
        assert_eq!(pn_mem_radix_lookup_byte_or_sink(r, 1u64 << 41), SINK);

        // Query total runs with null output buffer.
        let mut total = 0usize;
        assert_eq!(
            pn_mem_radix_export_runs(r, core::ptr::null_mut(), 0, &mut total),
            0
        );
        assert_eq!(total, 2);

        // Export truncated to 1 slot reports total = 2 and written = 1.
        let mut one = [PnRadixRun::default(); 1];
        assert_eq!(
            pn_mem_radix_export_runs(r, one.as_mut_ptr(), 1, &mut total),
            1
        );
        assert_eq!(total, 2);
        assert_eq!(
            one[0],
            PnRadixRun {
                guest_lo: 0x4000,
                guest_hi: 0x6000,
                bda_base: 0x7_0000_0000,
            }
        );

        let mut st = PnRadixStats::default();
        assert!(pn_mem_radix_stats(r, &mut st));
        assert_eq!(st.mapped_pages, 3);
        assert_eq!(st.mid_tables, 1);
        assert_eq!(st.leaf_tables, 1);

        assert_eq!(pn_mem_radix_unmap(r, 0x4000, 0x6000), 2);
        pn_mem_radix_set_sink(r, 0xCAFE_0000);
        assert_eq!(pn_mem_radix_lookup_or_sink(r, 0x4000), 0xCAFE_0000);
        pn_mem_radix_clear(r);
        assert!(pn_mem_radix_stats(r, &mut st));
        assert_eq!((st.mapped_pages, st.mid_tables, st.leaf_tables), (0, 0, 0));

        pn_mem_radix_free(r);
    }
}
