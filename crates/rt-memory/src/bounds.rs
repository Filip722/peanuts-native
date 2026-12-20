// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
//! Tier-1 leaf-locked buffer bounds table for chunked large memory pools.
//!
//! When a guest address is handed to the GPU with an unknown length (for example, a buffer
//! address lookup before a command names its byte count), promoting an entire chunked big pool
//! wastes driver memory and stalls allocation threads. This table records declared guest buffer
//! bounds (`handle -> [lo, hi)`) under a strict leaf lock so lookups can narrow unknown-length
//! ranges to the tightest live buffer without waiting on the GPU or acquiring `g_pl`.
//!
//! Lock discipline: callers must never acquire `g_pl`, `g_rw`, or Vulkan locks while inside this
//! module, and this module never calls back into host C code.

use std::collections::{BTreeMap, HashMap};

/// Default bounded capacity for the process-global buffer bounds table.
pub const PN_MEM_BOUNDS_DEFAULT_CAP: usize = 16_384;
/// Default minimum pool size (16 MiB) before chunking consideration applies.
pub const PN_MEM_BIG_POOL_MIN: u64 = 16 << 20;

/// Result of a successful [`BoundsTable::narrow_lookup`].
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct PnBoundHit {
    /// Start address of the matched buffer (`lo <= addr`).
    pub lo: u64,
    /// Effective exclusive end address (`hi > addr`, clamped to `addr + max_len` when `max_len > 0`).
    pub hi: u64,
    /// Effective remaining bytes from `addr` to `hi`.
    pub remaining: u64,
    /// Base address of the owning guest memory pool (0 if unknown).
    pub pool_base: u64,
    /// Opaque guest buffer handle recorded at insert time.
    pub handle: u64,
    /// Generation stamp recorded with the entry.
    pub generation: u64,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct BoundEntry {
    lo: u64,
    hi: u64,
    pool_base: u64,
    handle: u64,
    generation: u64,
    seq: u64,
}

/// Bounded, deterministic buffer bounds index with oldest-first eviction.
#[derive(Debug)]
pub struct BoundsTable {
    cap: usize,
    next_seq: u64,
    evictions: u64,
    hits: u64,
    misses: u64,
    max_span: u64,
    by_handle: HashMap<u64, BoundEntry>,
    by_start: BTreeMap<(u64, u64), u64>,
    by_seq: BTreeMap<u64, u64>,
}

impl Default for BoundsTable {
    fn default() -> Self {
        Self::with_capacity(PN_MEM_BOUNDS_DEFAULT_CAP)
    }
}

impl BoundsTable {
    /// Creates a new table holding at most `cap` entries (minimum 1).
    pub fn with_capacity(cap: usize) -> Self {
        Self {
            cap: cap.max(1),
            next_seq: 1,
            evictions: 0,
            hits: 0,
            misses: 0,
            max_span: 0,
            by_handle: HashMap::new(),
            by_start: BTreeMap::new(),
            by_seq: BTreeMap::new(),
        }
    }

    /// Number of live entries currently stored.
    pub fn len(&self) -> usize {
        self.by_handle.len()
    }

    /// True when the table holds no entries.
    pub fn is_empty(&self) -> bool {
        self.by_handle.is_empty()
    }

    /// Configured maximum entry count.
    pub fn capacity(&self) -> usize {
        self.cap
    }

    /// Total number of entries evicted due to capacity pressure.
    pub fn evictions(&self) -> u64 {
        self.evictions
    }

    /// Total lookup hits recorded.
    pub fn hits(&self) -> u64 {
        self.hits
    }

    /// Total lookup misses recorded.
    pub fn misses(&self) -> u64 {
        self.misses
    }

    /// Clears all entries while preserving cumulative counters.
    pub fn clear(&mut self) {
        self.by_handle.clear();
        self.by_start.clear();
        self.by_seq.clear();
        self.max_span = 0;
    }

    /// Inserts or replaces the bounds for `handle` covering `[addr, addr + len)`.
    ///
    /// Returns `false` for invalid inputs (`handle == 0`, `len == 0`, or address overflow).
    pub fn insert(
        &mut self,
        handle: u64,
        addr: u64,
        len: u64,
        pool_base: u64,
        generation: u64,
    ) -> bool {
        if handle == 0 || len == 0 {
            return false;
        }
        let Some(hi) = addr.checked_add(len) else {
            return false;
        };

        // Replace existing entry for the same handle without growing the table.
        if let Some(old) = self.by_handle.remove(&handle) {
            self.by_start.remove(&(old.lo, old.handle));
            self.by_seq.remove(&old.seq);
        }

        // Evict the oldest entry when full.
        while self.by_handle.len() >= self.cap {
            if let Some((&oldest_seq, &oldest_handle)) = self.by_seq.iter().next() {
                self.by_seq.remove(&oldest_seq);
                if let Some(ev) = self.by_handle.remove(&oldest_handle) {
                    self.by_start.remove(&(ev.lo, ev.handle));
                    self.evictions = self.evictions.saturating_add(1);
                }
            } else {
                break;
            }
        }

        let seq = self.next_seq;
        self.next_seq = self.next_seq.wrapping_add(1).max(1);
        let entry = BoundEntry {
            lo: addr,
            hi,
            pool_base,
            handle,
            generation,
            seq,
        };
        self.by_handle.insert(handle, entry);
        self.by_start.insert((addr, handle), hi);
        self.by_seq.insert(seq, handle);
        if len > self.max_span {
            self.max_span = len;
        }
        true
    }

    /// Removes the entry for `handle`. Returns `true` if an entry existed.
    pub fn remove(&mut self, handle: u64) -> bool {
        let Some(old) = self.by_handle.remove(&handle) else {
            return false;
        };
        self.by_start.remove(&(old.lo, old.handle));
        self.by_seq.remove(&old.seq);
        if self.by_handle.is_empty() {
            self.max_span = 0;
        }
        true
    }

    /// Removes every entry whose range overlaps `[lo, hi)`. Returns the number removed.
    pub fn remove_range(&mut self, lo: u64, hi: u64) -> usize {
        if hi <= lo || self.by_handle.is_empty() {
            return 0;
        }
        let victims: Vec<u64> = self
            .by_start
            .range(..(hi, 0))
            .filter_map(|(&(_, handle), &ehi)| (ehi > lo).then_some(handle))
            .collect();
        let count = victims.len();
        for h in victims {
            self.remove(h);
        }
        count
    }

    /// Finds the tightest live buffer covering `addr` with `entry.gen >= min_gen`.
    ///
    /// When `max_len > 0`, the returned `hi` is clamped to `addr.saturating_add(max_len)` so the
    /// lookup never widens an already-bounded request. When two entries have the same span, the
    /// newer sequence number wins.
    pub fn narrow_lookup(&self, addr: u64, max_len: u64, min_gen: u64) -> Option<PnBoundHit> {
        if self.by_handle.is_empty() {
            return None;
        }
        let floor_lo = addr.saturating_sub(self.max_span);
        let mut best: Option<BoundEntry> = None;

        for (&(lo, handle), &hi) in self.by_start.range((floor_lo, 0)..=(addr, u64::MAX)).rev() {
            if hi <= addr || lo > addr {
                continue;
            }
            let Some(&entry) = self.by_handle.get(&handle) else {
                continue;
            };
            if entry.generation < min_gen {
                continue;
            }
            let better = match best {
                None => true,
                Some(prev) => {
                    let span = entry.hi - entry.lo;
                    let prev_span = prev.hi - prev.lo;
                    span < prev_span || (span == prev_span && entry.seq > prev.seq)
                }
            };
            if better {
                best = Some(entry);
            }
        }

        let b = best?;
        let eff_hi = if max_len > 0 {
            b.hi.min(addr.saturating_add(max_len))
        } else {
            b.hi
        };
        if eff_hi <= addr {
            return None;
        }
        Some(PnBoundHit {
            lo: b.lo,
            hi: eff_hi,
            remaining: eff_hi - addr,
            pool_base: b.pool_base,
            handle: b.handle,
            generation: b.generation,
        })
    }

    /// Lookup variant that also updates hit/miss counters.
    pub fn narrow_lookup_counted(
        &mut self,
        addr: u64,
        max_len: u64,
        min_gen: u64,
    ) -> Option<PnBoundHit> {
        let hit = self.narrow_lookup(addr, max_len, min_gen);
        if hit.is_some() {
            self.hits = self.hits.saturating_add(1);
        } else {
            self.misses = self.misses.saturating_add(1);
        }
        hit
    }
}

/// Returns true when a pool should be chunked because it exceeds `max_alloc` or meets `big_min`.
pub fn should_chunk_pool(pool_size: u64, max_alloc: u64, big_min: u64) -> bool {
    if pool_size == 0 {
        return false;
    }
    let min_thresh = if big_min > 0 {
        big_min
    } else {
        PN_MEM_BIG_POOL_MIN
    };
    if max_alloc > 0 && pool_size > max_alloc {
        return true;
    }
    pool_size >= min_thresh
}
