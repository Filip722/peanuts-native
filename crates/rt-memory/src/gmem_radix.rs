// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
//! 3-level (`9+9+9`) radix page table for `gmem_map` guest-to-BDA translation.
//!
//! Covers the 39-bit Android virtual address space (`0..512 GiB`) at 4 KiB page granularity:
//!
//! - Root (L0): 512 entries, bits `[38:30]` (1 GiB per entry)
//! - Mid  (L1): 512 entries, bits `[29:21]` (2 MiB per entry)
//! - Leaf (L2): 512 entries, bits `[20:12]` (4 KiB per entry)
//!
//! Mid and leaf tables are allocated lazily when pages are mapped and pruned immediately when
//! unmapping leaves a table empty. Every arithmetic operation is checked or saturating, and no
//! malformed, misaligned, out-of-range, or 40+-bit address can panic or wrap; those lookups
//! resolve to `None` (or the configured `sink_addr`).

use core::mem::size_of;
use core::num::NonZeroU64;

/// 4 KiB page shift (`1 << 12 = 4096`).
pub const PN_MEM_RADIX_PAGE_SHIFT: u32 = 12;
/// 4 KiB page size in bytes.
pub const PN_MEM_RADIX_PAGE_SIZE: u64 = 1u64 << PN_MEM_RADIX_PAGE_SHIFT;
/// Mask for the sub-page offset bits (`0xfff`).
pub const PN_MEM_RADIX_PAGE_MASK: u64 = PN_MEM_RADIX_PAGE_SIZE - 1;
/// Bits indexed per radix level (`9`).
pub const PN_MEM_RADIX_LEVEL_BITS: u32 = 9;
/// Entries per radix table level (`1 << 9 = 512`).
pub const PN_MEM_RADIX_ENTRIES: usize = 1usize << PN_MEM_RADIX_LEVEL_BITS;
/// Index mask for one radix level (`0x1ff`).
pub const PN_MEM_RADIX_LEVEL_MASK: u64 = (PN_MEM_RADIX_ENTRIES as u64) - 1;
/// Total guest virtual address width covered (`12 + 9 + 9 + 9 = 39`).
pub const PN_MEM_RADIX_VA_BITS: u32 = PN_MEM_RADIX_PAGE_SHIFT + 3 * PN_MEM_RADIX_LEVEL_BITS;
/// Exclusive upper bound of the covered 39-bit VA space (`512 GiB`).
pub const PN_MEM_RADIX_VA_LIMIT: u64 = 1u64 << PN_MEM_RADIX_VA_BITS;

const L0_SHIFT: u32 = PN_MEM_RADIX_PAGE_SHIFT + 2 * PN_MEM_RADIX_LEVEL_BITS; // 30
const L1_SHIFT: u32 = PN_MEM_RADIX_PAGE_SHIFT + PN_MEM_RADIX_LEVEL_BITS; // 21
const L2_SHIFT: u32 = PN_MEM_RADIX_PAGE_SHIFT; // 12

/// One contiguous mapped guest-to-BDA run emitted by [`GmemRadix::export_flat_runs`].
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct PnRadixRun {
    /// Page-aligned inclusive guest start address.
    pub guest_lo: u64,
    /// Page-aligned exclusive guest end address (`> guest_lo`).
    pub guest_hi: u64,
    /// Page-aligned non-zero Vulkan buffer device address at `guest_lo`.
    pub bda_base: u64,
}

/// Memory usage and occupancy counters returned by [`GmemRadix::stats`].
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct PnRadixStats {
    /// Number of currently mapped 4 KiB pages.
    pub mapped_pages: u64,
    /// Number of allocated level-1 (mid) tables.
    pub mid_tables: u64,
    /// Number of allocated level-2 (leaf) tables.
    pub leaf_tables: u64,
    /// Estimated heap bytes held by root, mid, and leaf table arrays.
    pub memory_bytes: u64,
}

#[derive(Debug)]
struct LeafTable {
    entries: [Option<NonZeroU64>; PN_MEM_RADIX_ENTRIES],
    mapped_pages: u16,
}

impl LeafTable {
    fn new_boxed() -> Box<Self> {
        // Heap-allocated node (`Box::new` may still stage on the stack in unoptimized builds).
        Box::new(Self {
            entries: [None; PN_MEM_RADIX_ENTRIES],
            mapped_pages: 0,
        })
    }
}

#[derive(Debug)]
struct MidTable {
    entries: [Option<Box<LeafTable>>; PN_MEM_RADIX_ENTRIES],
    allocated_leaves: u16,
}

impl MidTable {
    fn new_boxed() -> Box<Self> {
        Box::new(Self {
            entries: core::array::from_fn(|_| None),
            allocated_leaves: 0,
        })
    }
}

/// 3-level radix page table mapping 4 KiB guest pages inside `[0, 512 GiB)` to GPU BDAs.
#[derive(Debug)]
pub struct GmemRadix {
    root: Box<[Option<Box<MidTable>>; PN_MEM_RADIX_ENTRIES]>,
    sink_addr: u64,
    mapped_pages: u64,
    mid_tables: u64,
    leaf_tables: u64,
}

impl Default for GmemRadix {
    fn default() -> Self {
        Self::new(0)
    }
}

#[inline]
fn split_indices(page_addr: u64) -> (usize, usize, usize) {
    let l0 = ((page_addr >> L0_SHIFT) & PN_MEM_RADIX_LEVEL_MASK) as usize;
    let l1 = ((page_addr >> L1_SHIFT) & PN_MEM_RADIX_LEVEL_MASK) as usize;
    let l2 = ((page_addr >> L2_SHIFT) & PN_MEM_RADIX_LEVEL_MASK) as usize;
    (l0, l1, l2)
}

#[inline]
fn is_page_aligned(addr: u64) -> bool {
    (addr & PN_MEM_RADIX_PAGE_MASK) == 0
}

#[inline]
fn valid_range(guest_lo: u64, guest_hi: u64) -> bool {
    guest_lo < guest_hi
        && guest_hi <= PN_MEM_RADIX_VA_LIMIT
        && is_page_aligned(guest_lo)
        && is_page_aligned(guest_hi)
}

impl GmemRadix {
    /// Creates an empty radix page table returning `sink_addr` on fallback lookups.
    pub fn new(sink_addr: u64) -> Self {
        Self {
            root: Box::new(core::array::from_fn(|_| None)),
            sink_addr,
            mapped_pages: 0,
            mid_tables: 0,
            leaf_tables: 0,
        }
    }

    /// Configured sink device address returned on unmapped or invalid lookups.
    pub fn sink_addr(&self) -> u64 {
        self.sink_addr
    }

    /// Updates the sink device address returned by `*_or_sink` lookups.
    pub fn set_sink_addr(&mut self, sink_addr: u64) {
        self.sink_addr = sink_addr;
    }

    /// Clears all mappings and drops every allocated mid and leaf table.
    pub fn clear(&mut self) {
        for slot in self.root.iter_mut() {
            *slot = None;
        }
        self.mapped_pages = 0;
        self.mid_tables = 0;
        self.leaf_tables = 0;
    }

    /// Maps guest pages `[guest_lo, guest_hi)` linearly starting at `bda_base`.
    ///
    /// Existing mappings inside the range are overwritten in place without double-counting
    /// occupancy. Returns `false` without mutating the table if the range is empty, inverted,
    /// misaligned, extends past the 39-bit VA limit, uses `bda_base == 0`, uses a misaligned
    /// `bda_base`, or overflows `bda_base + (guest_hi - guest_lo)`.
    pub fn map_range(&mut self, guest_lo: u64, guest_hi: u64, bda_base: u64) -> bool {
        if !valid_range(guest_lo, guest_hi) || bda_base == 0 || !is_page_aligned(bda_base) {
            return false;
        }
        let span = guest_hi - guest_lo;
        if bda_base.checked_add(span).is_none() {
            return false;
        }

        let mut addr = guest_lo;
        let mut bda = bda_base;

        while addr < guest_hi {
            let (l0, l1, l2) = split_indices(addr);
            if self.root[l0].is_none() {
                self.root[l0] = Some(MidTable::new_boxed());
                self.mid_tables = self.mid_tables.saturating_add(1);
            }
            let mid = self.root[l0].as_mut().expect("mid table allocated above");
            if mid.entries[l1].is_none() {
                mid.entries[l1] = Some(LeafTable::new_boxed());
                mid.allocated_leaves = mid.allocated_leaves.saturating_add(1);
                self.leaf_tables = self.leaf_tables.saturating_add(1);
            }
            let leaf = mid.entries[l1]
                .as_mut()
                .expect("leaf table allocated above");

            let remaining_pages = (guest_hi - addr) >> PN_MEM_RADIX_PAGE_SHIFT;
            let leaf_room = (PN_MEM_RADIX_ENTRIES - l2) as u64;
            let count = remaining_pages.min(leaf_room) as usize;

            for i in 0..count {
                let entry_bda = NonZeroU64::new(bda).expect("validated non-zero BDA range");
                if leaf.entries[l2 + i].replace(entry_bda).is_none() {
                    leaf.mapped_pages = leaf.mapped_pages.saturating_add(1);
                    self.mapped_pages = self.mapped_pages.saturating_add(1);
                }
                bda = bda.saturating_add(PN_MEM_RADIX_PAGE_SIZE);
            }

            addr = addr.saturating_add((count as u64) << PN_MEM_RADIX_PAGE_SHIFT);
        }

        true
    }

    /// Unmaps guest pages in `[guest_lo, guest_hi)`, pruning empty leaf and mid tables.
    ///
    /// Returns the number of previously mapped 4 KiB pages removed. Malformed, misaligned, empty,
    /// inverted, or out-of-range inputs return `0` without mutating the table.
    pub fn unmap_range(&mut self, guest_lo: u64, guest_hi: u64) -> u64 {
        if !valid_range(guest_lo, guest_hi) {
            return 0;
        }

        let mut addr = guest_lo;
        let mut removed = 0u64;

        while addr < guest_hi {
            let (l0, l1, l2) = split_indices(addr);
            let remaining_pages = (guest_hi - addr) >> PN_MEM_RADIX_PAGE_SHIFT;

            let Some(mid) = self.root[l0].as_mut() else {
                let l0_end = ((l0 as u64) + 1) << L0_SHIFT;
                addr = guest_hi.min(l0_end);
                continue;
            };

            let Some(leaf) = mid.entries[l1].as_mut() else {
                let l1_end = addr
                    .checked_add(((PN_MEM_RADIX_ENTRIES - l2) as u64) << PN_MEM_RADIX_PAGE_SHIFT)
                    .unwrap_or(guest_hi);
                addr = guest_hi.min(l1_end);
                continue;
            };

            let leaf_room = (PN_MEM_RADIX_ENTRIES - l2) as u64;
            let count = remaining_pages.min(leaf_room) as usize;

            for i in 0..count {
                if leaf.entries[l2 + i].take().is_some() {
                    leaf.mapped_pages = leaf.mapped_pages.saturating_sub(1);
                    self.mapped_pages = self.mapped_pages.saturating_sub(1);
                    removed = removed.saturating_add(1);
                }
            }

            if leaf.mapped_pages == 0 {
                mid.entries[l1] = None;
                mid.allocated_leaves = mid.allocated_leaves.saturating_sub(1);
                self.leaf_tables = self.leaf_tables.saturating_sub(1);
                if mid.allocated_leaves == 0 {
                    self.root[l0] = None;
                    self.mid_tables = self.mid_tables.saturating_sub(1);
                }
            }

            addr = addr.saturating_add((count as u64) << PN_MEM_RADIX_PAGE_SHIFT);
        }

        removed
    }

    /// Translates a page-aligned guest address inside `[0, 512 GiB)` to its mapped BDA.
    ///
    /// Returns `None` for unmapped, misaligned, out-of-range, or 40+-bit addresses.
    pub fn lookup(&self, guest_addr: u64) -> Option<u64> {
        if guest_addr >= PN_MEM_RADIX_VA_LIMIT || !is_page_aligned(guest_addr) {
            return None;
        }
        let (l0, l1, l2) = split_indices(guest_addr);
        let mid = self.root[l0].as_deref()?;
        let leaf = mid.entries[l1].as_deref()?;
        leaf.entries[l2].map(NonZeroU64::get)
    }

    /// Page-aligned lookup returning `sink_addr` on unmapped, misaligned, or out-of-range input.
    pub fn lookup_or_sink(&self, guest_addr: u64) -> u64 {
        self.lookup(guest_addr).unwrap_or(self.sink_addr)
    }

    /// Translates any byte address inside `[0, 512 GiB)` by adding its 4 KiB page offset.
    ///
    /// Returns `None` if the containing page is unmapped, out-of-range, or adding the sub-page
    /// offset would overflow `u64`.
    pub fn lookup_byte(&self, guest_addr: u64) -> Option<u64> {
        if guest_addr >= PN_MEM_RADIX_VA_LIMIT {
            return None;
        }
        let page_base = guest_addr & !PN_MEM_RADIX_PAGE_MASK;
        let offset = guest_addr & PN_MEM_RADIX_PAGE_MASK;
        let bda_base = self.lookup(page_base)?;
        bda_base.checked_add(offset)
    }

    /// Byte-granular lookup returning `sink_addr` on unmapped or out-of-range input.
    pub fn lookup_byte_or_sink(&self, guest_addr: u64) -> u64 {
        self.lookup_byte(guest_addr).unwrap_or(self.sink_addr)
    }

    /// Appends sorted contiguous guest-to-BDA runs to `out` and returns the number emitted.
    ///
    /// Adjacent mapped pages merge into one run only when both guest addresses and BDAs advance
    /// linearly by [`PN_MEM_RADIX_PAGE_SIZE`].
    pub fn export_flat_runs(&self, out: &mut Vec<PnRadixRun>) -> usize {
        let start_len = out.len();
        let mut active: Option<PnRadixRun> = None;

        for (l0, mid_slot) in self.root.iter().enumerate() {
            let Some(mid) = mid_slot.as_deref() else {
                continue;
            };
            let l0_base = (l0 as u64) << L0_SHIFT;
            for (l1, leaf_slot) in mid.entries.iter().enumerate() {
                let Some(leaf) = leaf_slot.as_deref() else {
                    continue;
                };
                let l1_base = l0_base | ((l1 as u64) << L1_SHIFT);
                for (l2, entry) in leaf.entries.iter().enumerate() {
                    let Some(bda) = entry.map(NonZeroU64::get) else {
                        if let Some(run) = active.take() {
                            out.push(run);
                        }
                        continue;
                    };
                    let guest = l1_base | ((l2 as u64) << L2_SHIFT);
                    let next_guest = guest + PN_MEM_RADIX_PAGE_SIZE;
                    match active.as_mut() {
                        Some(run)
                            if run.guest_hi == guest
                                && run.bda_base.checked_add(run.guest_hi - run.guest_lo)
                                    == Some(bda) =>
                        {
                            run.guest_hi = next_guest;
                        }
                        _ => {
                            if let Some(prev) = active.replace(PnRadixRun {
                                guest_lo: guest,
                                guest_hi: next_guest,
                                bda_base: bda,
                            }) {
                                out.push(prev);
                            }
                        }
                    }
                }
            }
        }

        if let Some(run) = active {
            out.push(run);
        }

        out.len() - start_len
    }

    /// Returns current page occupancy, table counts, and estimated table memory usage.
    pub fn stats(&self) -> PnRadixStats {
        let root_bytes = size_of::<[Option<Box<MidTable>>; PN_MEM_RADIX_ENTRIES]>() as u64;
        let mid_bytes = self.mid_tables.saturating_mul(size_of::<MidTable>() as u64);
        let leaf_bytes = self
            .leaf_tables
            .saturating_mul(size_of::<LeafTable>() as u64);
        PnRadixStats {
            mapped_pages: self.mapped_pages,
            mid_tables: self.mid_tables,
            leaf_tables: self.leaf_tables,
            memory_bytes: root_bytes
                .saturating_add(mid_bytes)
                .saturating_add(leaf_bytes),
        }
    }
}
