// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
//! Guest memory as the GPU sees it: the placed segments (`vka_mem.c`'s table: guest ranges whose
//! pages are Vulkan memory, each with its buffer and device address) and the holes in them (ranges
//! whose CPU pages the host took back, `vka_holes.h`), and the answer to "which buffer, at which
//! offset, holds this guest range" (`vka_mem.c` `lookup`, `vka_addr`).

/// A range given back inside a placed segment: `[lo, hi)`.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Range {
    pub lo: u64,
    pub hi: u64,
}

/// The holes: ranges sorted by start, disjoint and not touching (two that touch or overlap are
/// one), so it does not matter which segment a range was given back under.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Holes {
    r: Vec<Range>,
}

/// What a give-back means for a segment (`vkh_release_plan`).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ReleasePlan {
    /// Nothing of the segment is given back.
    None,
    /// The part given back is a hole now; the segment stays with its Vulkan memory.
    Hole(Range),
    /// The segment is taken from the GPU now (holes off).
    Go,
}

impl Holes {
    pub fn ranges(&self) -> &[Range] {
        &self.r
    }

    pub fn len(&self) -> usize {
        self.r.len()
    }

    pub fn is_empty(&self) -> bool {
        self.r.is_empty()
    }

    /// The first hole that ends after `a` (the one holding `a` when it starts at or below it), or `len`.
    pub fn find(&self, a: u64) -> usize {
        self.r.partition_point(|h| h.hi <= a)
    }

    /// `[lo, hi)` becomes a hole, joined with the holes it overlaps or touches.
    pub fn add(&mut self, mut lo: u64, mut hi: u64) {
        if hi <= lo {
            return;
        }
        let i = self.r.partition_point(|h| h.hi < lo); // the first that overlaps or touches
        let mut j = i;
        while j < self.r.len() && self.r[j].lo <= hi {
            lo = lo.min(self.r[j].lo);
            hi = hi.max(self.r[j].hi);
            j += 1;
        }
        self.r.splice(i..j, [Range { lo, hi }]);
    }

    /// No address of `[lo, hi)` is a hole any more (its segment went, or its CPU map was made whole).
    pub fn cut(&mut self, lo: u64, hi: u64) {
        if hi <= lo {
            return;
        }
        let mut i = self.find(lo);
        if i < self.r.len() && self.r[i].lo < lo && self.r[i].hi > hi {
            let tail = Range {
                lo: hi,
                hi: self.r[i].hi,
            };
            self.r[i].hi = lo;
            self.r.insert(i + 1, tail);
            return;
        }
        if i < self.r.len() && self.r[i].lo < lo {
            self.r[i].hi = lo; // its tail is cut
            i += 1;
        }
        let mut j = i;
        while j < self.r.len() && self.r[j].hi <= hi {
            j += 1; // those wholly inside go
        }
        self.r.drain(i..j);
        if i < self.r.len() && self.r[i].lo < hi {
            self.r[i].lo = hi; // its head is cut
        }
    }

    /// Some address of `[lo, hi)` is a hole.
    pub fn over(&self, lo: u64, hi: u64) -> bool {
        let i = self.find(lo);
        hi > lo && i < self.r.len() && self.r[i].lo < hi
    }

    /// Every address of `[lo, hi)` is a hole.
    pub fn covers(&self, lo: u64, hi: u64) -> bool {
        let i = self.find(lo);
        i < self.r.len() && self.r[i].lo <= lo && self.r[i].hi >= hi
    }

    pub fn bytes(&self) -> u64 {
        self.r.iter().map(|h| h.hi - h.lo).sum()
    }

    /// The part of the segment `[slo, shi)` that holds `a` and no hole; `None` when `a` is in a hole.
    pub fn piece(&self, slo: u64, shi: u64, a: u64) -> Option<Range> {
        let j = self.find(a);
        if j < self.r.len() && self.r[j].lo <= a {
            return None;
        }
        let hi = if j < self.r.len() && self.r[j].lo < shi {
            self.r[j].lo
        } else {
            shi
        };
        let lo = if j > 0 && self.r[j - 1].hi > slo {
            self.r[j - 1].hi
        } else {
            slo
        };
        Some(Range { lo, hi })
    }

    /// The parts of `[slo, shi)` outside every hole, in order.
    pub fn pieces(&self, slo: u64, shi: u64) -> Vec<Range> {
        let (mut a, mut out) = (slo, Vec::new());
        while a < shi {
            let j = self.find(a);
            if j < self.r.len() && self.r[j].lo <= a {
                a = self.r[j].hi; // a is in it: on from its end
                continue;
            }
            let e = if j < self.r.len() && self.r[j].lo < shi {
                self.r[j].lo
            } else {
                shi
            };
            out.push(Range { lo: a, hi: e });
            a = e;
        }
        out
    }

    /// What a give-back of `[lo, hi)` does to the segment `[slo, shi)` (`vkh_release_plan`): with
    /// `part_on` (`DM_VK_RELEASE_PART`) the part given back becomes a hole and the segment stays,
    /// else the segment goes.
    pub fn release_plan(
        &mut self,
        slo: u64,
        shi: u64,
        lo: u64,
        hi: u64,
        part_on: bool,
    ) -> ReleasePlan {
        let Some(c) = release_part(slo, shi, lo, hi) else {
            return ReleasePlan::None;
        };
        if part_on {
            self.add(c.lo, c.hi);
            ReleasePlan::Hole(c)
        } else {
            ReleasePlan::Go
        }
    }
}

/// The part of the segment `[slo, shi)` a give-back of `[lo, hi)` takes, if any (`vkh_release`).
pub fn release_part(slo: u64, shi: u64, lo: u64, hi: u64) -> Option<Range> {
    let (a, e) = (lo.max(slo), hi.min(shi));
    (e > a).then_some(Range { lo: a, hi: e })
}

/// A placed segment: guest `[lo, hi)` in `buf` (an opaque buffer id, the `VkBuffer`) from offset 0,
/// at device address `bda` (0 when it has none).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Segment {
    pub lo: u64,
    pub hi: u64,
    pub buf: u64,
    pub bda: u64,
}

/// Where a guest range is for the GPU (`vka_addr`).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Resolved {
    pub buf: u64,
    pub off: u64,
    /// The range's device address, 0 when the segment has none.
    pub bda: u64,
}

/// The placed segments (sorted by start, disjoint) and the holes in them.
#[derive(Clone, Debug, Default)]
pub struct GuestMap {
    segs: Vec<Segment>,
    pub holes: Holes,
}

impl GuestMap {
    pub fn segments(&self) -> &[Segment] {
        &self.segs
    }

    /// The last segment starting at or below `a`.
    fn find(&self, a: u64) -> Option<usize> {
        self.segs.partition_point(|s| s.lo <= a).checked_sub(1)
    }

    /// A segment comes (`sg_insert`); the caller keeps them disjoint.
    pub fn insert(&mut self, s: Segment) {
        let i = self.segs.partition_point(|x| x.lo <= s.lo);
        self.segs.insert(i, s);
    }

    /// The segment starting at `lo` goes; false when there is none.
    pub fn remove(&mut self, lo: u64) -> bool {
        match self.segs.binary_search_by_key(&lo, |s| s.lo) {
            Ok(i) => {
                self.segs.remove(i);
                true
            }
            Err(_) => false,
        }
    }

    /// The segment and the part of it without holes that holds `a` (`vka_mem.c` `lookup`).
    pub fn lookup(&self, a: u64) -> Option<(Segment, Range)> {
        let s = self.segs[self.find(a)?];
        if a >= s.hi {
            return None;
        }
        let part = if self.holes.is_empty() {
            Range { lo: s.lo, hi: s.hi }
        } else {
            self.holes.piece(s.lo, s.hi, a)?
        };
        Some((s, part))
    }

    /// The buffer, offset and device address of guest `[addr, addr + len)` when it lies in one
    /// segment and no hole (`vka_addr`).
    pub fn resolve(&self, addr: u64, len: u64) -> Option<Resolved> {
        let (s, part) = self.lookup(addr)?;
        if addr.checked_add(len)? > part.hi {
            return None;
        }
        let off = addr - s.lo;
        Some(Resolved {
            buf: s.buf,
            off,
            bda: if s.bda != 0 {
                s.bda.wrapping_add(off)
            } else {
                0
            },
        })
    }

    /// How much of `[addr, addr + len)` lies in one segment's part without holes from `addr`, and
    /// where (`vka_addr_run`); 0 when `addr` is not placed.
    pub fn resolve_run(&self, addr: u64, len: u64) -> (u64, Resolved) {
        match self.lookup(addr) {
            Some((s, part)) => {
                let off = addr - s.lo;
                (
                    (part.hi - addr).min(len),
                    Resolved {
                        buf: s.buf,
                        off,
                        bda: if s.bda != 0 {
                            s.bda.wrapping_add(off)
                        } else {
                            0
                        },
                    },
                )
            }
            None => (0, Resolved::default()),
        }
    }
}
