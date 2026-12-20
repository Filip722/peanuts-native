// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
// Unit and C-ABI tests for guest-memory range coalescing and single-tenant alias flush skip.

use rt_memory::gml_coalesce::{
    PN_MEM_GML_DEFAULT_MAX_GAP, PN_MEM_GML_DEFAULT_MAX_MERGED, PnAliasFlushIn, PnFlushDecision,
    PnGmlCoalesceCfg, PnGmlRange, can_merge, coalesce_ranges, decide_alias_flush, make_range,
    strategy_supports_alias_flush_skip, total_bytes,
};
use rt_memory::*;

#[test]
fn coalesce_merges_overlapping_touching_and_ignores_invalid() {
    let cfg = PnGmlCoalesceCfg {
        max_gap_bytes: 0,
        max_merged_bytes: 0,
    };
    let input = [
        PnGmlRange { lo: 300, hi: 400 },
        PnGmlRange { lo: 200, hi: 200 }, // empty
        PnGmlRange { lo: 500, hi: 450 }, // inverted
        PnGmlRange { lo: 100, hi: 200 },
        PnGmlRange { lo: 200, hi: 320 }, // touches [100,200) and overlaps [300,400)
        PnGmlRange { lo: 150, hi: 180 }, // strictly contained
        PnGmlRange { lo: 800, hi: 900 },
    ];
    let mut out = Vec::new();
    let n = coalesce_ranges(&input, &cfg, &mut out);
    assert_eq!(n, 2);
    assert_eq!(
        out,
        vec![
            PnGmlRange { lo: 100, hi: 400 },
            PnGmlRange { lo: 800, hi: 900 },
        ]
    );
    assert_eq!(total_bytes(&out), 400);
}

#[test]
fn coalesce_respects_max_gap_and_max_merged_caps() {
    let cfg = PnGmlCoalesceCfg {
        max_gap_bytes: 16,
        max_merged_bytes: 120,
    };

    // Gap 10 <= 16 and merged length 100 <= 120 -> merged.
    let small_gap = [PnGmlRange { lo: 0, hi: 40 }, PnGmlRange { lo: 50, hi: 100 }];
    let mut out = Vec::new();
    assert_eq!(coalesce_ranges(&small_gap, &cfg, &mut out), 1);
    assert_eq!(out, vec![PnGmlRange { lo: 0, hi: 100 }]);

    // Gap 17 > 16 -> kept separate.
    let large_gap = [PnGmlRange { lo: 0, hi: 40 }, PnGmlRange { lo: 57, hi: 100 }];
    out.clear();
    assert_eq!(coalesce_ranges(&large_gap, &cfg, &mut out), 2);
    assert_eq!(out, large_gap);

    // Overlapping pair exceeding max_merged_bytes (150 > 120) splits cleanly with no overlap/loss.
    let capped_overlap = [
        PnGmlRange { lo: 0, hi: 100 },
        PnGmlRange { lo: 80, hi: 150 },
    ];
    out.clear();
    assert_eq!(coalesce_ranges(&capped_overlap, &cfg, &mut out), 2);
    assert_eq!(
        out,
        vec![
            PnGmlRange { lo: 0, hi: 100 },
            PnGmlRange { lo: 100, hi: 150 },
        ]
    );
    assert_eq!(total_bytes(&out), 150);

    // Single interval longer than max_merged_bytes is preserved intact (no silent truncation).
    let single_big = [PnGmlRange { lo: 0, hi: 500 }];
    out.clear();
    assert_eq!(coalesce_ranges(&single_big, &cfg, &mut out), 1);
    assert_eq!(out, single_big);

    // Contained interval is absorbed even when outer interval already exceeds max_merged_bytes.
    let big_with_inner = [
        PnGmlRange { lo: 0, hi: 500 },
        PnGmlRange { lo: 100, hi: 200 },
    ];
    out.clear();
    assert_eq!(coalesce_ranges(&big_with_inner, &cfg, &mut out), 1);
    assert_eq!(out, vec![PnGmlRange { lo: 0, hi: 500 }]);

    assert!(can_merge(
        PnGmlRange { lo: 50, hi: 100 },
        PnGmlRange { lo: 0, hi: 40 },
        &cfg
    ));
    assert!(!can_merge(
        PnGmlRange { lo: 0, hi: 100 },
        PnGmlRange { lo: 80, hi: 150 },
        &cfg
    ));

    // Equal `lo` tie-breaking puts the wider interval first so `can_merge` is symmetric
    // and `coalesce_ranges` absorbs the shorter interval instead of splitting the wider one.
    let tie_cfg = PnGmlCoalesceCfg {
        max_gap_bytes: 0,
        max_merged_bytes: 120,
    };
    let short = PnGmlRange { lo: 0, hi: 100 };
    let wide = PnGmlRange { lo: 0, hi: 500 };
    assert!(can_merge(wide, short, &tie_cfg));
    assert_eq!(
        can_merge(wide, short, &tie_cfg),
        can_merge(short, wide, &tie_cfg)
    );
    out.clear();
    assert_eq!(coalesce_ranges(&[short, wide], &tie_cfg, &mut out), 1);
    assert_eq!(out, vec![wide]);
}

#[test]
fn coalesce_handles_u64_max_without_overflow() {
    let cfg = PnGmlCoalesceCfg::default();
    assert_eq!(cfg.max_gap_bytes, PN_MEM_GML_DEFAULT_MAX_GAP);
    assert_eq!(cfg.max_merged_bytes, PN_MEM_GML_DEFAULT_MAX_MERGED);
    assert_eq!(make_range(10, 0), None);
    assert_eq!(make_range(u64::MAX - 4, 8), None);
    let r1 = make_range(u64::MAX - 16, 12).expect("valid");
    let r2 = make_range(u64::MAX - 8, 8).expect("valid");
    assert_eq!(r2.hi, u64::MAX);

    let mut out = Vec::new();
    assert_eq!(coalesce_ranges(&[r2, r1], &cfg, &mut out), 1);
    assert_eq!(
        out,
        vec![PnGmlRange {
            lo: u64::MAX - 16,
            hi: u64::MAX,
        }]
    );
    assert_eq!(total_bytes(&out), 16);
}

#[test]
fn alias_flush_skip_matrix_across_all_strategies() {
    let coherent = [
        PnMemChoice::PlacedMap,
        PnMemChoice::ExportedAlias,
        PnMemChoice::AhbAlias,
    ];
    for strat in coherent {
        assert!(strategy_supports_alias_flush_skip(strat));
        let ok = PnAliasFlushIn {
            active_tenants: 1,
            tenant_gen: 7,
            buffer_gen: 7,
            cross_tenant_dirty_overlap: false,
            strategy: strat,
        };
        assert_eq!(decide_alias_flush(&ok), PnFlushDecision::Skip);

        // Zero tenants -> Flush.
        assert_eq!(
            decide_alias_flush(&PnAliasFlushIn {
                active_tenants: 0,
                ..ok
            }),
            PnFlushDecision::Flush
        );
        // Multi-tenant -> Flush.
        assert_eq!(
            decide_alias_flush(&PnAliasFlushIn {
                active_tenants: 2,
                ..ok
            }),
            PnFlushDecision::Flush
        );
        // Generation mismatch -> Flush.
        assert_eq!(
            decide_alias_flush(&PnAliasFlushIn {
                buffer_gen: 6,
                ..ok
            }),
            PnFlushDecision::Flush
        );
        // Uninitialized generation 0 -> Flush.
        assert_eq!(
            decide_alias_flush(&PnAliasFlushIn {
                tenant_gen: 0,
                buffer_gen: 0,
                ..ok
            }),
            PnFlushDecision::Flush
        );
        // Cross-tenant dirty overlap -> Flush.
        assert_eq!(
            decide_alias_flush(&PnAliasFlushIn {
                cross_tenant_dirty_overlap: true,
                ..ok
            }),
            PnFlushDecision::Flush
        );
    }

    // ShadowBufferPool always flushes even when single-tenant and clean.
    assert!(!strategy_supports_alias_flush_skip(
        PnMemChoice::ShadowBufferPool
    ));
    let shadow_in = PnAliasFlushIn {
        active_tenants: 1,
        tenant_gen: 7,
        buffer_gen: 7,
        cross_tenant_dirty_overlap: false,
        strategy: PnMemChoice::ShadowBufferPool,
    };
    assert_eq!(decide_alias_flush(&shadow_in), PnFlushDecision::Flush);
}

#[test]
fn c_abi_null_safety_and_roundtrips() {
    unsafe {
        let mut total = 99usize;
        assert_eq!(
            pn_mem_gml_coalesce(
                core::ptr::null(),
                3,
                core::ptr::null(),
                core::ptr::null_mut(),
                0,
                &mut total
            ),
            0
        );
        assert_eq!(total, 0);
        assert_eq!(pn_mem_gml_total_bytes(core::ptr::null(), 4), 0);
        assert_eq!(
            pn_mem_gml_decide_alias_flush(core::ptr::null()),
            PnFlushDecision::Flush
        );

        let input = [
            PnGmlRange { lo: 1000, hi: 2000 },
            PnGmlRange { lo: 2064, hi: 3000 },
            PnGmlRange { lo: 8000, hi: 9000 },
        ];
        let cfg = PnGmlCoalesceCfg {
            max_gap_bytes: 64,
            max_merged_bytes: 4096,
        };
        assert_eq!(pn_mem_gml_total_bytes(input.as_ptr(), input.len()), 2936);

        // Query total without copying.
        assert_eq!(
            pn_mem_gml_coalesce(
                input.as_ptr(),
                input.len(),
                &cfg,
                core::ptr::null_mut(),
                0,
                &mut total
            ),
            0
        );
        assert_eq!(total, 2);

        // Truncated copy into 1 slot reports written=1, total=2.
        let mut one = [PnGmlRange::default(); 1];
        assert_eq!(
            pn_mem_gml_coalesce(
                input.as_ptr(),
                input.len(),
                &cfg,
                one.as_mut_ptr(),
                1,
                &mut total
            ),
            1
        );
        assert_eq!(total, 2);
        assert_eq!(one[0], PnGmlRange { lo: 1000, hi: 3000 });

        let req = PnAliasFlushIn {
            active_tenants: 1,
            tenant_gen: 12,
            buffer_gen: 12,
            cross_tenant_dirty_overlap: false,
            strategy: PnMemChoice::AhbAlias,
        };
        assert!(pn_mem_gml_strategy_supports_flush_skip(
            PnMemChoice::AhbAlias
        ));
        assert!(!pn_mem_gml_strategy_supports_flush_skip(
            PnMemChoice::ShadowBufferPool
        ));
        assert_eq!(pn_mem_gml_decide_alias_flush(&req), PnFlushDecision::Skip);
    }
}
