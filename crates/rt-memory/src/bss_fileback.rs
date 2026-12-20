// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
//! Sparse module `.bss` flash file-backing decision policy and aged alias hole-punch tracker.
//!
//! On Android, `memfd_create` is RAM and zram backed and therefore does NOT reclaim physical
//! memory for giant module `.bss` regions. True reclaim requires an unlinked flash file
//! (`O_TMPFILE` or immediate `unlink`) backed by `fallocate(FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE)`
//! with 4 KiB page granularity.
//!
//! Two safety guards protect the device:
//!
//! 1. **Flash headroom guard (`SIGBUS` prevention):** [`should_fileback_bss`] subtracts both an
//!    estimated dirty-write allowance and a fixed safety reserve (`512 MiB`) from `statvfs` free
//!    bytes. Unknown free space (`0`) always fails closed so the region stays anonymous.
//! 2. **Aged hole-punch sweep (flash wear protection):** [`HolePunchSweep`] holds unmapped alias
//!    ranges for a configurable idle window (`10 s` default) before punching them out of the
//!    backing file. Rapid unmap/remap cycles coalesce or cancel cleanly without hammering flash.

/// Standard Android page size (4 KiB).
pub const PN_MEM_BSS_PAGE: u64 = 4096;
/// Minimum `.bss` size (32 MiB) worth moving to an unlinked flash file.
pub const PN_MEM_BSS_MIN_BYTES: u64 = 32 << 20;
/// RAM ceiling (9 GiB): devices at or above this keep `.bss` anonymous by default.
pub const PN_MEM_BSS_RAM_CEIL_MB: u64 = 9 * 1024;
/// Flash safety reserve (512 MiB) kept free to avoid ENOSPC and `SIGBUS`.
pub const PN_MEM_BSS_DISK_RESERVE: u64 = 512 << 20;
/// Default idle delay (10 seconds) before punching an unmapped alias hole.
pub const PN_MEM_BSS_PUNCH_AGE_MS: u64 = 10_000;
/// Default bounded entry limit for the aged hole-punch sweep tracker.
pub const PN_MEM_BSS_SWEEP_DEFAULT_CAP: usize = 4096;

/// Structured reason returned by [`evaluate_bss_fileback`].
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PnBssDecision {
    /// Region meets size, RAM, and flash headroom checks.
    Allow = 0,
    /// Region is smaller than [`PN_MEM_BSS_MIN_BYTES`].
    TooSmall = 1,
    /// Device RAM is at or above [`PN_MEM_BSS_RAM_CEIL_MB`].
    HighRam = 2,
    /// Free flash minus dirty estimate and safety reserve is smaller than `size_bytes`.
    LowDisk = 3,
    /// Available flash space could not be determined (`free_disk_bytes == 0`).
    DiskUnknown = 4,
}

/// Evaluates whether a sparse module `.bss` region should be backed by an unlinked flash file.
pub fn evaluate_bss_fileback(
    size_bytes: u64,
    mem_total_mb: u64,
    free_disk_bytes: u64,
    dirty_est_bytes: u64,
) -> PnBssDecision {
    if size_bytes < PN_MEM_BSS_MIN_BYTES {
        return PnBssDecision::TooSmall;
    }
    if mem_total_mb > 0 && mem_total_mb >= PN_MEM_BSS_RAM_CEIL_MB {
        return PnBssDecision::HighRam;
    }
    if free_disk_bytes == 0 {
        return PnBssDecision::DiskUnknown;
    }
    let headroom = free_disk_bytes
        .saturating_sub(dirty_est_bytes)
        .saturating_sub(PN_MEM_BSS_DISK_RESERVE);
    if headroom >= size_bytes {
        PnBssDecision::Allow
    } else {
        PnBssDecision::LowDisk
    }
}

/// Pure boolean helper deciding whether to back a sparse `.bss` range with an unlinked flash file.
///
/// Fails closed (returns `false`) whenever flash free space is unknown or insufficient to cover
/// `size_bytes + dirty_est_bytes + PN_MEM_BSS_DISK_RESERVE`.
pub fn should_fileback_bss(
    size_bytes: u64,
    mem_total_mb: u64,
    free_disk_bytes: u64,
    dirty_est_bytes: u64,
) -> bool {
    evaluate_bss_fileback(size_bytes, mem_total_mb, free_disk_bytes, dirty_est_bytes)
        == PnBssDecision::Allow
}

/// Page-aligned file range emitted by [`HolePunchSweep::drain_aged`].
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct PnPunchRange {
    /// Byte offset inside the backing file.
    pub off: u64,
    /// Length in bytes (`> 0`).
    pub len: u64,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct PendingHole {
    lo: u64,
    hi: u64,
    unmapped_ms: u64,
}

/// Coalescing, bounded-capacity aged hole-punch tracker.
///
/// Pending ranges are kept sorted by offset and strictly disjoint. All timestamp comparisons use
/// wrap-around safe modular subtraction so counters crossing `u64::MAX` remain well-behaved.
#[derive(Debug)]
pub struct HolePunchSweep {
    age_ms: u64,
    cap: usize,
    entries: Vec<PendingHole>,
    total_punched_bytes: u64,
    total_cancelled_bytes: u64,
    dropped: u64,
}

impl Default for HolePunchSweep {
    fn default() -> Self {
        Self::new(PN_MEM_BSS_PUNCH_AGE_MS, PN_MEM_BSS_SWEEP_DEFAULT_CAP)
    }
}

impl HolePunchSweep {
    /// Creates a new tracker with the given idle age (in ms) and maximum entry count (minimum 1).
    pub fn new(age_ms: u64, cap: usize) -> Self {
        Self {
            age_ms,
            cap: cap.max(1),
            entries: Vec::new(),
            total_punched_bytes: 0,
            total_cancelled_bytes: 0,
            dropped: 0,
        }
    }

    /// Current idle age threshold in milliseconds.
    pub fn age_ms(&self) -> u64 {
        self.age_ms
    }

    /// Updates the idle age threshold in milliseconds.
    pub fn set_age_ms(&mut self, age_ms: u64) {
        self.age_ms = age_ms;
    }

    /// Number of coalesced pending ranges waiting to be punched.
    pub fn pending_len(&self) -> usize {
        self.entries.len()
    }

    /// Total bytes across all pending ranges.
    pub fn pending_bytes(&self) -> u64 {
        self.entries
            .iter()
            .fold(0u64, |acc, e| acc.saturating_add(e.hi - e.lo))
    }

    /// Cumulative bytes emitted by [`Self::drain_aged`].
    pub fn total_punched_bytes(&self) -> u64 {
        self.total_punched_bytes
    }

    /// Cumulative bytes cancelled by [`Self::cancel_remap`].
    pub fn total_cancelled_bytes(&self) -> u64 {
        self.total_cancelled_bytes
    }

    /// Number of unmap records dropped because the tracker reached its bounded capacity.
    pub fn dropped(&self) -> u64 {
        self.dropped
    }

    /// Records an unmapped backing-file range `[off, off + len)` at timestamp `now_ms`.
    ///
    /// Overlapping or touching pending ranges are coalesced into a single entry with timestamp
    /// refreshed to `now_ms`. Returns `false` if the input is invalid or capacity is full.
    pub fn record_unmap(&mut self, off: u64, len: u64, now_ms: u64) -> bool {
        if len == 0 {
            return false;
        }
        let Some(hi) = off.checked_add(len) else {
            return false;
        };

        let mut merged_lo = off;
        let mut merged_hi = hi;
        let mut first = None;
        let mut last = 0usize;

        for (i, e) in self.entries.iter().enumerate() {
            if e.hi < merged_lo {
                continue;
            }
            if e.lo > merged_hi {
                break;
            }
            if first.is_none() {
                first = Some(i);
            }
            last = i + 1;
            merged_lo = merged_lo.min(e.lo);
            merged_hi = merged_hi.max(e.hi);
        }

        let merged = PendingHole {
            lo: merged_lo,
            hi: merged_hi,
            unmapped_ms: now_ms,
        };

        if let Some(start) = first {
            self.entries.splice(start..last, core::iter::once(merged));
            return true;
        }

        if self.entries.len() >= self.cap {
            self.dropped = self.dropped.saturating_add(1);
            return false;
        }

        let pos = self.entries.partition_point(|e| e.lo < merged.lo);
        self.entries.insert(pos, merged);
        true
    }

    /// Cancels (removes, trims, or splits) any pending hole overlapping `[off, off + len)`.
    ///
    /// Returns the number of bytes removed from the pending set.
    pub fn cancel_remap(&mut self, off: u64, len: u64) -> u64 {
        if len == 0 || self.entries.is_empty() {
            return 0;
        }
        let hi = off.saturating_add(len);
        let mut cancelled = 0u64;
        let mut out = Vec::with_capacity(self.entries.len());

        for e in self.entries.drain(..) {
            if e.hi <= off || e.lo >= hi {
                out.push(e);
                continue;
            }
            let ov_lo = e.lo.max(off);
            let ov_hi = e.hi.min(hi);
            cancelled = cancelled.saturating_add(ov_hi - ov_lo);
            if e.lo < ov_lo {
                out.push(PendingHole {
                    lo: e.lo,
                    hi: ov_lo,
                    unmapped_ms: e.unmapped_ms,
                });
            }
            if e.hi > ov_hi {
                out.push(PendingHole {
                    lo: ov_hi,
                    hi: e.hi,
                    unmapped_ms: e.unmapped_ms,
                });
            }
        }

        self.entries = out;
        self.total_cancelled_bytes = self.total_cancelled_bytes.saturating_add(cancelled);
        cancelled
    }

    /// Drains all entries whose idle age at `now_ms` has reached `age_ms`.
    ///
    /// Uses wrap-around safe subtraction: an entry is aged when `elapsed >= age_ms` and
    /// `elapsed < (1 << 63)` so timestamps slightly ahead of `now_ms` do not punch prematurely.
    pub fn drain_aged(&mut self, now_ms: u64, out: &mut Vec<PnPunchRange>) -> usize {
        let mut emitted = 0usize;
        let mut kept = Vec::with_capacity(self.entries.len());

        for e in self.entries.drain(..) {
            let elapsed = now_ms.wrapping_sub(e.unmapped_ms);
            if elapsed >= self.age_ms && elapsed < (1u64 << 63) {
                let len = e.hi - e.lo;
                out.push(PnPunchRange { off: e.lo, len });
                self.total_punched_bytes = self.total_punched_bytes.saturating_add(len);
                emitted += 1;
            } else {
                kept.push(e);
            }
        }

        self.entries = kept;
        emitted
    }
}
