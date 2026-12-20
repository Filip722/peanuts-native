// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
//! Guest-memory range coalescing and single-tenant alias flush skip policy.
//!
//! Two pure, allocation-light helpers for memory upload and alias synchronization paths:
//!
//! 1. **Range coalescer ([`coalesce_ranges`]):** Sorts non-empty half-open intervals `[lo, hi)`,
//!    removes overlaps, and merges intervals separated by at most `max_gap_bytes` without
//!    exceeding `max_merged_bytes`. All arithmetic is overflow-safe and never truncates an
//!    individual caller interval.
//! 2. **Alias flush skip policy ([`decide_alias_flush`]):** Decides when a coherent guest-memory
//!    alias flush can be skipped safely. It returns [`PnFlushDecision::Skip`] only for a single
//!    active tenant with matching non-zero generation stamps, no cross-tenant dirty overlap, and
//!    a coherent memory strategy (`PlacedMap`, `ExportedAlias`, or `AhbAlias`). `ShadowBufferPool`
//!    and every ambiguous condition conservatively return [`PnFlushDecision::Flush`].

use core::cmp::Reverse;

use crate::strategy::PnMemChoice;

/// Default maximum gap in bytes bridged when coalescing adjacent ranges (`0` = touching only).
pub const PN_MEM_GML_DEFAULT_MAX_GAP: u64 = 0;
/// Default maximum merged interval span in bytes (`16 MiB`). Pass `0` for unlimited.
pub const PN_MEM_GML_DEFAULT_MAX_MERGED: u64 = 16 << 20;

/// Half-open guest-memory byte interval `[lo, hi)`.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct PnGmlRange {
    /// Inclusive start byte offset or guest address.
    pub lo: u64,
    /// Exclusive end byte offset or guest address (`> lo` for valid intervals).
    pub hi: u64,
}

impl PnGmlRange {
    /// Returns true when the interval contains at least one byte (`lo < hi`).
    #[inline]
    pub fn is_valid(self) -> bool {
        self.lo < self.hi
    }

    /// Interval length in bytes (`0` if empty or inverted).
    #[inline]
    pub fn len(self) -> u64 {
        self.hi.saturating_sub(self.lo)
    }

    /// Returns true when the interval has zero length (`lo >= hi`).
    #[inline]
    pub fn is_empty(self) -> bool {
        self.lo >= self.hi
    }
}

/// Limits controlling [`coalesce_ranges`].
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct PnGmlCoalesceCfg {
    /// Maximum gap between two intervals that may be bridged into one merged range.
    /// `0` merges only touching or overlapping intervals.
    pub max_gap_bytes: u64,
    /// Maximum byte length allowed for a merged interval. `0` disables this cap.
    /// Single input intervals already longer than this limit are kept intact without truncation.
    pub max_merged_bytes: u64,
}

impl Default for PnGmlCoalesceCfg {
    fn default() -> Self {
        Self {
            max_gap_bytes: PN_MEM_GML_DEFAULT_MAX_GAP,
            max_merged_bytes: PN_MEM_GML_DEFAULT_MAX_MERGED,
        }
    }
}

/// Result of [`decide_alias_flush`].
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PnFlushDecision {
    /// Perform an explicit flush / sync (conservative safe default).
    Flush = 0,
    /// Skip the redundant alias flush for this single-tenant coherent buffer.
    Skip = 1,
}

/// Inputs to [`decide_alias_flush`].
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct PnAliasFlushIn {
    /// Number of active tenants sharing the underlying alias mapping.
    pub active_tenants: u32,
    /// Generation stamp of the active tenant snapshot (`0` = unknown/uninitialized).
    pub tenant_gen: u64,
    /// Generation stamp recorded on the buffer at last sync (`0` = unknown/uninitialized).
    pub buffer_gen: u64,
    /// True when any dirty range overlaps another tenant's live range.
    pub cross_tenant_dirty_overlap: bool,
    /// Active guest memory strategy chosen by [`crate::strategy::choose`].
    pub strategy: PnMemChoice,
}

/// Returns true if merging `a` and `b` stays within `cfg.max_gap_bytes` and `cfg.max_merged_bytes`.
///
/// Order-independent and overflow-safe. Invalid (empty or inverted) intervals return `false`.
pub fn can_merge(a: PnGmlRange, b: PnGmlRange, cfg: &PnGmlCoalesceCfg) -> bool {
    if !a.is_valid() || !b.is_valid() {
        return false;
    }
    let (first, second) = if (a.lo, Reverse(a.hi)) <= (b.lo, Reverse(b.hi)) {
        (a, b)
    } else {
        (b, a)
    };
    let gap = second.lo.saturating_sub(first.hi);
    if gap > cfg.max_gap_bytes {
        return false;
    }
    let cand_hi = first.hi.max(second.hi);
    let cand_len = cand_hi.saturating_sub(first.lo);
    if cand_hi <= first.hi {
        return true;
    }
    cfg.max_merged_bytes == 0 || cand_len <= cfg.max_merged_bytes
}

/// Sorts, deduplicates, and coalesces dirty or mapped intervals into `out`.
///
/// Empty or inverted input ranges are ignored. Output ranges are strictly sorted, non-empty, and
/// disjoint, and always cover the complete union of valid input intervals. When two overlapping
/// intervals cannot be merged without exceeding `cfg.max_merged_bytes`, the tail of the second
/// interval is trimmed to start at `cur.hi` so no bytes are lost and disjointness is preserved.
///
/// Returns the number of ranges appended to `out`.
pub fn coalesce_ranges(
    input: &[PnGmlRange],
    cfg: &PnGmlCoalesceCfg,
    out: &mut Vec<PnGmlRange>,
) -> usize {
    let mut work: Vec<PnGmlRange> = input.iter().copied().filter(|r| r.is_valid()).collect();
    if work.is_empty() {
        return 0;
    }
    work.sort_unstable_by_key(|r| (r.lo, Reverse(r.hi)));

    let start_len = out.len();
    let mut cur = work[0];

    for next in work.into_iter().skip(1) {
        // Completely contained inside `cur`: absorb without widening or exceeding caps.
        if next.hi <= cur.hi {
            continue;
        }
        let gap = next.lo.saturating_sub(cur.hi);
        let cand_len = next.hi.saturating_sub(cur.lo);
        let within_gap = gap <= cfg.max_gap_bytes;
        let within_cap = cfg.max_merged_bytes == 0 || cand_len <= cfg.max_merged_bytes;

        if within_gap && within_cap {
            cur.hi = next.hi;
        } else {
            out.push(cur);
            // Preserve disjointness if `next` overlapped `cur` but exceeded `max_merged_bytes`.
            let next_lo = next.lo.max(cur.hi);
            cur = PnGmlRange {
                lo: next_lo,
                hi: next.hi,
            };
        }
    }

    out.push(cur);
    out.len() - start_len
}

/// Computes the saturating sum of lengths across all valid intervals in `ranges`.
pub fn total_bytes(ranges: &[PnGmlRange]) -> u64 {
    ranges
        .iter()
        .fold(0u64, |acc, r| acc.saturating_add(r.len()))
}

/// Computes an overflow-safe upper bound end address `lo.checked_add(len)`.
#[inline]
pub fn make_range(lo: u64, len: u64) -> Option<PnGmlRange> {
    if len == 0 {
        return None;
    }
    let hi = lo.checked_add(len)?;
    Some(PnGmlRange { lo, hi })
}

/// Returns true when `strategy` backs guest memory with a coherent mapping eligible for
/// single-tenant alias flush skipping.
///
/// Eligible strategies:
/// - [`PnMemChoice::PlacedMap`] (Turnip, Qualcomm stock, PanVK where placed maps pass)
/// - [`PnMemChoice::ExportedAlias`] (Qualcomm stock, Mali stock, PowerVR exported fd alias)
/// - [`PnMemChoice::AhbAlias`] (Mali stock AHardwareBuffer alias)
///
/// [`PnMemChoice::ShadowBufferPool`] always requires explicit synchronization and returns `false`.
#[inline]
pub fn strategy_supports_alias_flush_skip(strategy: PnMemChoice) -> bool {
    matches!(
        strategy,
        PnMemChoice::PlacedMap | PnMemChoice::ExportedAlias | PnMemChoice::AhbAlias
    )
}

/// Decides whether an alias flush can be skipped safely.
///
/// Returns [`PnFlushDecision::Skip`] ONLY when all of the following hold:
/// 1. `strategy_supports_alias_flush_skip(input.strategy)` is `true`.
/// 2. `input.active_tenants == 1`.
/// 3. `input.tenant_gen != 0 && input.tenant_gen == input.buffer_gen`.
/// 4. `!input.cross_tenant_dirty_overlap`.
///
/// Every other condition conservatively returns [`PnFlushDecision::Flush`].
#[inline]
pub fn decide_alias_flush(input: &PnAliasFlushIn) -> PnFlushDecision {
    if strategy_supports_alias_flush_skip(input.strategy)
        && input.active_tenants == 1
        && input.tenant_gen != 0
        && input.tenant_gen == input.buffer_gen
        && !input.cross_tenant_dirty_overlap
    {
        PnFlushDecision::Skip
    } else {
        PnFlushDecision::Flush
    }
}
